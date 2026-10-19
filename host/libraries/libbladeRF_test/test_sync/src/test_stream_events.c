/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2026 Nuand LLC
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#include <libusb.h>

static int LIBUSB_CALL submit_transfer_mock(struct libusb_transfer *transfer);
static void *finish_stream(void *unused);
static int LIBUSB_CALL cancel_transfer_mock(struct libusb_transfer *transfer);
int handle_events_mock(libusb_context *context, struct timeval *timeout);
void lock_events_mock(libusb_context *context);
void unlock_events_mock(libusb_context *context);
static int handle_completed_mock(libusb_context *context, struct timeval *timeout,
                                  int *completed);
#define libusb_lock_events lock_events_mock
#define libusb_unlock_events unlock_events_mock
#define libusb_submit_transfer submit_transfer_mock
#define libusb_cancel_transfer cancel_transfer_mock
#define libusb_handle_events_timeout handle_events_mock
#define libusb_handle_events_timeout_completed handle_completed_mock
#include "backend/usb/libusb.c"

static pthread_mutex_t event_lock = PTHREAD_MUTEX_INITIALIZER;
static struct libusb_transfer *pending;
static struct bladerf_stream *active_stream;
static int16_t samples[2048];
static unsigned int submissions, waits, unnecessary_waits, stale_flags;
static bool stop_on_start, stop_without_callback;
static bool startup_completion, fail_first_submission;
static unsigned int disconnect_stage;
static int16_t startup_samples[3][2048];
static void *startup_buffers[] = {
    startup_samples[0], startup_samples[1], startup_samples[2],
};
static unsigned int startup_order[3], startup_callbacks;

void lock_events_mock(libusb_context *context)
{
    (void)context;
    pthread_mutex_lock(&event_lock);
}

void unlock_events_mock(libusb_context *context)
{
    (void)context;
    pthread_mutex_unlock(&event_lock);
}
static unsigned int cancellations;

static int LIBUSB_CALL cancel_transfer_mock(struct libusb_transfer *transfer)
{
    (void)transfer;
    ++cancellations;
    return 0;
}

static int LIBUSB_CALL submit_transfer_mock(struct libusb_transfer *transfer)
{
    pending = transfer;
    ++submissions;
    if ((disconnect_stage == 1 && submissions == 1) ||
        (disconnect_stage == 2 && submissions == 2) ||
        (disconnect_stage == 3 && submissions == 3)) {
        return LIBUSB_ERROR_NO_DEVICE;
    }
    if (fail_first_submission && submissions == 1) {
        return LIBUSB_ERROR_IO;
    }
    if (startup_completion) {
        if (submissions <= ARRAY_SIZE(startup_order)) {
            startup_order[submissions - 1] =
                (transfer->buffer - (unsigned char *)startup_samples) /
                sizeof(startup_samples[0]);
        }
        if (submissions == 1) {
            pthread_t thread;
            if (pthread_create(&thread, NULL, finish_stream, NULL) != 0 ||
                pthread_join(thread, NULL) != 0) {
                return LIBUSB_ERROR_OTHER;
            }
        }
    }
    return 0;
}

static void *finish_stream(void *unused)
{
    (void)unused;
    if (startup_completion || disconnect_stage != 0) {
        struct lusb_stream_data *data = active_stream->backend_data;
        pthread_mutex_lock(&event_lock);
        for (size_t i = 0; i < data->num_transfers; ++i) {
            struct libusb_transfer *transfer = data->transfers[i];
            if (data->transfer_status[i] != TRANSFER_IN_FLIGHT &&
                data->transfer_status[i] != TRANSFER_CANCEL_PENDING) {
                continue;
            }
            if (data->transfer_status[i] == TRANSFER_CANCEL_PENDING) {
                transfer->status = LIBUSB_TRANSFER_CANCELLED;
            } else if (disconnect_stage == 4) {
                transfer->status = LIBUSB_TRANSFER_NO_DEVICE;
            } else {
                transfer->status = LIBUSB_TRANSFER_COMPLETED;
            }
            transfer->actual_length = transfer->length;
            transfer->callback(transfer);
        }
        pthread_mutex_unlock(&event_lock);
    } else if (stop_without_callback) {
        MUTEX_LOCK(&active_stream->lock);
        lusb_submit_stream_buffer(NULL, active_stream, BLADERF_STREAM_SHUTDOWN,
                                  NULL, 0, false);
        MUTEX_UNLOCK(&active_stream->lock);
    } else {
        pthread_mutex_lock(&event_lock);
        pending->status = LIBUSB_TRANSFER_COMPLETED;
        pending->actual_length = pending->length;
        pending->callback(pending);
        pthread_mutex_unlock(&event_lock);
    }
    return NULL;
}

