/*
 * Copyright (C) 2014-2015 Nuand LLC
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
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA
 */

#include <string.h>
#include <errno.h>
#include <inttypes.h>

/* Only switch on the verbose debug prints in this file when we *really* want
 * them. Otherwise, compile them out to avoid excessive log level checks
 * in our data path */
#include "log.h"
#ifndef ENABLE_LIBBLADERF_SYNC_LOG_VERBOSE
#undef log_verbose
#define log_verbose(...)
#endif
#include "minmax.h"
#include "rel_assert.h"

#include "async.h"
#include "sync.h"
#include "sync_worker.h"
#include "metadata.h"

#include "board/board.h"
#include "helpers/timeout.h"
#include "helpers/have_cap.h"
#include "backend/usb/usb.h"

#ifdef ENABLE_LIBBLADERF_SYNC_LOG_VERBOSE
static inline void dump_buf_states(struct bladerf_sync *s)
{
    static char *out      = NULL;
    struct buffer_mgmt *b = &s->buf_mgmt;
    char *statestr        = "UNKNOWN";

    if (out == NULL) {
        out = malloc((b->num_buffers + 1) * sizeof(char));
    }

    if (out == NULL) {
        log_verbose("%s: malloc failed\n");
        return;
    }

    out[b->num_buffers] = '\0';

    for (size_t i = 0; i < b->num_buffers; ++i) {
        switch (b->status[i]) {
            case SYNC_BUFFER_EMPTY:
                out[i] = '_';
                break;
            case SYNC_BUFFER_IN_FLIGHT:
                out[i] = '-';
                break;
            case SYNC_BUFFER_FULL:
                out[i] = '*';
                break;
            case SYNC_BUFFER_PARTIAL:
                out[i] = 'o';
                break;
        }
    }

    switch (s->state) {
        case SYNC_STATE_BUFFER_READY:
            statestr = "BUFFER_READY";
            break;
        case SYNC_STATE_CHECK_WORKER:
            statestr = "CHECK_WORKER";
            break;
        case SYNC_STATE_RESET_BUF_MGMT:
            statestr = "RESET_BUF_MGMT";
            break;
        case SYNC_STATE_START_WORKER:
            statestr = "START_WORKER";
            break;
        case SYNC_STATE_USING_BUFFER:
            statestr = "USING_BUFFER";
            break;
        case SYNC_STATE_USING_BUFFER_META:
            statestr = "USING_BUFFER_META";
            break;
        case SYNC_STATE_USING_PACKET_META:
            statestr = "USING_PACKET_META";
            break;
        case SYNC_STATE_WAIT_FOR_BUFFER:
            statestr = "WAIT_FOR_BUFFER";
            break;
    }

    log_verbose("%s: %s (%s)\n", __FUNCTION__, out, statestr);
}
#else
#define dump_buf_states(...)
#endif  // ENABLE_LIBBLADERF_SYNC_LOG_VERBOSE

static inline size_t samples2bytes(struct bladerf_sync *s, size_t n) {
    return s->stream_config.bytes_per_sample * n;
}

static inline unsigned int msg_per_buf(size_t msg_size, size_t buf_size,
                                       size_t bytes_per_sample)
{
    size_t n = buf_size / (msg_size / bytes_per_sample);
    assert(n <= UINT_MAX);
    return (unsigned int) n;
}

static inline unsigned int samples_per_msg(size_t msg_size,
                                           size_t bytes_per_sample)
{
    size_t n = (msg_size - METADATA_HEADER_SIZE) / bytes_per_sample;
    assert(n <= UINT_MAX);
    return (unsigned int) n;
}

int sync_validate_config(struct bladerf *dev, bladerf_format format,
                         unsigned int num_buffers, unsigned int num_transfers)
{
    if (num_transfers >= num_buffers) {
        return BLADERF_ERR_INVAL;
    }

    if (format == BLADERF_FORMAT_PACKET_META) {
        if (!have_cap_dev(dev, BLADERF_CAP_FW_SHORT_PACKET)) {
            log_error("Firmware does not support short packets. "
                    "Upgrade to at least firmware version 2.4.0.\n");
            return BLADERF_ERR_UNSUPPORTED;
        }

        if (!have_cap_dev(dev, BLADERF_CAP_FPGA_PACKET_META)) {
            log_error("FPGA does not support packet meta format. "
                    "Upgrade to at least FPGA version 0.12.0.\n");
            return BLADERF_ERR_UNSUPPORTED;
        }
    }

    if (format == BLADERF_FORMAT_SC8_Q7 || format == BLADERF_FORMAT_SC8_Q7_META) {
        if (!have_cap_dev(dev, BLADERF_CAP_FPGA_8BIT_SAMPLES)) {
            log_error("FPGA does not support 8bit mode. "
                      "Upgrade to at least FPGA version 0.15.0.\n");
            return BLADERF_ERR_UNSUPPORTED;
        }
    }

    return 0;
}

void sync_set_stream_timeout(struct bladerf_sync *sync, unsigned int timeout_ms)
{
    if (sync->initialized) {
        MUTEX_LOCK(&sync->buf_mgmt.lock);
    }
    sync->stream_config.timeout_ms = timeout_ms;
    if (sync->initialized) {
        MUTEX_UNLOCK(&sync->buf_mgmt.lock);
    }
}

int sync_init(struct bladerf_sync *sync,
              struct bladerf *dev,
              bladerf_channel_layout layout,
              bladerf_format format,
              unsigned int num_buffers,
              size_t buffer_size,
              size_t msg_size,
              unsigned int num_transfers,
              unsigned int stream_timeout)

