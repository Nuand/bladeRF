/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2014 Nuand LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#ifndef STREAMING_SYNC_H_
#define STREAMING_SYNC_H_

#include <limits.h>
#include <stdint.h>

#include <libbladeRF.h>

#include "board/board.h"
#include "thread.h"

/* Configuration remains fixed until the next sync_init, except for timeout_ms.
 */
struct stream_config {
    bladerf_format format;
    bladerf_channel_layout layout;

    unsigned int samples_per_buffer;
    unsigned int num_xfers;
    unsigned int timeout_ms;

    size_t bytes_per_sample;
};

typedef enum {
    SYNC_BUFFER_EMPTY = 0, /**< Buffer contains no data */
    SYNC_BUFFER_PARTIAL,   /**< sync_rx/tx is currently emptying/filling */
    SYNC_BUFFER_FULL,      /**< Buffer is full of data */
    SYNC_BUFFER_IN_FLIGHT, /**< Currently being transferred */
} sync_buffer_status;

#ifndef SYNC_RX_MAX_REORDER
#define SYNC_RX_MAX_REORDER 256
#endif

struct rx_reorder_entry {
    uint32_t seq;
    unsigned int buf_idx;
    size_t num_samples;
};

typedef enum {
    SYNC_META_STATE_HEADER,  /**< Extract the metadata header */
    SYNC_META_STATE_SAMPLES, /**< Process samples */
} sync_meta_state;

typedef enum {
    /** Invalid selection */
    SYNC_TX_SUBMITTER_INVALID = -1,

    /** sync_tx() is repsonsible for submitting buffers for async transfer */
    SYNC_TX_SUBMITTER_FN,

    /** The TX worker callbacks should be returning buffers for submission  */
    SYNC_TX_SUBMITTER_CALLBACK
} sync_tx_submitter;

#define BUFFER_MGMT_INVALID_INDEX (UINT_MAX)

struct buffer_mgmt {
    sync_buffer_status *status;
    size_t *actual_lengths;

    void **buffers;
    unsigned int num_buffers;

    unsigned int prod_i;      /**< Producer index - next buffer to fill */
    unsigned int cons_i;      /**< Consumer index - next buffer to empty */
    unsigned int partial_off; /**< Current index into partial buffer */

    /* In the event of a SW RX overrun, this count is used to determine
     * how many more transfers should be considered invalid and require
     * resubmission */
    unsigned int resubmit_count;
    bool overrun_pending;

    /* Applicable to TX only. Denotes which context is responsible for
     * submitting full buffers to the underlying async system */
    sync_tx_submitter submitter;
    bool tx_slot_released;

    /* RX-specific tracking for out-of-order completions */
    uint32_t *buffer_seq;
    uint32_t expected_seq;
    uint32_t next_seq;
    struct rx_reorder_entry reorder[SYNC_RX_MAX_REORDER];
    size_t reorder_len;
    unsigned int reorder_limit;


    MUTEX lock;
    COND buf_ready;           /**< Buffer produced by RX callback, or
                               *   buffer emptied by TX callback */
};

static inline void sync_reset_sequence_tracking(struct buffer_mgmt *b,
                                                unsigned int num_in_flight)
{
    if (b == NULL) {
        return;
    }

    if (!b->buffer_seq) {
        b->expected_seq = 0;
        b->next_seq     = 0;
        b->reorder_len  = 0;
        return;
    }

    for (size_t i = 0; i < SYNC_RX_MAX_REORDER; ++i) {
        b->reorder[i].seq        = 0;
        b->reorder[i].buf_idx    = 0;
        b->reorder[i].num_samples = 0;
    }

    for (unsigned int i = 0; i < b->num_buffers; ++i) {
        b->buffer_seq[i] = UINT32_MAX;
    }

    unsigned int limit = num_in_flight;
    if (limit > b->num_buffers) {
        limit = b->num_buffers;
    }

    for (unsigned int i = 0; i < limit; ++i) {
        b->buffer_seq[i] = i;
    }

    b->expected_seq = 0;
    b->next_seq     = limit;
    b->reorder_len  = 0;
    /* Allow a larger reorder window independent of instantaneous slack. */
    if (b->num_buffers > 1) {
        unsigned int capacity = b->num_buffers - 1;
        if (capacity > SYNC_RX_MAX_REORDER) {
            capacity = SYNC_RX_MAX_REORDER;
        }
        b->reorder_limit = capacity;
    } else {
        b->reorder_limit = 0;
    }
}

/* State of API-side sync interface */
typedef enum {
    SYNC_STATE_CHECK_WORKER,
    SYNC_STATE_RESET_BUF_MGMT,
    SYNC_STATE_START_WORKER,
    SYNC_STATE_WAIT_FOR_BUFFER,
    SYNC_STATE_BUFFER_READY,
    SYNC_STATE_USING_BUFFER,
    SYNC_STATE_USING_PACKET_META,
    SYNC_STATE_USING_BUFFER_META
} sync_state;

static inline bool sync_tx_variable_length(bladerf_format format)
{
    return format == BLADERF_FORMAT_PACKET_META ||
           format == BLADERF_FORMAT_SC16_Q11_META ||
           format == BLADERF_FORMAT_SC8_Q7_META;
}

struct sync_meta {
    bool have_timestamp;
    sync_meta_state state; /* State of metadata processing */

    uint8_t *curr_msg;            /* Points to current message in the buffer */
    size_t curr_msg_off;          /* Offset into current message (samples),
                                   * ignoring the 4-samples worth of metadata */
    size_t msg_size;              /* Size of data message */
    unsigned int msg_per_buf;     /* Number of data messages per buffer */
    unsigned int msg_num;         /* Which message within the buffer are we in?
                                   * Range is: 0 to msg_per_buf   */
    unsigned int samples_per_msg; /* Number of samples within a message */
    unsigned int samples_per_ts;  /* Number of samples within a timestamp */