static int handle_completed_mock(libusb_context *context, struct timeval *timeout,
                                  int *completed)
{
    (void)context;
    (void)timeout;
    ++waits;
    if (completed != NULL && *completed != 0) {
        ++stale_flags;
    }
    pthread_t thread;
    if (pthread_create(&thread, NULL, finish_stream, NULL) != 0 ||
        pthread_join(thread, NULL) != 0) {
        return LIBUSB_ERROR_OTHER;
    }
    pthread_mutex_lock(&event_lock);
    if (!stop_without_callback && (completed == NULL || *completed == 0)) {
        ++unnecessary_waits;
    }
    pthread_mutex_unlock(&event_lock);
    return 0;
}

int handle_events_mock(libusb_context *context, struct timeval *timeout)
{
    return handle_completed_mock(context, timeout, NULL);
}

static void *callback(struct bladerf *dev, struct bladerf_stream *stream,
                       struct bladerf_metadata *meta, void *buffer,
                       size_t num_samples, void *user_data)
{
    (void)dev;
    (void)stream;
    (void)meta;
    (void)num_samples;
    (void)user_data;
    if (disconnect_stage != 0) {
        return samples;
    }
    if (startup_completion) {
        if (++startup_callbacks == 1) {
            return startup_buffers[2];
        }
        return BLADERF_STREAM_SHUTDOWN;
    }
    if (buffer != NULL || stop_on_start) {
        return BLADERF_STREAM_SHUTDOWN;
    }
    if (stop_without_callback) {
        return BLADERF_STREAM_NO_DATA;
    }
    return samples;
}