{
    int status = 0;
    size_t i, bytes_per_sample;
    size_t bytes_per_buffer;
    size_t gpif_buffer_size = USB_MSG_SIZE_SS;
    size_t valid_buffer_size = gpif_buffer_size;
    uint64_t last_burst_end = 0;
    struct bladerf_version fx3_version = FW_LARGER_BUFFER_VERSION;

    status = dev->board->get_fw_version(dev, &fx3_version);
    if (status != 0) {
        log_error("Failed to get FX3 firmware version: %s\n",
                  bladerf_strerror(status));
        return status;
    }

    if (fx3_version.major <= FW_LARGER_BUFFER_VERSION.major &&
        fx3_version.minor < FW_LARGER_BUFFER_VERSION.minor) {
        gpif_buffer_size = USB_MSG_SIZE_SS_LEGACY;
    }

    log_debug("FX3 firmware %u.%u.%u GPIF buffer size: %zu%s\n",
        fx3_version.major, fx3_version.minor, fx3_version.patch,
        gpif_buffer_size, gpif_buffer_size == USB_MSG_SIZE_SS_LEGACY ? " (legacy)" : "");

    if (format == BLADERF_FORMAT_SC16_Q11_PACKED) {
        valid_buffer_size = 3*gpif_buffer_size;
    }

    bytes_per_sample = samples_to_bytes(format, 1);
    bytes_per_buffer = samples_to_bytes(format, buffer_size);
    if (bytes_per_buffer < valid_buffer_size || bytes_per_buffer % valid_buffer_size != 0) {
        size_t original_size = buffer_size;

        /* Round up to the next multiple of valid_buffer_size, ensuring at least one GPIF buffer */
        buffer_size = bytes_per_buffer == 0 ? valid_buffer_size / bytes_per_sample :
                     ((bytes_per_buffer + valid_buffer_size - 1) / valid_buffer_size)
                     * (valid_buffer_size / bytes_per_sample);

        log_warning("Requested buffer size %zu samples (%zu bytes) is invalid. "
                    "Adjusting to %zu samples (%zu bytes).\n",
                    original_size, samples_to_bytes(format, original_size),
                    buffer_size, samples_to_bytes(format, buffer_size));

        bytes_per_buffer = samples_to_bytes(format, buffer_size);
    }

    if ((layout & BLADERF_DIRECTION_MASK) == BLADERF_TX) {
        const bool same_format = sync->initialized &&
                                 sync->stream_config.format == format;
        const bool same_stream = same_format &&
                                 sync->stream_config.layout == layout;
        status = sync_retire_tx(sync, same_stream);
        if (status != 0) {
            return status;
        }
        if (format == BLADERF_FORMAT_SC16_Q11_META ||
            format == BLADERF_FORMAT_SC8_Q7_META) {
            last_burst_end = sync->meta.last_burst_end;
        }
    } else {
        sync_deinit(sync);
    }

    MUTEX_INIT(&sync->lock);

    switch (layout & BLADERF_DIRECTION_MASK) {
        case BLADERF_TX:
            sync->buf_mgmt.submitter = SYNC_TX_SUBMITTER_FN;
            break;
        case BLADERF_RX:
            sync->buf_mgmt.submitter = SYNC_TX_SUBMITTER_INVALID;
            break;
    }

    sync->dev = dev;
    sync->state = SYNC_STATE_CHECK_WORKER;

    sync->buf_mgmt.num_buffers = num_buffers;
    sync->buf_mgmt.resubmit_count = 0;

    sync->stream_config.layout = layout;
    sync->stream_config.format = format;
    sync->stream_config.samples_per_buffer = (unsigned int)buffer_size;
    sync->stream_config.num_xfers = num_transfers;
    sync_set_stream_timeout(sync, stream_timeout);
    sync->stream_config.bytes_per_sample = bytes_per_sample;

    memset(&sync->meta, 0, sizeof(sync->meta));
    sync->meta.last_burst_end = last_burst_end;
    sync->meta.curr_timestamp = last_burst_end;
    sync->meta.state = SYNC_META_STATE_HEADER;
    sync->meta.have_timestamp = false;
    sync->buf_mgmt.overrun_pending = false;
    sync->meta.msg_size = msg_size;
    sync->meta.msg_per_buf = msg_per_buf(msg_size, buffer_size, bytes_per_sample);
    sync->meta.samples_per_msg = samples_per_msg(msg_size, bytes_per_sample);
    sync->meta.samples_per_ts = (layout == BLADERF_RX_X2 || layout == BLADERF_TX_X2) ? 2:1;

    log_verbose("%s: Buffer size (in bytes): %u\n",
                __FUNCTION__, buffer_size * bytes_per_sample);

    log_verbose("%s: Buffer size (in samples): %u\n",
                __FUNCTION__, buffer_size);

    log_verbose("%s: Msg per buffer: %u\n",
                __FUNCTION__, sync->meta.msg_per_buf);

    log_verbose("%s: Samples per msg: %u\n",
                __FUNCTION__, sync->meta.samples_per_msg);

    MUTEX_INIT(&sync->buf_mgmt.lock);
    status = COND_INIT(&sync->buf_mgmt.buf_ready);
    if (status != THREAD_SUCCESS) {
        status = BLADERF_ERR_UNEXPECTED;
        goto destroy_locks;
    }

    sync->buf_mgmt.status = (sync_buffer_status*) malloc(num_buffers * sizeof(sync_buffer_status));
    if (sync->buf_mgmt.status == NULL) {
        status = BLADERF_ERR_MEM;
        goto error;
    }

    sync->buf_mgmt.actual_lengths = (size_t *) malloc(num_buffers * sizeof(size_t));
    if (sync->buf_mgmt.actual_lengths == NULL) {
        status = BLADERF_ERR_MEM;
        goto error;
    }

    if ((layout & BLADERF_DIRECTION_MASK) == BLADERF_RX) {
        sync->buf_mgmt.buffer_seq =
            (uint32_t *)malloc(num_buffers * sizeof(uint32_t));
        if (sync->buf_mgmt.buffer_seq == NULL) {
            status = BLADERF_ERR_MEM;
            goto error;
        }
    } else {
        sync->buf_mgmt.buffer_seq = NULL;
    }

    sync->buf_mgmt.expected_seq = 0;
    sync->buf_mgmt.next_seq     = 0;
    sync->buf_mgmt.reorder_len  = 0;
    sync->buf_mgmt.reorder_limit = 0;

    switch (layout & BLADERF_DIRECTION_MASK) {
        case BLADERF_RX:
            /* When starting up an RX stream, the first 'num_transfers'
             * transfers will be submitted to the USB layer to grab data */
            sync->buf_mgmt.prod_i = num_transfers;
            sync->buf_mgmt.cons_i = 0;
            sync->buf_mgmt.partial_off = 0;

            for (i = 0; i < num_buffers; i++) {
                if (i < num_transfers) {
                    sync->buf_mgmt.status[i] = SYNC_BUFFER_IN_FLIGHT;
                } else {
                    sync->buf_mgmt.status[i] = SYNC_BUFFER_EMPTY;
                }
            }

            sync->meta.msg_timestamp = 0;
            sync->meta.msg_flags = 0;

            sync_reset_sequence_tracking(&sync->buf_mgmt, num_transfers);

            break;

        case BLADERF_TX:
            sync->buf_mgmt.prod_i = 0;
            sync->buf_mgmt.cons_i = BUFFER_MGMT_INVALID_INDEX;
            sync->buf_mgmt.partial_off = 0;

            for (i = 0; i < num_buffers; i++) {
                sync->buf_mgmt.status[i] = SYNC_BUFFER_EMPTY;
            }

            sync->meta.msg_timestamp = 0;
            sync->meta.in_burst = false;
            sync->meta.now = false;
            break;
    }

    status = sync_worker_init(sync);
    if (status < 0) {
        goto error;
    }

    sync->initialized = true;

    return 0;

error:
    free(sync->buf_mgmt.buffer_seq);
    sync->buf_mgmt.buffer_seq = NULL;
    free(sync->buf_mgmt.actual_lengths);
    sync->buf_mgmt.actual_lengths = NULL;
    free(sync->buf_mgmt.status);
    sync->buf_mgmt.status = NULL;
    COND_DESTROY(&sync->buf_mgmt.buf_ready);
destroy_locks:
    MUTEX_DESTROY(&sync->buf_mgmt.lock);
    MUTEX_DESTROY(&sync->lock);
    return status;
}

static int stop_sync(struct bladerf_sync *sync, bool same_format);

int sync_retire_tx(struct bladerf_sync *sync, bool same_format)
{
    if (!sync->initialized) {
        return 0;
    }

    struct bladerf_stream *stream = sync->worker->stream;
    MUTEX_LOCK(&stream->lock);
    bool running = stream->state == STREAM_RUNNING && stream->error_code == 0;
    stream->drain_on_shutdown = running && stream->transfer_timeout != 0;
    MUTEX_UNLOCK(&stream->lock);

    int status = stop_sync(sync, same_format);
    if (running) {
        return status;
    }
    return 0;
}

static int drain_tx_buffers(struct bladerf_sync *sync, bool same_format)
{
    struct buffer_mgmt *b = &sync->buf_mgmt;
    struct timespec deadline, grace;
    unsigned int remaining = sync->worker->stream->transfer_timeout;
    int status             = populate_abs_timeout(&deadline, remaining);
    bool unstarted_burst   = false;
    if (status == 0 && same_format && sync->meta.in_burst && !sync->meta.now) {
        uint64_t now;
        bladerf_sample_rate rate;
        unstarted_burst =
            populate_abs_timeout(&grace, remaining / 2 + remaining % 2) == 0 &&
            sync->dev->board->get_sample_rate(sync->dev, BLADERF_CHANNEL_TX(0),
                                              &rate) == 0 &&
            rate != 0 &&
            sync->dev->board->get_timestamp(sync->dev, BLADERF_TX, &now) == 0 &&
            now < sync->meta.burst_start &&
            sync->meta.burst_start - now >
                ((uint64_t)rate * remaining + 999) / 1000;
    }
    MUTEX_LOCK(&b->lock);
    for (unsigned int i = 0; unstarted_burst && i < b->num_buffers; ++i) {
        if (b->status[i] == SYNC_BUFFER_IN_FLIGHT ||
            b->status[i] == SYNC_BUFFER_FULL) {
            unstarted_burst =
                metadata_get_timestamp(b->buffers[i]) >= sync->meta.burst_start;
        }
    }
    if (unstarted_burst) {
        /* Give the transport a chance to accept queued data and leave time
         * to cancel backpressured transfers before their USB timeout. */
        deadline = grace;
    }
    for (unsigned int i = 0; i < b->num_buffers && status == 0; ++i) {
        while (status == 0 && (b->status[i] == SYNC_BUFFER_IN_FLIGHT ||
                               (b->status[i] == SYNC_BUFFER_FULL &&
                                b->submitter == SYNC_TX_SUBMITTER_CALLBACK))) {
            int error;
            sync_worker_state state =
                sync_worker_get_state(sync->worker, &error);
            if (error != 0 || state != SYNC_WORKER_STATE_RUNNING) {
                status = error ? error : BLADERF_ERR_UNEXPECTED;
                unstarted_burst = false;
                break;
            }
            status = remaining_timeout_ms(&deadline, &remaining);
            if (status == 0) {
                status = COND_TIMED_WAIT(&b->buf_ready, &b->lock, remaining);
            }
        }
    }
    if (status == THREAD_TIMEOUT) {
        status = BLADERF_ERR_TIMEOUT;
    }
    MUTEX_UNLOCK(&b->lock);
    if (status != 0) {
        struct bladerf_stream *stream = sync->worker->stream;
        MUTEX_LOCK(&stream->lock);
        stream->drain_on_shutdown = false;
        MUTEX_UNLOCK(&stream->lock);
        if (unstarted_burst && status == BLADERF_ERR_TIMEOUT) {
            return 0;
        }
    }
    if (status > 0) {
        return BLADERF_ERR_UNEXPECTED;
    }
    return status;
}

