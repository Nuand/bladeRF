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

#include <stdint.h>
#include <stdlib.h>
#include <errno.h>

#include "log.h"

#include "backend/usb/usb.h"

#include "async.h"
#include "board/board.h"
#include "helpers/timeout.h"
#include "helpers/have_cap.h"

int async_init_stream(struct bladerf_stream **stream,
                      struct bladerf *dev,
                      bladerf_stream_cb callback,
                      void ***buffers,
                      size_t num_buffers,
                      bladerf_format format,
                      size_t samples_per_buffer,
                      size_t num_transfers,
                      void *user_data)
{
    struct bladerf_stream *lstream;
    size_t buffer_size_bytes;
    size_t gpif_buffer_size = USB_MSG_SIZE_SS;
    struct bladerf_version fx3_version = FW_LARGER_BUFFER_VERSION;
    size_t i;
    int status = 0;

    if (num_transfers > num_buffers) {
        log_error("num_transfers must be <= num_buffers\n");
        return BLADERF_ERR_INVAL;
    }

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

    buffer_size_bytes = samples_to_bytes(format, samples_per_buffer);
    if (buffer_size_bytes < gpif_buffer_size || buffer_size_bytes % gpif_buffer_size != 0) {
        log_error("Samples_per_buffer must be multiples of %u\n",
                  bytes_to_samples(format, gpif_buffer_size));
        return BLADERF_ERR_INVAL;
    }

    if (format == BLADERF_FORMAT_PACKET_META) {
        if (!have_cap_dev(dev, BLADERF_CAP_FW_SHORT_PACKET)) {
            log_error("Firmware does not support short packets. "
                    "Upgrade to at least firmware version 2.4.0.");
            return BLADERF_ERR_UNSUPPORTED;
        }

        if (!have_cap_dev(dev, BLADERF_CAP_FPGA_PACKET_META)) {
            log_error("FPGA does not support packet meta format. "
                    "Upgrade to at least FPGA version 0.12.0 .");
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

    /* Create a stream and populate it with the appropriate information */
    lstream = malloc(sizeof(struct bladerf_stream));

    if (!lstream) {
        return BLADERF_ERR_MEM;
    }

    MUTEX_INIT(&lstream->lock);

    if (COND_INIT(&lstream->can_submit_buffer) != THREAD_SUCCESS) {
        MUTEX_DESTROY(&lstream->lock);
        free(lstream);
        return BLADERF_ERR_UNEXPECTED;
    }

    if (COND_INIT(&lstream->stream_started) != THREAD_SUCCESS) {
        COND_DESTROY(&lstream->can_submit_buffer);
        MUTEX_DESTROY(&lstream->lock);
        free(lstream);
        return BLADERF_ERR_UNEXPECTED;
    }

    lstream->dev = dev;
    lstream->tx_count_from_callback = false;
    lstream->tx_completion = NULL;
    lstream->error_code = 0;
    lstream->stop_count = 0;
    lstream->drain_on_shutdown = false;
    lstream->retiring = false;
    lstream->backend_start_pending = false;
    lstream->state = STREAM_IDLE;
    lstream->samples_per_buffer = samples_per_buffer;
    lstream->num_buffers = num_buffers;
    lstream->format = format;
    lstream->transfer_timeout = BULK_TIMEOUT_MS;
    lstream->cb = callback;
    lstream->user_data = user_data;
    lstream->buffers = NULL;
    lstream->backend_data = NULL;

    if (!status) {
        lstream->buffers = calloc(num_buffers, sizeof(lstream->buffers[0]));
        if (lstream->buffers) {
            for (i = 0; i < num_buffers && !status; i++) {
                lstream->buffers[i] = calloc(1, buffer_size_bytes);
                if (!lstream->buffers[i]) {
                    status = BLADERF_ERR_MEM;
                }
            }
        } else {
            status = BLADERF_ERR_MEM;
        }
    }

    /* Clean up everything we've allocated if we hit any errors */
    if (status) {

        if (lstream->buffers) {
            for (i = 0; i < num_buffers; i++) {
                free(lstream->buffers[i]);
            }

            free(lstream->buffers);
        }

        COND_DESTROY(&lstream->stream_started);
        COND_DESTROY(&lstream->can_submit_buffer);
        MUTEX_DESTROY(&lstream->lock);
        free(lstream);
    } else {
        /* Perform any backend-specific stream initialization */
        status = dev->backend->init_stream(lstream, num_transfers);

        if (status < 0) {
            async_deinit_stream(lstream);
            *stream = NULL;
        } else {
            /* Update the caller's pointers */
            *stream = lstream;

            if (buffers) {
                *buffers = lstream->buffers;
            }
        }
    }

    return status;
}

int async_set_transfer_timeout(struct bladerf_stream *stream,
                               unsigned int transfer_timeout_ms)
{
    MUTEX_LOCK(&stream->lock);
    stream->transfer_timeout = transfer_timeout_ms;
    MUTEX_UNLOCK(&stream->lock);

    return 0;
}

int async_get_transfer_timeout(struct bladerf_stream *stream,
                               unsigned int *transfer_timeout_ms)
{
    MUTEX_LOCK(&stream->lock);
    *transfer_timeout_ms = stream->transfer_timeout;
    MUTEX_UNLOCK(&stream->lock);

    return 0;
}

int async_run_stream(struct bladerf_stream *stream, bladerf_channel_layout layout)
{
    int status;
    struct bladerf *dev = stream->dev;

    MUTEX_LOCK(&stream->lock);
    if (stream->retiring) {
        MUTEX_UNLOCK(&stream->lock);
        return 0;
    }
    stream->layout = layout;
    stream->error_code = 0;
    stream->state = STREAM_RUNNING;
    COND_BROADCAST(&stream->stream_started);
    MUTEX_UNLOCK(&stream->lock);

    status = dev->backend->stream(stream, layout);

    /* Backend return value takes precedence over stream error status */
    MUTEX_LOCK(&stream->lock);
    if (status == 0) {
        status = stream->error_code;
    }
    ++stream->stop_count;
    COND_BROADCAST(&stream->stream_started);
    COND_BROADCAST(&stream->can_submit_buffer);
    MUTEX_UNLOCK(&stream->lock);
    return status;
}

int async_submit_stream_buffer(struct bladerf_stream *stream,
                               void *buffer, size_t *length,
                               unsigned int timeout_ms,
                               bool nonblock, bool wait_for_start)
{
    int status = 0;
    unsigned int remaining_ms = timeout_ms;
    struct timespec deadline;

    MUTEX_LOCK(&stream->lock);

    if (buffer != BLADERF_STREAM_SHUTDOWN) {
        const uint64_t stop_count = stream->stop_count;
        if (timeout_ms != 0) {
            status = populate_abs_timeout(&deadline, timeout_ms);
        }
        while (status == 0) {
            if (stream->retiring) {
                status = BLADERF_ERR_INVAL;
                goto error;
            }
            if (stream->error_code != 0) {
                status = stream->error_code;
                goto error;
            }
            if (!wait_for_start && (stream->stop_count != stop_count ||
                                    stream->state == STREAM_SHUTTING_DOWN)) {
                status = BLADERF_ERR_UNEXPECTED;
                goto error;
            }
            if (stream->state == STREAM_RUNNING &&
                !(wait_for_start && stream->backend_start_pending)) {
                break;
            }
            if (nonblock && !wait_for_start) {
                status = BLADERF_ERR_WOULD_BLOCK;
                goto error;
            }
            log_debug("Buffer submitted while stream's not running. "
                    "Waiting for stream to start.\n");

            if (timeout_ms == 0) {
                status = COND_WAIT(&stream->stream_started,
                                           &stream->lock);
            } else {
                status = remaining_timeout_ms(&deadline, &remaining_ms);
                if (status == 0) {
                    status = COND_TIMED_WAIT(&stream->stream_started,
                            &stream->lock, remaining_ms);
                }
            }

            if (status == THREAD_TIMEOUT || status == BLADERF_ERR_TIMEOUT) {
                status = BLADERF_ERR_TIMEOUT;
                log_debug("%s: %u ms timeout expired",
                          __FUNCTION__, timeout_ms);
                goto error;
            } else if (status != 0) {
                status = BLADERF_ERR_UNEXPECTED;
                goto error;
            }
        }
        if (status == 0 && timeout_ms != 0) {
            status = remaining_timeout_ms(&deadline, &remaining_ms);
        }
    }

    if (status == 0) {
        status = stream->dev->backend->submit_stream_buffer(stream, buffer,
                                               length, remaining_ms, nonblock);
    }

    if (buffer == BLADERF_STREAM_SHUTDOWN) {
        if (status == 0) {
            ++stream->stop_count;
        }
        COND_BROADCAST(&stream->stream_started);
        COND_BROADCAST(&stream->can_submit_buffer);
    }

error:
    MUTEX_UNLOCK(&stream->lock);
    return status;
}

void async_deinit_stream(struct bladerf_stream *stream)
{
    size_t i;

    if (!stream) {
        log_debug("%s called with NULL stream\n", __FUNCTION__);
        return;
    }

    while(stream->state != STREAM_DONE && stream->state != STREAM_IDLE) {
        log_verbose( "Stream not done...\n" );
        usleep(1000000);
    }

    /* Free up the backend data */
    stream->dev->backend->deinit_stream(stream);

    /* Free up the buffers */
    for (i = 0; i < stream->num_buffers; i++) {
        free(stream->buffers[i]);
    }

    /* Free up the pointer to the buffers */
    free(stream->buffers);

    /* Free up the stream itself */
    COND_DESTROY(&stream->stream_started);
    COND_DESTROY(&stream->can_submit_buffer);
    MUTEX_DESTROY(&stream->lock);
    free(stream);
}