int main(int argc, char **argv)
{
    struct libusb_transfer transfer = { .dev_handle = NULL };
    struct libusb_transfer second = { .dev_handle = NULL };
    struct libusb_transfer *transfers[] = { &transfer, &second };
    transfer_status status[] = { TRANSFER_AVAIL, TRANSFER_AVAIL };
    struct lusb_stream_data data = {
        .num_transfers = 1, .num_avail = 1,
        .transfers = transfers, .transfer_status = status,
    };
    struct bladerf_lusb backend = { .dev = NULL };
    struct bladerf_usb usb = { .driver = &backend };
    struct bladerf dev = { .backend_data = &usb };
    struct bladerf_stream stream = {
        .dev = &dev, .backend_data = &data, .cb = callback,
        .layout = BLADERF_TX_X1, .format = BLADERF_FORMAT_SC16_Q11,
        .samples_per_buffer = 1024, .transfer_timeout = 1000,
    };
    active_stream = &stream;
    MUTEX_INIT(&stream.lock);
    COND_INIT(&stream.can_submit_buffer);
    unsigned int failures = 0;
    if (argc == 2 && strcmp(argv[1], "--disconnect") == 0) {
        for (unsigned int direction = 0; direction < 2; ++direction) {
            for (disconnect_stage = 1; disconnect_stage <= 4;
                 ++disconnect_stage) {
                stream.layout = BLADERF_RX_X1;
                if (direction == 1) stream.layout = BLADERF_TX_X1;
                stream.state = STREAM_RUNNING;
                stream.error_code = 0;
                stream.buffers = startup_buffers;
                data.num_transfers = data.num_avail = 2;
                data.i = 0;
                status[0] = status[1] = TRANSFER_AVAIL;
                submissions = waits = cancellations = 0;
                const int result = lusb_stream(&backend, &stream, stream.layout);
                const unsigned int expected_submissions[] = { 0, 1, 2, 3, 2 };
                const unsigned int expected_cancellations[] = { 0, 0, 1, 1, 1 };
                bool passed = stream.error_code == BLADERF_ERR_NODEV &&
                    stream.state == STREAM_DONE && data.num_avail == 2 &&
                    data.completed == 1 &&
                    submissions == expected_submissions[disconnect_stage] &&
                    cancellations == expected_cancellations[disconnect_stage];
                printf("direction=%u stage=%u status=%d error=%d "
                       "state=%d available=%zu submissions=%u cancels=%u\n",
                       direction, disconnect_stage, result, stream.error_code,
                       stream.state, data.num_avail, submissions, cancellations);
                if (!passed) ++failures;
            }
        }
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--rx-startup") == 0 ||
                      strcmp(argv[1], "--rx-startup-error") == 0)) {
        startup_completion = true;
        fail_first_submission = strcmp(argv[1], "--rx-startup-error") == 0;
        stream.layout = BLADERF_RX_X1;
        stream.state = STREAM_RUNNING;
        stream.buffers = startup_buffers;
        data.num_transfers = data.num_avail = 2;
        const int result = lusb_stream(&backend, &stream, BLADERF_RX_X1);
        bool passed = result == 0 && stream.state == STREAM_DONE &&
            data.num_avail == 2 && submissions == 3 &&
            startup_order[0] == 0 && startup_order[1] == 1 &&
            startup_order[2] == 2;
        if (fail_first_submission) {
            passed = result == BLADERF_ERR_IO &&
                     stream.error_code == BLADERF_ERR_IO &&
                     stream.state == STREAM_DONE && data.num_avail == 2 &&
                     submissions == 1 && waits == 0;
        }
        printf("status=%d submissions=%u order=%u,%u,%u\n", result,
               submissions, startup_order[0], startup_order[1], startup_order[2]);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return !passed;
    }
    if (argc == 2 && strcmp(argv[1], "--tx-reconfigure") == 0) {
        for (unsigned int run = 0; run < 6; ++run) {
            stream.state = STREAM_RUNNING;
            stream.layout = BLADERF_TX_X1;
            stream.transfer_timeout = 1000;
            stream.error_code = 0;
            stream.drain_on_shutdown = run == 1 || run == 2 || run == 3 || run == 5;
            if (run == 2) stream.error_code = BLADERF_ERR_IO;
            if (run == 3) stream.transfer_timeout = 0;
            if (run == 4) stream.layout = BLADERF_RX_X1;
            data.num_avail = 0;
            status[0] = TRANSFER_IN_FLIGHT;
            cancellations = 0;
            MUTEX_LOCK(&stream.lock);
            lusb_submit_stream_buffer(NULL, &stream, BLADERF_STREAM_SHUTDOWN,
                                      NULL, 0, false);
            MUTEX_UNLOCK(&stream.lock);
            const unsigned int expected = run != 1 && run != 5;
            if (cancellations != expected) {
                fprintf(stderr, "run=%u cancellations=%u expected=%u\n",
                        run, cancellations, expected);
                ++failures;
            }
            transfer.user_data = &stream;
            transfer.status = LIBUSB_TRANSFER_COMPLETED;
            if (run == 5) transfer.status = LIBUSB_TRANSFER_TIMED_OUT;
            transfer.actual_length = transfer.length;
            lusb_stream_cb(&transfer);
            if (run == 5 && stream.error_code != BLADERF_ERR_TIMEOUT) {
                ++failures;
            }
            if (stream.state != STREAM_DONE || data.num_avail != 1) {
                ++failures;
            }
        }
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    for (unsigned int run = 0; run < 4; ++run) {
        stream.state = STREAM_RUNNING;
        stop_on_start = run == 2;
        stop_without_callback = run == 3;
        const int result = lusb_stream(&backend, &stream, BLADERF_TX_X1);
        if (result != 0 || stream.state != STREAM_DONE || data.num_avail != 1) {
            fprintf(stderr, "run=%u: status=%d state=%d available=%zu\n",
                    run, result, stream.state, data.num_avail);
            ++failures;
        }
    }
    pthread_cond_destroy(&stream.can_submit_buffer);
    MUTEX_DESTROY(&stream.lock);
    if (submissions != 2 || waits != 3 || unnecessary_waits != 0 ||
        stale_flags != 0) {
        fprintf(stderr, "submissions=%u waits=%u unnecessary=%u stale=%u\n",
                submissions, waits, unnecessary_waits, stale_flags);
        ++failures;
    }
    return failures != 0;
}