static void wait_for_sync_calls(struct bladerf_sync *sync)
{
    if (sync->admission != NULL) {
        MUTEX_LOCK(sync->admission);
        while (sync->active_calls) {
            COND_WAIT(&sync->drained, sync->admission);
        }
        MUTEX_UNLOCK(sync->admission);
    }
}

int sync_deinit(struct bladerf_sync *sync)
{
    int status = stop_sync(sync, false);
    sync->meta.last_burst_end = 0;
    return status;
}

static int stop_sync(struct bladerf_sync *sync, bool same_format)
{
    int status = 0;
    if (sync->initialized) {
        struct bladerf_stream *stream = sync->worker->stream;
        if (sync->admission != NULL) {
            MUTEX_LOCK(sync->admission);
            MUTEX_LOCK(&sync->buf_mgmt.lock);
            sync->stopping = true;
            COND_BROADCAST(&sync->buf_mgmt.buf_ready);
            MUTEX_UNLOCK(&sync->buf_mgmt.lock);
            MUTEX_UNLOCK(sync->admission);
        }
        MUTEX_LOCK(&stream->lock);
        stream->retiring = true;
        COND_BROADCAST(&stream->stream_started);
        MUTEX_UNLOCK(&stream->lock);

        if (stream->drain_on_shutdown) {
            wait_for_sync_calls(sync);
            status = drain_tx_buffers(sync, same_format);
        }

        int result = async_submit_stream_buffer(stream, BLADERF_STREAM_SHUTDOWN,
                                                NULL, 0, false, false);
        if (status == 0) {
            status = result;
        }

        wait_for_sync_calls(sync);

        result = sync_worker_deinit(sync->worker, &sync->buf_mgmt.lock,
                                    &sync->buf_mgmt.buf_ready);
        if (status == 0) {
            status = result;
        }
        sync->worker = NULL;
        COND_DESTROY(&sync->buf_mgmt.buf_ready);

        /* De-allocate our buffer management resources */
        if (sync->buf_mgmt.status) {
            MUTEX_DESTROY(&sync->buf_mgmt.lock);
            free(sync->buf_mgmt.status);
            sync->buf_mgmt.status = NULL;
        }

        if (sync->buf_mgmt.actual_lengths) {
            free(sync->buf_mgmt.actual_lengths);
            sync->buf_mgmt.actual_lengths = NULL;
        }

        if (sync->buf_mgmt.buffer_seq) {
            free(sync->buf_mgmt.buffer_seq);
            sync->buf_mgmt.buffer_seq = NULL;
        }

        MUTEX_DESTROY(&sync->lock);

        if (sync->admission != NULL) {
            MUTEX_LOCK(sync->admission);
        }
        sync->initialized = false;
        sync->stopping = false;
        if (sync->config_state != SYNC_CONFIG_IDLE) {
            sync->config_state = SYNC_CONFIG_RETIRED;
        } else {
            ++sync->generation;
            if (sync->waiting_calls) {
                COND_BROADCAST(&sync->drained);
            }
        }
        if (sync->admission != NULL) {
            MUTEX_UNLOCK(sync->admission);
        }
    }
    return status;
}

static int wait_for_buffer(struct bladerf_sync *s,
                           const struct timespec *deadline,
                           const char *dbg_name,
                           unsigned int dbg_idx)
{
    int status;
    unsigned int timeout_ms = 0;
    int stream_error;
    sync_worker_state worker_state;
    struct buffer_mgmt *b = &s->buf_mgmt;

    if (s->stopping) {
        return BLADERF_ERR_INVAL;
    }
    worker_state = sync_worker_get_state(s->worker, &stream_error);
    if (stream_error != 0 || worker_state == SYNC_WORKER_STATE_IDLE) {
        s->state = SYNC_STATE_CHECK_WORKER;
        return stream_error;
    }

    if (deadline == NULL) {
        log_verbose("%s: Infinite wait for buffer[%d] (status: %d).\n",
                    dbg_name, dbg_idx, b->status[dbg_idx]);
        status = COND_WAIT(&b->buf_ready, &b->lock);
    } else {
        log_verbose("%s: Timed wait for buffer[%d] (status: %d).\n", dbg_name,
                    dbg_idx, b->status[dbg_idx]);
        status = remaining_timeout_ms(deadline, &timeout_ms);
        if (status == 0) {
            status = COND_TIMED_WAIT(&b->buf_ready, &b->lock, timeout_ms);
        }
    }

    if (s->stopping) {
        return BLADERF_ERR_INVAL;
    }
    worker_state = sync_worker_get_state(s->worker, &stream_error);
    if (stream_error != 0 || worker_state == SYNC_WORKER_STATE_IDLE) {
        s->state = SYNC_STATE_CHECK_WORKER;
        return stream_error;
    }

    if (status == THREAD_TIMEOUT || status == BLADERF_ERR_TIMEOUT) {
        log_error("%s: Timed out waiting for buf_ready after %d ms\n",
                  __FUNCTION__, timeout_ms);
        status = BLADERF_ERR_TIMEOUT;
    } else if (status != 0) {
        status = BLADERF_ERR_UNEXPECTED;
    }

    return status;
}

#ifndef SYNC_WORKER_START_TIMEOUT_MS
#   define SYNC_WORKER_START_TIMEOUT_MS 250
#endif

int sync_prime_stream(struct bladerf_sync *sync, unsigned int timeout_ms)
{
    int status;
    unsigned int wait_ms = timeout_ms ? timeout_ms : SYNC_WORKER_START_TIMEOUT_MS;

    if (sync == NULL || !sync->initialized) {
        return 0;
    }

    if ((sync->stream_config.layout & BLADERF_DIRECTION_MASK) != BLADERF_RX) {
        return 0;
    }

    if (sync->worker == NULL) {
        return BLADERF_ERR_INVAL;
    }

    switch (sync_worker_get_state(sync->worker, NULL)) {
        case SYNC_WORKER_STATE_RUNNING:
            return 0;

        case SYNC_WORKER_STATE_IDLE:
            break;

        default:
            return BLADERF_ERR_UNEXPECTED;
    }

    sync_worker_submit_request(sync->worker, SYNC_WORKER_START);

    status = sync_worker_wait_for_state(sync->worker,
                                        SYNC_WORKER_STATE_RUNNING,
                                        wait_ms);

    return status;
}

/* Returns # of timestamps (or time steps) left in a message */
static inline unsigned int ts_remaining(struct bladerf_sync *s)
{
    size_t ret = (s->meta.samples_per_msg - s->meta.curr_msg_off) /
                 s->meta.samples_per_ts;
    assert(ret <= UINT_MAX);

    return (unsigned int) ret;
}

/* Returns # of samples left in a message (SC16Q11 mode only) */
static inline unsigned int left_in_msg(struct bladerf_sync *s)
{
    size_t ret = s->meta.samples_per_msg - s->meta.curr_msg_off;
    assert(ret <= UINT_MAX);

    return (unsigned int) ret;
}

static inline void advance_rx_buffer(struct buffer_mgmt *b)
{
    log_verbose("%s: Marking buf[%u] empty.\n", __FUNCTION__, b->cons_i);

    b->status[b->cons_i] = SYNC_BUFFER_EMPTY;
    b->cons_i = (b->cons_i + 1) % b->num_buffers;
}

static inline unsigned int timestamp_to_msg(struct bladerf_sync *s, uint64_t t)
{
    uint64_t m =  t / s->meta.samples_per_msg;
    assert(m <= UINT_MAX);
    return (unsigned int) m;
}