    union {
        /* Used only for RX */
        struct {
            uint64_t
                msg_timestamp;  /* Timestamp contained in the current message */
            uint32_t msg_flags; /* Flags for the current message */
        };

        /* Used only for TX */
        struct {
            bool in_burst;
            bool now;
            bool buffer_ends_in_zeros;
            uint64_t burst_start;
            uint64_t last_burst_end;
        };
    };

    uint64_t curr_timestamp; /* Timestamp at the sample we've
                              * consumed up to */
};

typedef enum {
    SYNC_CONFIG_IDLE,
    SYNC_CONFIG_CHANGING,
    SYNC_CONFIG_RETIRED
} sync_config_state;

struct bladerf_sync {
    MUTEX lock;
    MUTEX *admission;
    COND drained;
    unsigned int active_calls;
    unsigned int waiting_calls;
    uint64_t generation;
    sync_config_state config_state;
    unsigned int rate_controls;
    bool stopping;
    struct bladerf *dev;
    bool initialized;
    sync_state state;
    struct buffer_mgmt buf_mgmt;
    struct stream_config stream_config;
    struct sync_worker *worker;
    struct sync_meta meta;
};

static inline void sync_config_changing(struct bladerf_sync *sync,
                                        bool changing)
{
    if (sync->admission != NULL) {
        MUTEX_LOCK(sync->admission);
        if (changing) {
            sync->config_state = SYNC_CONFIG_CHANGING;
        } else {
            if (sync->config_state == SYNC_CONFIG_RETIRED) {
                ++sync->generation;
            }
            sync->config_state = SYNC_CONFIG_IDLE;
            if (sync->waiting_calls) {
                COND_BROADCAST(&sync->drained);
            }
        }
        MUTEX_UNLOCK(sync->admission);
    }
}

/* A rate reservation keeps new calls out if the device lock is released.
 * Clock changes can proceed before a trigger. Topology changes must drain. */
static inline int sync_wait_for_rate_control(struct bladerf_sync *sync,
                                             struct bladerf *dev,
                                             bool *recheck,
                                             bool *rx_waiting_for_fire)
{
    MUTEX_LOCK(sync->admission);
    if (rx_waiting_for_fire && sync == &dev->rate_streams[BLADERF_RX] &&
        sync->active_calls && dev->board->read_trigger) {
        MUTEX_UNLOCK(sync->admission);
        uint8_t trigger;
        const uint8_t armed = BLADERF_TRIGGER_REG_ARM | BLADERF_TRIGGER_REG_LINE;
        int rc = dev->board->read_trigger(dev, BLADERF_CHANNEL_RX(0),
                                          BLADERF_TRIGGER_J51_1, &trigger);
        if (rc == 0 && (trigger & (armed | BLADERF_TRIGGER_REG_FIRE)) == armed) {
            *rx_waiting_for_fire = true;
            return 0;
        }
        if (rc != 0 && rc != BLADERF_ERR_UNSUPPORTED) {
            return rc;
        }
        MUTEX_LOCK(sync->admission);
    }
    bool waited = sync->active_calls != 0;
    if (waited) {
        MUTEX_UNLOCK(&dev->lock);
        do {
            COND_WAIT(&sync->drained, sync->admission);
        } while (sync->active_calls);
    }
    MUTEX_UNLOCK(sync->admission);
    if (waited) {
        MUTEX_LOCK(&dev->lock);
    }
    if (recheck) {
        *recheck = waited;
    }
    return 0;
}

/* The device lock protects configuration and lifetime. A live TX submitter
 * also reads the timeout under the buffer lock. */
void sync_set_stream_timeout(struct bladerf_sync *sync,
                             unsigned int timeout_ms);

int sync_validate_config(struct bladerf *dev, bladerf_format format,
                         unsigned int num_buffers, unsigned int num_transfers);

/**
 * Create and initialize as synchronous interface handle for the specified
 * device and direction. If the synchronous handle is already initialized, this
 * call will first deinitialize it.
 *
 * The associated stream will be started at the first RX or TX call
 *
 * @return 0 or BLADERF_ERR_* value on failure
 */
int sync_init(struct bladerf_sync *sync,
              struct bladerf *dev,
              bladerf_channel_layout layout,
              bladerf_format format,
              unsigned int num_buffers,
              size_t buffer_size,
              size_t msg_size,
              unsigned int num_transfers,
              unsigned int stream_timeout);

/**
 * Deinitialize the sync handle. This tears down and deallocates the underlying
 * asynchronous stream.
 *
 * @param[inout]    sync    Handle to deinitialize.
 * @return 0 on success or the stop/stream error.
 */
int sync_deinit(struct bladerf_sync *sync);

/* Finish queued TX transfers, reporting failures during an active drain. */
int sync_retire_tx(struct bladerf_sync *sync, bool same_format);

int sync_rx(struct bladerf_sync *sync,
            void *samples,
            unsigned int num_samples,
            struct bladerf_metadata *metadata,
            unsigned int timeout_ms);

int sync_tx(struct bladerf_sync *sync,
            void const *samples,
            unsigned int num_samples,
            struct bladerf_metadata *metadata,
            unsigned int timeout_ms);

unsigned int sync_buf2idx(struct buffer_mgmt *b, void *addr);

void *sync_idx2buf(struct buffer_mgmt *b, unsigned int idx);

int sync_prime_stream(struct bladerf_sync *sync, unsigned int timeout_ms);

#endif