static int lock_sync_call(struct bladerf_sync *sync,
                          struct timespec *deadline,
                          unsigned int timeout_ms)
{
    int status = 0;
    if (deadline != NULL) {
        status = populate_abs_timeout(deadline, timeout_ms);
        if (status != 0) {
            return status;
        }
    }

    if (sync->admission != NULL) {
        MUTEX_LOCK(sync->admission);
        if (sync->active_calls || sync->rate_controls ||
            sync->config_state != SYNC_CONFIG_IDLE) {
            const uint64_t generation = sync->generation;
            ++sync->waiting_calls;
            while (status == 0 && generation == sync->generation &&
                   (sync->config_state != SYNC_CONFIG_IDLE ||
                    (sync->initialized && !sync->stopping &&
                     (sync->active_calls || sync->rate_controls)))) {
                if (deadline == NULL) {
                    status = COND_WAIT(&sync->drained, sync->admission);
                } else {
                    status = remaining_timeout_ms(deadline, &timeout_ms);
                    if (status == 0) {
                        status = COND_TIMED_WAIT(&sync->drained,
                                                 sync->admission, timeout_ms);
                    }
                }
            }
            if (status == 0 && generation != sync->generation) {
                status = BLADERF_ERR_INVAL;
            }
            if (--sync->waiting_calls == 0) {
                COND_BROADCAST(&sync->drained);
            }
        }
        if (status == THREAD_TIMEOUT) {
            status = BLADERF_ERR_TIMEOUT;
        } else if (status > 0) {
            status = BLADERF_ERR_UNEXPECTED;
        }
        if (status == 0 && (!sync->initialized || sync->stopping)) {
            status = BLADERF_ERR_INVAL;
        }
        if (status == 0) {
            ++sync->active_calls;
        }
        MUTEX_UNLOCK(sync->admission);
    } else if (!sync->initialized) {
        status = BLADERF_ERR_INVAL;
    }
    if (status == 0) {
        MUTEX_LOCK(&sync->lock);
    }
    return status;
}

static void unlock_sync_call(struct bladerf_sync *sync)
{
    MUTEX_UNLOCK(&sync->lock);
    if (sync->admission != NULL) {
        MUTEX_LOCK(sync->admission);
        if (--sync->active_calls == 0 &&
            (sync->stopping || sync->rate_controls || sync->waiting_calls)) {
            COND_BROADCAST(&sync->drained);
        }
        MUTEX_UNLOCK(sync->admission);
    }
}

int sync_rx(struct bladerf_sync *s, void *samples, unsigned num_samples,
            struct bladerf_metadata *user_meta, unsigned int timeout_ms)
{
    struct buffer_mgmt *b;

    int status = 0;
    bool exit_early = false;
    bool copied_data = false;
    unsigned int samples_returned = 0;
    uint8_t *samples_dest = (uint8_t*)samples;
    uint8_t *buf_src = NULL;
    unsigned int samples_to_copy = 0;
    unsigned int samples_per_buffer = 0;
    uint64_t target_timestamp = UINT64_MAX;
    unsigned int pkt_len_dwords = 0;
    unsigned int worker_timeout_ms = SYNC_WORKER_START_TIMEOUT_MS;
    struct timespec deadline;
    struct timespec *wait_deadline = timeout_ms ? &deadline : NULL;

    if (s == NULL || samples == NULL) {
        log_debug("NULL pointer passed to %s\n", __FUNCTION__);
        return BLADERF_ERR_INVAL;
    }

    status = lock_sync_call(s, wait_deadline, timeout_ms);
    if (status != 0) {
        return status;
    }

    if (num_samples % s->meta.samples_per_ts != 0) {
        log_debug("%s: %u samples %% %u channels != 0\n",
                  __FUNCTION__, num_samples, s->meta.samples_per_ts);
        status = BLADERF_ERR_INVAL;
        goto out;
    }

    if (user_meta) {
        user_meta->status = 0;
    }
    if (s->stream_config.format == BLADERF_FORMAT_SC16_Q11_META ||
          s->stream_config.format == BLADERF_FORMAT_SC8_Q7_META ||
          s->stream_config.format == BLADERF_FORMAT_PACKET_META) {
        if (user_meta == NULL) {
            log_debug("NULL metadata pointer passed to %s\n", __FUNCTION__);
            status = BLADERF_ERR_INVAL;
            goto out;
        } else {
            target_timestamp = user_meta->timestamp;
        }
    }

    b = &s->buf_mgmt;
    samples_per_buffer = s->stream_config.samples_per_buffer;

    log_verbose("%s: Requests %u samples.\n", __FUNCTION__, num_samples);

    while (!exit_early && samples_returned < num_samples && status == 0) {
        dump_buf_states(s);

        switch (s->state) {
            case SYNC_STATE_CHECK_WORKER: {
                int stream_error;
                sync_worker_state worker_state =
                    sync_worker_get_state(s->worker, &stream_error);

                /* Propagate stream error back to the caller.
                 * They can call this function again to restart the stream and
                 * try again.
                 */
                if (stream_error != 0) {
                    status = stream_error;
                } else {
                    if (worker_state == SYNC_WORKER_STATE_IDLE) {
                        log_debug("%s: Worker is idle. Going to reset buf "
                                  "mgmt.\n", __FUNCTION__);
                        s->state = SYNC_STATE_RESET_BUF_MGMT;
                    } else if (worker_state == SYNC_WORKER_STATE_RUNNING) {
                        s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                    } else {
                        status = BLADERF_ERR_UNEXPECTED;
                        log_debug("%s: Unexpected worker state=%d\n",
                                __FUNCTION__, worker_state);
                    }
                }

                break;
            }

            case SYNC_STATE_RESET_BUF_MGMT:
                MUTEX_LOCK(&b->lock);
                /* When the RX stream starts up, it will submit the first T
                 * transfers, so the consumer index must be reset to 0 */
                b->cons_i = 0;
                s->meta.have_timestamp = copied_data;
                MUTEX_UNLOCK(&b->lock);
                log_debug("%s: Reset buf_mgmt consumer index\n", __FUNCTION__);
                s->state = SYNC_STATE_START_WORKER;
                break;


            case SYNC_STATE_START_WORKER:
                if (wait_deadline != NULL) {
                    status = remaining_timeout_ms(wait_deadline,
                                                   &worker_timeout_ms);
                    if (status != 0) break;
                    worker_timeout_ms = uint_min(worker_timeout_ms,
                                                 SYNC_WORKER_START_TIMEOUT_MS);
                }
                sync_worker_submit_request(s->worker, SYNC_WORKER_START);

                status = sync_worker_wait_for_state(
                                                s->worker,
                                                SYNC_WORKER_STATE_RUNNING,
                                                worker_timeout_ms);

                if (status == 0) {
                    s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                    log_debug("%s: Worker is now running.\n", __FUNCTION__);
                } else {
                    log_debug("%s: Failed to start worker, (%d)\n",
                              __FUNCTION__, status);
                }
                break;

            case SYNC_STATE_WAIT_FOR_BUFFER:
                MUTEX_LOCK(&b->lock);

                /* Check the buffer state, as the worker may have produced one
                 * since we last queried the status */
                if (b->status[b->cons_i] == SYNC_BUFFER_FULL) {
                    s->state = SYNC_STATE_BUFFER_READY;
                    log_verbose("%s: buffer %u is ready to consume\n",
                                __FUNCTION__, b->cons_i);
                } else {
                    status = wait_for_buffer(s, wait_deadline,
                                             __FUNCTION__, b->cons_i);

                    if (status == 0) {
                        if (b->status[b->cons_i] != SYNC_BUFFER_FULL) {
                            s->state = SYNC_STATE_CHECK_WORKER;
                        } else {
                            s->state = SYNC_STATE_BUFFER_READY;
                            log_verbose("%s: buffer %u is ready to consume\n",
                                        __FUNCTION__, b->cons_i);
                        }
                    }
                }

                MUTEX_UNLOCK(&b->lock);
                break;

            case SYNC_STATE_BUFFER_READY:
                MUTEX_LOCK(&b->lock);
                b->status[b->cons_i] = SYNC_BUFFER_PARTIAL;
                b->partial_off = 0;

                switch (s->stream_config.format) {
                    case BLADERF_FORMAT_SC16_Q11:
                    case BLADERF_FORMAT_SC16_Q11_PACKED:
                    case BLADERF_FORMAT_SC8_Q7:
                        s->state = SYNC_STATE_USING_BUFFER;
                        break;

                    case BLADERF_FORMAT_SC16_Q11_META:
                    case BLADERF_FORMAT_SC8_Q7_META:
                        s->state = SYNC_STATE_USING_BUFFER_META;
                        s->meta.curr_msg_off = 0;
                        s->meta.msg_num = 0;
                        break;

                    case BLADERF_FORMAT_PACKET_META:
                        s->state = SYNC_STATE_USING_PACKET_META;
                        break;

                    default:
                        assert(!"Invalid stream format");
                        status = BLADERF_ERR_UNEXPECTED;
                }

                MUTEX_UNLOCK(&b->lock);
                break;

            case SYNC_STATE_USING_BUFFER: /* SC16Q11 buffers w/o metadata */
                MUTEX_LOCK(&b->lock);

                buf_src = (uint8_t*)b->buffers[b->cons_i];

                samples_to_copy = uint_min(num_samples - samples_returned,
                                           samples_per_buffer - b->partial_off);

                if (s->stream_config.format == BLADERF_FORMAT_SC16_Q11_PACKED) {
                    size_t zz, jj;
                    uint8_t *meta_sample_ptr = buf_src + samples2bytes(s, b->partial_off);
                    int16_t *dest_ptr = (int16_t*)(samples_dest + (4*samples_returned));
                    for (zz = 0, jj = 0; zz < 2*samples_to_copy; zz+=2, jj+=3) {
                        uint16_t i_sample = meta_sample_ptr[jj] |
                            ((uint16_t)(meta_sample_ptr[jj+1] & 0x0f) << 8);
                        uint16_t q_sample = (meta_sample_ptr[jj+1] >> 4) |
                            ((uint16_t)meta_sample_ptr[jj+2] << 4);
                        dest_ptr[zz] = (int16_t)(i_sample << 4) >> 4;
                        dest_ptr[zz+1] = (int16_t)(q_sample << 4) >> 4;
                    }
                } else {
                    memcpy(samples_dest + samples2bytes(s, samples_returned),
                        buf_src + samples2bytes(s, b->partial_off),
                        samples2bytes(s, samples_to_copy));
                }

                b->partial_off += samples_to_copy;
                samples_returned += samples_to_copy;

                log_verbose("%s: Provided %u samples to caller\n",
                            __FUNCTION__, samples_to_copy);

                /* We've finished consuming this buffer and can start looking
                 * for available samples in the next buffer */
                if (b->partial_off >= samples_per_buffer) {

                    /* Check for symptom of out-of-bounds accesses */
                    assert(b->partial_off == samples_per_buffer);

                    advance_rx_buffer(b);
                    s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                }

                MUTEX_UNLOCK(&b->lock);
                break;


            case SYNC_STATE_USING_BUFFER_META: /* SC16Q11 buffers w/ metadata */
                MUTEX_LOCK(&b->lock);

                switch (s->meta.state) {
                    case SYNC_META_STATE_HEADER:

                        assert(s->meta.msg_num < s->meta.msg_per_buf);

                        buf_src = (uint8_t*)b->buffers[b->cons_i];

                        s->meta.curr_msg =
                            buf_src + s->meta.msg_size * s->meta.msg_num;

                        s->meta.msg_timestamp =
                            metadata_get_timestamp(s->meta.curr_msg);

                        s->meta.msg_flags =
                            metadata_get_flags(s->meta.curr_msg);

                        user_meta->status |= s->meta.msg_flags &
                           (BLADERF_META_FLAG_RX_HW_MINIEXP1 |
                              BLADERF_META_FLAG_RX_HW_MINIEXP2);
                        if (s->meta.msg_flags & BLADERF_META_FLAG_RX_HW_UNDERFLOW) {
                            user_meta->status |= BLADERF_META_STATUS_RX_HW_UNDERFLOW;
                        }

                        s->meta.curr_msg_off = 0;

                        /* We've encountered a discontinuity and need to return
                         * what we have so far, setting the status flags */
                        if (s->meta.have_timestamp &&
                            s->meta.msg_timestamp != s->meta.curr_timestamp) {

                            user_meta->status |= BLADERF_META_STATUS_OVERRUN;
                            exit_early = copied_data;
                            log_debug("Sample discontinuity detected @ "
                                      "buffer %u, message %u: Expected t=%llu, "
                                      "got t=%llu\n",
                                      b->cons_i, s->meta.msg_num,
                                      (unsigned long long)s->meta.curr_timestamp,
                                      (unsigned long long)s->meta.msg_timestamp);

                        } else {
                            log_verbose("Got header for message %u: "
                                        "t_new=%u, t_old=%u\n",
                                        s->meta.msg_num,
                                        s->meta.msg_timestamp,
                                        s->meta.curr_timestamp);
                        }

                        s->meta.have_timestamp = true;
                        s->meta.curr_timestamp = s->meta.msg_timestamp;
                        s->meta.state = SYNC_META_STATE_SAMPLES;
                        break;

                    case SYNC_META_STATE_SAMPLES:
                        if (!copied_data &&
                            (user_meta->flags & BLADERF_META_FLAG_RX_NOW) == 0 &&
                            target_timestamp < s->meta.curr_timestamp) {

                            log_debug("Current timestamp is %llu, "
                                      "target=%llu (user=%llu)\n",
                                      (unsigned long long)s->meta.curr_timestamp,
                                      (unsigned long long)target_timestamp,
                                      (unsigned long long)user_meta->timestamp);

                            status = BLADERF_ERR_TIME_PAST;
                        } else if ((user_meta->flags & BLADERF_META_FLAG_RX_NOW) ||
                                   target_timestamp == s->meta.curr_timestamp) {

                            /* Copy the request amount up to the end of a
                             * this message in the current buffer */
                            samples_to_copy =
                                uint_min(num_samples - samples_returned,
                                         left_in_msg(s));

                            memcpy(samples_dest + samples2bytes(s, samples_returned),
                                   s->meta.curr_msg +
                                        METADATA_HEADER_SIZE +
                                        samples2bytes(s, s->meta.curr_msg_off),
                                   samples2bytes(s, samples_to_copy));

                            samples_returned += samples_to_copy;
                            s->meta.curr_msg_off += samples_to_copy;

                            if (!copied_data &&
                                (user_meta->flags & BLADERF_META_FLAG_RX_NOW)) {

                                /* Provide the user with the timestamp at the
                                 * first returned sample when the
                                 * NOW flag has been provided */
                                user_meta->timestamp = s->meta.curr_timestamp;
                                log_verbose("Updated user meta timestamp with: "
                                            "%llu\n", (unsigned long long)
                                            user_meta->timestamp);
                            }

                            copied_data = true;

                            s->meta.curr_timestamp += samples_to_copy / s->meta.samples_per_ts;

                            /* We've begun copying samples, so our target will
                             * just keep tracking the current timestamp. */
                            target_timestamp = s->meta.curr_timestamp;

                            log_verbose("After copying samples, t=%llu\n",
                                        (unsigned long long)s->meta.curr_timestamp);

                            if (left_in_msg(s) == 0) {
                                assert(s->meta.curr_msg_off == s->meta.samples_per_msg);

                                s->meta.state = SYNC_META_STATE_HEADER;
                                s->meta.msg_num++;

                                if (s->meta.msg_num >= s->meta.msg_per_buf) {
                                    assert(s->meta.msg_num == s->meta.msg_per_buf);
                                    advance_rx_buffer(b);
                                    s->meta.msg_num = 0;
                                    s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                                }
                            }

                        } else {
                            const uint64_t time_delta = target_timestamp - s->meta.curr_timestamp;
                            uint64_t samples_left = time_delta * s->meta.samples_per_ts;
                            uint64_t left_in_buffer =
                                (uint64_t) s->meta.samples_per_msg *
                                    (s->meta.msg_per_buf - s->meta.msg_num);

                            /* Account for current position in buffer */
                            left_in_buffer -= s->meta.curr_msg_off;

                            if (samples_left >= left_in_buffer) {
                                /* Discard the remainder of this buffer */
                                s->meta.curr_timestamp +=
                                    left_in_buffer / s->meta.samples_per_ts;
                                advance_rx_buffer(b);
                                s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                                s->meta.state = SYNC_META_STATE_HEADER;

                                log_verbose("%s: Discarding rest of buffer.\n",
                                            __FUNCTION__);

                            } else if (time_delta <= ts_remaining(s)) {
                                /* Fast forward within the current message */
                                assert(time_delta <= SIZE_MAX);

                                s->meta.curr_msg_off += (size_t)samples_left;
                                s->meta.curr_timestamp += time_delta;

                                log_verbose("%s: Seeking within message (t=%llu)\n",
                                            __FUNCTION__,
                                            s->meta.curr_timestamp);
                            } else {
                                const unsigned int messages = timestamp_to_msg(
                                    s, samples_left + s->meta.curr_msg_off);
                                s->meta.state = SYNC_META_STATE_HEADER;
                                s->meta.msg_num += messages;
                                s->meta.curr_timestamp = s->meta.msg_timestamp +
                                    (uint64_t)messages *
                                    s->meta.samples_per_msg / s->meta.samples_per_ts;

                                log_verbose("%s: Seeking to message %u.\n",
                                            __FUNCTION__, s->meta.msg_num);
                            }
                        }
                        break;

                    default:
                        assert(!"Invalid state");
                        status = BLADERF_ERR_UNEXPECTED;
                }

                MUTEX_UNLOCK(&b->lock);
                break;

            case SYNC_STATE_USING_PACKET_META: /* Packet buffers w/ metadata */
                MUTEX_LOCK(&b->lock);

                buf_src = (uint8_t*)b->buffers[b->cons_i];
                user_meta->actual_count = 0;
                if (b->actual_lengths[b->cons_i] == 0) {
                    if (wait_deadline != NULL) {
                        unsigned int remaining_ms;
                        status = remaining_timeout_ms(wait_deadline, &remaining_ms);
                    }
                } else if (b->actual_lengths[b->cons_i] < METADATA_HEADER_SIZE / 4) {
                    status = BLADERF_ERR_UNEXPECTED;
                } else {
                    user_meta->flags = metadata_get_packet_flags(buf_src);
                    user_meta->timestamp = metadata_get_timestamp(buf_src);
                    pkt_len_dwords = metadata_get_packet_len(buf_src);
                    const unsigned int packet_dwords =
                        pkt_len_dwords + METADATA_HEADER_SIZE / 4;
                    if (packet_dwords > samples_per_buffer ||
                        packet_dwords > b->actual_lengths[b->cons_i]) {
                        status = BLADERF_ERR_UNEXPECTED;
                    } else if (pkt_len_dwords > num_samples) {
                        status = BLADERF_ERR_INVAL;
                    } else if (pkt_len_dwords > 0) {
                        samples_returned += num_samples;
                        user_meta->actual_count = pkt_len_dwords;
                        memcpy(samples_dest, buf_src + METADATA_HEADER_SIZE,
                               samples2bytes(s, pkt_len_dwords));
                    }
                }

                if (status != BLADERF_ERR_INVAL) {
                    advance_rx_buffer(b);
                    s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                }
                MUTEX_UNLOCK(&b->lock);
                break;


        }
    }

    if (user_meta && s->stream_config.format != BLADERF_FORMAT_PACKET_META) {
        user_meta->actual_count = samples_returned;
        if (samples_returned != 0) {
            MUTEX_LOCK(&b->lock);
            if (b->overrun_pending) {
                user_meta->status |= BLADERF_META_STATUS_OVERRUN;
                b->overrun_pending = false;
            }
            MUTEX_UNLOCK(&b->lock);
        }
    }

out:
    unlock_sync_call(s);
    return status;
}

/* Assumes buffer lock is held */
static int advance_tx_buffer(struct bladerf_sync *s, struct buffer_mgmt *b,
                             const struct timespec *deadline)
{
    int status = 0;
    const unsigned int idx = b->prod_i;

    if (b->submitter == SYNC_TX_SUBMITTER_FN) {
        /* Mark buffer in flight because we're going to send it out.
         * This ensures that if the callback fires before this function
         * completes, its state will be correct. */
        b->status[idx] = SYNC_BUFFER_IN_FLIGHT;

        unsigned int submit_timeout_ms = s->stream_config.timeout_ms;

        size_t len;
        if (sync_tx_variable_length(s->stream_config.format)) {
            len = b->actual_lengths[idx];
        } else {
            len = async_stream_buf_bytes(s->worker->stream);
        }

        /* If the last transfer finished while unlocked, no callback
         * remains to pick up a deferred buffer. */
        do {
            b->tx_slot_released = false;
            MUTEX_UNLOCK(&b->lock);
            status = 0;
            if (deadline != NULL) {
                unsigned int remaining_ms;
                status = remaining_timeout_ms(deadline, &remaining_ms);
                if (status == 0 && (submit_timeout_ms == 0 ||
                                    remaining_ms < submit_timeout_ms)) {
                    submit_timeout_ms = remaining_ms;
                }
            }
            if (status == 0) {
                status = async_submit_stream_buffer(
                    s->worker->stream, b->buffers[idx], &len,
                    submit_timeout_ms, true, true);
            }
            MUTEX_LOCK(&b->lock);
        } while (status == BLADERF_ERR_WOULD_BLOCK && b->tx_slot_released);

        if (status == 0) {
            log_verbose("%s: buf[%u] submitted.\n",
                        __FUNCTION__, idx);

        } else if (status == BLADERF_ERR_WOULD_BLOCK) {
            log_verbose("%s: Deferring buf[%u] submission to worker callback.\n",
                        __FUNCTION__, idx);

            /* Mark this buffer as being full of data, but not in flight */
            b->status[idx] = SYNC_BUFFER_FULL;

            /* Assign callback the duty of submitting deferred buffers,
             * and use buffer_mgmt.cons_i to denote which it should submit
             * (i.e., consume). */
            b->submitter = SYNC_TX_SUBMITTER_CALLBACK;
            b->cons_i = idx;

            /* This is expected and we are handling it. Don't propagate this
             * status back up */
            status = 0;
        } else {
            /* Unmark this as being in flight */
            b->status[idx] = SYNC_BUFFER_FULL;
            s->state = SYNC_STATE_CHECK_WORKER;

            log_debug("%s: Failed to submit buf[%u].\n", __FUNCTION__, idx);
            return status;
       }
    } else {
        /* We are not submitting this buffer; this is deffered to the worker
         * call back. Just update its state to being full of samples. */
        b->status[idx] = SYNC_BUFFER_FULL;
    }

    /* Advance "producer" insertion index. */
    b->prod_i = (idx + 1) % b->num_buffers;

    /* Determine our next state based upon the state of the next buffer we
     * want to use. */
    if (b->status[b->prod_i] == SYNC_BUFFER_EMPTY) {
        /* Buffer is empty and ready for use */
        s->state = SYNC_STATE_BUFFER_READY;
    } else {
        /* We'll have to wait on this buffer to become ready. First, we'll
         * verify that the worker is running. */
        s->state = SYNC_STATE_CHECK_WORKER;
    }

    return status;
}

static inline bool timestamp_in_past(struct bladerf_metadata *user_meta,
                                     struct bladerf_sync *s)
{
    const bool in_past = user_meta->timestamp < s->meta.curr_timestamp;

    if (in_past) {
        log_debug("Provided timestamp=%"PRIu64" is in past: current=%"PRIu64"\n",
                  user_meta->timestamp, s->meta.curr_timestamp);
    }

    return in_past;
}

struct tx_options {
    bool flush;
    bool zero_pad;
};

static inline int handle_tx_parameters(struct bladerf_metadata *user_meta,
                                       struct bladerf_sync *s,
                                       struct tx_options *options)
{
    if (s->stream_config.format == BLADERF_FORMAT_SC16_Q11_META ||
        s->stream_config.format == BLADERF_FORMAT_SC8_Q7_META) {
        if (user_meta == NULL) {
            log_debug("NULL metadata pointer passed to %s\n", __FUNCTION__);
            return BLADERF_ERR_INVAL;
        }

        if (user_meta->flags & BLADERF_META_FLAG_TX_BURST_START) {
            bool now = user_meta->flags & BLADERF_META_FLAG_TX_NOW;

            if (s->meta.in_burst) {
                log_debug("%s: BURST_START provided while already in a burst.\n",
                          __FUNCTION__);
                return BLADERF_ERR_INVAL;
            } else if (!now && timestamp_in_past(user_meta, s)) {
                return BLADERF_ERR_TIME_PAST;
            }

            s->meta.in_burst = true;
            if (now) {
                s->meta.now         = true;
                s->meta.burst_start = 0;
                log_verbose("%s: Starting burst \"now\"\n", __FUNCTION__);
            } else {
                s->meta.curr_timestamp = user_meta->timestamp;
                s->meta.burst_start    = user_meta->timestamp;
                log_verbose("%s: Starting burst @ %llu\n", __FUNCTION__,
                            (unsigned long long)s->meta.curr_timestamp);
            }

            if (user_meta->flags & BLADERF_META_FLAG_TX_UPDATE_TIMESTAMP) {
                log_debug("UPDATE_TIMESTAMP ignored; BURST_START flag was used.\n");
            }

        } else if (user_meta->flags & BLADERF_META_FLAG_TX_NOW) {
            log_debug("%s: TX_NOW was specified without BURST_START.\n",
                    __FUNCTION__);
            return BLADERF_ERR_INVAL;
        } else if (user_meta->flags & BLADERF_META_FLAG_TX_UPDATE_TIMESTAMP) {
            if (timestamp_in_past(user_meta, s)) {
                return BLADERF_ERR_TIME_PAST;
            } else {
                options->zero_pad = true;
            }
        }

        if (user_meta->flags & BLADERF_META_FLAG_TX_BURST_END) {
            if (s->meta.in_burst) {
                options->flush = true;
            } else {
                log_debug("%s: BURST_END provided while not in a burst.\n",
                          __FUNCTION__);
                return BLADERF_ERR_INVAL;
            }
        }

        user_meta->status = 0;
    }

    return 0;
}

static inline void advance_tx_samples(struct sync_meta *meta, size_t samples)
{
    const size_t partial = meta->curr_msg_off % meta->samples_per_ts;
    meta->curr_msg_off += samples;
    meta->curr_timestamp += (partial + samples) / meta->samples_per_ts;
}

int sync_tx(struct bladerf_sync *s,
            void const *samples,
            unsigned int num_samples,
            struct bladerf_metadata *user_meta,
            unsigned int timeout_ms)
{
    struct buffer_mgmt *b = NULL;

    int status                      = 0;
    unsigned int samples_written    = 0;
    unsigned int samples_to_copy    = 0;
    unsigned int samples_per_buffer = 0;
    uint8_t const *samples_src      = (uint8_t const *)samples;
    unsigned int worker_timeout_ms = SYNC_WORKER_START_TIMEOUT_MS;
    uint8_t *buf_dest               = NULL;
    struct tx_options op            = {
        FIELD_INIT(.flush, false), FIELD_INIT(.zero_pad, false),
    };
    struct timespec deadline;
    struct timespec *wait_deadline = timeout_ms ? &deadline : NULL;

    log_verbose("%s: called for %u samples.\n", __FUNCTION__, num_samples);

    if (s == NULL || samples == NULL) {
        return BLADERF_ERR_INVAL;
    }

    status = lock_sync_call(s, wait_deadline, timeout_ms);
    if (status != 0) {
        return status;
    }

    if (s->stream_config.format == BLADERF_FORMAT_PACKET_META &&
        (num_samples > UINT16_MAX ||
         samples2bytes(s, num_samples) + METADATA_HEADER_SIZE >
         samples2bytes(s, s->stream_config.samples_per_buffer))) {
        status = BLADERF_ERR_INVAL;
        goto out;
    }

    const bool was_in_burst = s->meta.in_burst;
    const uint64_t previous_timestamp = s->meta.curr_timestamp;
    status = handle_tx_parameters(user_meta, s, &op);
    if (status != 0) {
        goto out;
    }

    b                  = &s->buf_mgmt;
    samples_per_buffer = s->stream_config.samples_per_buffer;

    unsigned int messages = s->meta.msg_per_buf;
    while (status == 0 && ((samples_written < num_samples) || op.flush)) {
        switch (s->state) {
            case SYNC_STATE_CHECK_WORKER: {
                int stream_error;
                sync_worker_state worker_state =
                    sync_worker_get_state(s->worker, &stream_error);

                if (stream_error != 0) {
                    status = stream_error;
                } else {
                    if (worker_state == SYNC_WORKER_STATE_IDLE) {
                        /* No need to reset any buffer management for TX since
                         * the TX stream does not submit an initial set of
                         * buffers.  Therefore the RESET_BUF_MGMT state is
                         * skipped here. */
                        s->state = SYNC_STATE_START_WORKER;
                    } else {
                        /* Worker is running - continue onto checking for and
                         * potentially waiting for an available buffer */
                        s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                    }
                }
                break;
            }

            case SYNC_STATE_RESET_BUF_MGMT:
                assert(!"Bug");
                break;

            case SYNC_STATE_START_WORKER:
                if (wait_deadline != NULL) {
                    status = remaining_timeout_ms(wait_deadline,
                                                   &worker_timeout_ms);
                    if (status != 0) break;
                    worker_timeout_ms = uint_min(worker_timeout_ms,
                                                 SYNC_WORKER_START_TIMEOUT_MS);
                }
                sync_worker_submit_request(s->worker, SYNC_WORKER_START);

                status = sync_worker_wait_for_state(
                    s->worker, SYNC_WORKER_STATE_RUNNING,
                    worker_timeout_ms);

                if (status == 0) {
                    s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                    log_debug("%s: Worker is now running.\n", __FUNCTION__);
                }
                break;

            case SYNC_STATE_WAIT_FOR_BUFFER:
                MUTEX_LOCK(&b->lock);

                /* Check the buffer state, as the worker may have consumed one
                 * since we last queried the status */
                if (b->status[b->prod_i] == SYNC_BUFFER_EMPTY) {
                    s->state = SYNC_STATE_BUFFER_READY;
                } else if (b->status[b->prod_i] == SYNC_BUFFER_FULL &&
                           b->submitter == SYNC_TX_SUBMITTER_FN) {
                    status = advance_tx_buffer(s, b, wait_deadline);
                } else {
                    status = wait_for_buffer(s, wait_deadline,
                                             __FUNCTION__, b->prod_i);
                }

                MUTEX_UNLOCK(&b->lock);
                break;

            case SYNC_STATE_BUFFER_READY:
                MUTEX_LOCK(&b->lock);
                b->status[b->prod_i] = SYNC_BUFFER_PARTIAL;
                b->partial_off       = 0;

                switch (s->stream_config.format) {
                    case BLADERF_FORMAT_SC16_Q11:
                    case BLADERF_FORMAT_SC16_Q11_PACKED:
                    case BLADERF_FORMAT_SC8_Q7:
                        s->state = SYNC_STATE_USING_BUFFER;
                        break;

                    case BLADERF_FORMAT_SC16_Q11_META:
                    case BLADERF_FORMAT_SC8_Q7_META:
                        s->state             = SYNC_STATE_USING_BUFFER_META;
                        s->meta.curr_msg_off = 0;
                        s->meta.msg_num      = 0;
                        break;

                    case BLADERF_FORMAT_PACKET_META:
                        s->state             = SYNC_STATE_USING_PACKET_META;
                        s->meta.curr_msg_off = 0;
                        s->meta.msg_num      = 0;
                        break;

                    default:
                        assert(!"Invalid stream format");
                        status = BLADERF_ERR_UNEXPECTED;
                }

                MUTEX_UNLOCK(&b->lock);
                break;


            case SYNC_STATE_USING_BUFFER:
                MUTEX_LOCK(&b->lock);

                buf_dest        = (uint8_t *)b->buffers[b->prod_i];
                samples_to_copy = uint_min(num_samples - samples_written,
                                           samples_per_buffer - b->partial_off);

                if (s->stream_config.format == BLADERF_FORMAT_SC16_Q11_PACKED) {
                    size_t zz, jj;
                    uint8_t *packed_dest = buf_dest + samples2bytes(s, b->partial_off);
                    int16_t const *src_ptr = (int16_t const *)(samples_src + 2*sizeof(int16_t)*samples_written);
                    for (zz = 0, jj = 0; zz < samples_to_copy * 2; zz += 2, jj += 3) {
                        uint16_t i_sample = (uint16_t)src_ptr[zz];
                        uint16_t q_sample = (uint16_t)src_ptr[zz+1];
                        packed_dest[jj] = (uint8_t)i_sample;
                        packed_dest[jj+1] = (uint8_t)((i_sample >> 8) & 0x0f) |
                            (uint8_t)(q_sample << 4);
                        packed_dest[jj+2] = (uint8_t)(q_sample >> 4);
                    }
                } else {
                    memcpy(buf_dest + samples2bytes(s, b->partial_off),
                           samples_src + samples2bytes(s, samples_written),
                           samples2bytes(s, samples_to_copy));
                }

                b->partial_off += samples_to_copy;
                samples_written += samples_to_copy;

                log_verbose("%s: Buffered %u samples from caller\n",
                            __FUNCTION__, samples_to_copy);

                if (b->partial_off >= samples_per_buffer) {
                    /* Check for symptom of out-of-bounds accesses */
                    assert(b->partial_off == samples_per_buffer);

                    /* Submit buffer and advance to the next one */
                    status = advance_tx_buffer(s, b, wait_deadline);
                }

                MUTEX_UNLOCK(&b->lock);
                break;

            case SYNC_STATE_USING_BUFFER_META: /* SC16Q11 buffers w/ metadata */
                MUTEX_LOCK(&b->lock);

                switch (s->meta.state) {
                    case SYNC_META_STATE_HEADER:
                        buf_dest = (uint8_t *)b->buffers[b->prod_i];

                        s->meta.curr_msg =
                            buf_dest + s->meta.msg_size * s->meta.msg_num;

                        log_verbose("%s: Set curr_msg to: %p (buf @ %p)\n",
                                    __FUNCTION__, s->meta.curr_msg, buf_dest);

                        s->meta.curr_msg_off = 0;

                        if (op.zero_pad && s->meta.msg_num == 0 &&
                            s->meta.buffer_ends_in_zeros) {
                            const uint64_t msg_ticks =
                                s->meta.samples_per_msg / s->meta.samples_per_ts;
                            const uint64_t buffer_ticks =
                                msg_ticks * s->meta.msg_per_buf;
                            const uint64_t gap =
                                user_meta->timestamp - s->meta.curr_timestamp;

                            /* Skip whole-buffer gaps. Start with a silent GPIF
                             * message so FIFO prefetch cannot expose payload
                             * while waiting for the scheduled timestamp. */
                            if (gap >= buffer_ticks + msg_ticks) {
                                s->meta.curr_timestamp =
                                    user_meta->timestamp - msg_ticks;
                                s->meta.now = false;
                            }
                        }
                        if (s->meta.now) {
                            // fifo_reader.vhd defines "constant META_NOW" as all 1's
                            // fifo_reader.vhd also subtracts 1 from the timestamp it receives
                            // Sending 0 here becomes 0 - 1 in fifo_reader.vhd which wraps to all 1's and signals "tx now"
                            metadata_set(s->meta.curr_msg, 0, 0);
                        } else {
                            metadata_set(s->meta.curr_msg,
                                         s->meta.curr_timestamp, 0);
                        }

                        s->meta.state = SYNC_META_STATE_SAMPLES;

                        log_verbose("%s: Filled in header (t=%llu)\n",
                                    __FUNCTION__,
                                    (unsigned long long)s->meta.curr_timestamp);
                        break;

                    case SYNC_META_STATE_SAMPLES:
                        if (op.zero_pad) {
                            const uint64_t delta =
                                user_meta->timestamp - s->meta.curr_timestamp;

                            size_t to_zero;

                            log_verbose("%s: User requested zero padding to "
                                        "t=%" PRIu64 " (%" PRIu64 " + %" PRIu64
                                        ")\n",
                                        __FUNCTION__, user_meta->timestamp,
                                        s->meta.curr_timestamp, delta);

                            if (delta <= left_in_msg(s) /
                                         s->meta.samples_per_ts) {
                                to_zero = (size_t)delta * s->meta.samples_per_ts;
                                if (delta != 0) {
                                    to_zero -= s->meta.curr_msg_off %
                                               s->meta.samples_per_ts;
                                }

                                log_verbose("%s: Padded subset of msg "
                                            "(%" PRIu64 " samples)\n",
                                            __FUNCTION__, (uint64_t)to_zero);
                            } else {
                                to_zero = left_in_msg(s);

                                log_verbose("%s: Padded remainder of msg "
                                            "(%" PRIu64 " samples)\n",
                                            __FUNCTION__, (uint64_t)to_zero);
                            }

                            memset(s->meta.curr_msg + METADATA_HEADER_SIZE +
                                       samples2bytes(s, s->meta.curr_msg_off),
                                   0, samples2bytes(s, to_zero));

                            advance_tx_samples(&s->meta, to_zero);
                            if (s->meta.curr_timestamp ==
                                user_meta->timestamp) {
                                op.zero_pad = false;
                            }
                        }

                        samples_to_copy = uint_min(
                            num_samples - samples_written, left_in_msg(s));

                        if (samples_to_copy != 0) {
                            /* We have user data to copy into the current
                             * message within the buffer */
                            memcpy(s->meta.curr_msg + METADATA_HEADER_SIZE +
                                       samples2bytes(s, s->meta.curr_msg_off),
                                   samples_src +
                                       samples2bytes(s, samples_written),
                                   samples2bytes(s, samples_to_copy));

                            advance_tx_samples(&s->meta, samples_to_copy);

                            samples_written += samples_to_copy;

                            log_verbose("%s: Copied %u samples. "
                                        "Current message offset is now: %u\n",
                                        __FUNCTION__, samples_to_copy,
                                        s->meta.curr_msg_off);
                        }

                        if (left_in_msg(s) != 0 && op.flush) {
                            /* We're ending this buffer early and need to
                             * flush the remaining samples by setting all
                             * samples in the messages to (0 + 0j) */
                            const unsigned int to_zero = left_in_msg(s);

                            const size_t off =
                                METADATA_HEADER_SIZE +
                                samples2bytes(s, s->meta.curr_msg_off);

                            /* If we're here, we should have already copied
                             * all requested data to the buffer */
                            assert(num_samples == samples_written);

                            memset(s->meta.curr_msg + off, 0,
                                   samples2bytes(s, to_zero));

                            log_verbose(
                                "%s: Flushed %u samples @ %u (0x%08x)\n",
                                __FUNCTION__, to_zero, s->meta.curr_msg_off,
                                off);

                            /* Keep the last silent message at its original
                             * time so the next burst sees the same boundary. */
                            if (!s->meta.now &&
                                to_zero >= 3 * s->meta.samples_per_ts &&
                                s->meta.msg_num + 2 < messages) {
                                const uint64_t skip =
                                    messages - s->meta.msg_num - 2;
                                s->meta.curr_timestamp +=
                                    skip * (s->meta.samples_per_msg /
                                            s->meta.samples_per_ts);
                                messages = s->meta.msg_num + 2;
                            }
                            advance_tx_samples(&s->meta, to_zero);
                        }

                        if (left_in_msg(s) == 0) {
                            s->meta.msg_num++;
                            s->meta.state = SYNC_META_STATE_HEADER;

                            log_verbose("%s: Advancing to next message (%u)\n",
                                        __FUNCTION__, s->meta.msg_num);
                        }

                        if (s->meta.msg_num >= messages) {
                            assert(s->meta.msg_num == messages);

                            /* The LMS6002D holds its last DAC level unless
                             * each channel ends with three zero frames. */
                            static const uint32_t zeros[3][2] = { { 0 } };
                            const size_t tail_bytes =
                                samples2bytes(s, 3 * s->meta.samples_per_ts);
                            const uint8_t *end =
                                s->meta.curr_msg + s->meta.msg_size;
                            s->meta.buffer_ends_in_zeros =
                                memcmp(end - tail_bytes, zeros, tail_bytes) == 0;
                            if (op.flush && samples_written == num_samples) {
                                op.flush = !s->meta.buffer_ends_in_zeros;
                            }

                            b->actual_lengths[b->prod_i] =
                                messages * s->meta.msg_size;
                            status = advance_tx_buffer(s, b, wait_deadline);

                            s->meta.msg_num = 0;
                            if (status == 0) {
                                s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                            }
                        }

                        break;

                    default:
                        assert(!"Invalid state");
                        status = BLADERF_ERR_UNEXPECTED;
                }

                MUTEX_UNLOCK(&b->lock);
                break;

            case SYNC_STATE_USING_PACKET_META: /* Packet buffers w/ metadata */
                MUTEX_LOCK(&b->lock);

                buf_dest = (uint8_t *)b->buffers[b->prod_i];

                memcpy(buf_dest + METADATA_HEADER_SIZE, samples_src, num_samples*4);

                b->actual_lengths[b->prod_i] = samples2bytes(s, num_samples) + METADATA_HEADER_SIZE;

                metadata_set_packet(buf_dest, 0, 0, num_samples, 0, 0);

                samples_written = num_samples;

                status = advance_tx_buffer(s, b, wait_deadline);

                s->meta.msg_num = 0;
                if (status == 0) {
                    s->state = SYNC_STATE_WAIT_FOR_BUFFER;
                } else {
                    b->status[b->prod_i] = SYNC_BUFFER_EMPTY;
                }

                MUTEX_UNLOCK(&b->lock);
                break;

        }
    }

    if (status != 0 && samples_written == 0 && !was_in_burst &&
        s->meta.in_burst) {
        s->meta.in_burst = false;
        s->meta.now = false;
        s->meta.burst_start = 0;
        s->meta.curr_timestamp = previous_timestamp;
    }

    if (status == 0 &&
        (s->stream_config.format == BLADERF_FORMAT_SC16_Q11_META ||
         s->stream_config.format == BLADERF_FORMAT_SC8_Q7_META) &&
        (user_meta->flags & BLADERF_META_FLAG_TX_BURST_END)) {
        s->meta.in_burst = false;
        s->meta.now      = false;
    }

out:
    unlock_sync_call(s);
    return status;
}

unsigned int sync_buf2idx(struct buffer_mgmt *b, void *addr)
{
    unsigned int i;

    for (i = 0; i < b->num_buffers; i++) {
        if (b->buffers[i] == addr) {
            return i;
        }
    }

    assert(!"Bug: Buffer not found.");

    /* Assertions are intended to always remain on. If someone turned them
     * off, do the best we can...complain loudly and clobber a buffer */
    log_critical("Bug: Buffer not found.");
    return 0;
}
