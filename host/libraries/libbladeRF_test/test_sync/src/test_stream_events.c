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
#include <stdbool.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include "thread.h"
static int submit_wait(pthread_cond_t *condition, pthread_mutex_t *mutex);
static int submit_timed_wait(pthread_cond_t *condition, pthread_mutex_t *mutex,
                             unsigned int timeout);
#undef COND_WAIT
#define COND_WAIT(c, m) submit_wait(c, m)
#undef COND_TIMED_WAIT
#define COND_TIMED_WAIT(c, m, t) submit_timed_wait(c, m, t)

static int LIBUSB_CALL submit_transfer_mock(struct libusb_transfer *transfer);
static void *finish_stream(void *unused);
static int LIBUSB_CALL cancel_transfer_mock(struct libusb_transfer *transfer);
int handle_events_mock(libusb_context *context, struct timeval *timeout);
static int lock_events_mock(libusb_context *context, bool wait);
void unlock_events_mock(libusb_context *context);
static int handle_completed_mock(libusb_context *context, struct timeval *timeout,
                                  int *completed);
static struct libusb_transfer *LIBUSB_CALL allocate_transfer_mock(int packets);
static void LIBUSB_CALL free_transfer_mock(struct libusb_transfer *transfer);
static void *stream_malloc(size_t bytes);
static void *stream_calloc(size_t count, size_t bytes);
static void stream_free(void *allocation);
static int stream_mutex_init(pthread_mutex_t *mutex,
                             const pthread_mutexattr_t *attributes);
int stream_mutex_destroy(pthread_mutex_t *mutex);
static int stream_condition_init(pthread_cond_t *condition,
                                 const pthread_condattr_t *attributes);
int stream_condition_destroy(pthread_cond_t *condition);
#define libusb_alloc_transfer allocate_transfer_mock
#define libusb_free_transfer free_transfer_mock
#define libusb_lock_events(ctx) (void)lock_events_mock(ctx, true)
#define libusb_try_lock_events(ctx) lock_events_mock(ctx, false)
#define libusb_unlock_events unlock_events_mock
#define libusb_submit_transfer submit_transfer_mock
#define libusb_cancel_transfer cancel_transfer_mock
#define libusb_handle_events_timeout handle_events_mock
#define libusb_handle_events_timeout_completed handle_completed_mock
#define malloc stream_malloc
#define calloc stream_calloc
#define free stream_free
#include "backend/usb/libusb.c"
#define pthread_mutex_init stream_mutex_init
#define pthread_mutex_destroy stream_mutex_destroy
#define pthread_cond_init stream_condition_init
#define pthread_cond_destroy stream_condition_destroy
#include "streaming/async.c"
#undef pthread_mutex_init
#undef pthread_mutex_destroy
#undef pthread_cond_init
#undef pthread_cond_destroy
#undef malloc
#undef calloc
#undef free
#include "bladerf.c"

static unsigned int complete_during_handoff;

static void *finish_tx_queue(void *arg)
{
    struct lusb_stream_data *data = arg;
    for (unsigned int i = 0; i < complete_during_handoff; ++i) {
        struct libusb_transfer *transfer = data->transfers[i];
        assert(data->transfer_status[i] == TRANSFER_IN_FLIGHT);
        transfer->status = LIBUSB_TRANSFER_COMPLETED;
        transfer->actual_length = transfer->length;
        transfer->callback(transfer);
    }
    return NULL;
}

static int submit_during_handoff(struct bladerf_stream *stream, void *buffer,
                                 size_t *length, unsigned int timeout,
                                 bool nonblock, bool wait_for_start)
{
    int status = async_submit_stream_buffer(stream, buffer, length, timeout,
                                            nonblock, wait_for_start);

    if (complete_during_handoff && status == BLADERF_ERR_WOULD_BLOCK) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, finish_tx_queue,
                           stream->backend_data) != 0 ||
            pthread_join(thread, NULL) != 0) {
            return BLADERF_ERR_UNEXPECTED;
        }
        complete_during_handoff = 0;
    }
    return status;
}

#define async_submit_stream_buffer submit_during_handoff
#include "streaming/sync.c"
#undef async_submit_stream_buffer
static int scheduled_run(struct bladerf_stream *stream,
                         bladerf_channel_layout layout);
#define async_run_stream scheduled_run
#include "streaming/sync_worker.c"
#undef async_run_stream
#undef libusb_alloc_transfer
#undef libusb_free_transfer

static unsigned int transfer_allocations, fail_transfer, live_transfers;
static unsigned int stream_allocations;
static unsigned int host_allocations, fail_host_allocation;
static unsigned int condition_initializations, fail_condition_init;
static unsigned int stream_mutexes, stream_conditions;
static uint64_t stream_capabilities;

static void *stream_malloc(size_t bytes)
{
    if (++host_allocations == fail_host_allocation) {
        return NULL;
    }
    void *allocation = malloc(bytes);
    stream_allocations += allocation != NULL;
    return allocation;
}

static void *stream_calloc(size_t count, size_t bytes)
{
    if (++host_allocations == fail_host_allocation) {
        return NULL;
    }
    void *allocation = calloc(count, bytes);
    stream_allocations += allocation != NULL;
    return allocation;
}

static void stream_free(void *allocation)
{
    stream_allocations -= allocation != NULL;
    free(allocation);
}

static int stream_mutex_init(pthread_mutex_t *mutex,
                             const pthread_mutexattr_t *attributes)
{
    const int result = pthread_mutex_init(mutex, attributes);
    stream_mutexes += result == 0;
    return result;
}

int stream_mutex_destroy(pthread_mutex_t *mutex)
{
    const int result = pthread_mutex_destroy(mutex);
    stream_mutexes -= result == 0;
    return result;
}

static int stream_condition_init(pthread_cond_t *condition,
                                 const pthread_condattr_t *attributes)
{
    if (++condition_initializations == fail_condition_init) {
        return EAGAIN;
    }
    const int result = pthread_cond_init(condition, attributes);
    stream_conditions += result == 0;
    return result;
}

int stream_condition_destroy(pthread_cond_t *condition)
{
    const int result = pthread_cond_destroy(condition);
    stream_conditions -= result == 0;
    return result;
}

static uint64_t capabilities(struct bladerf *dev)
{
    (void)dev;
    return stream_capabilities;
}

static struct libusb_transfer *LIBUSB_CALL allocate_transfer_mock(int packets)
{
    if (++transfer_allocations == fail_transfer) {
        return NULL;
    }
    struct libusb_transfer *transfer = libusb_alloc_transfer(packets);
    if (transfer != NULL) {
        ++live_transfers;
    }
    return transfer;
}

static void LIBUSB_CALL free_transfer_mock(struct libusb_transfer *transfer)
{
    if (transfer != NULL) {
        --live_transfers;
    }
    libusb_free_transfer(transfer);
}

static int init_backend(struct bladerf_stream *stream, size_t transfers)
{
    return lusb_init_stream(NULL, stream, transfers);
}

static void deinit_backend(struct bladerf_stream *stream)
{
    lusb_deinit_stream(NULL, stream);
}

static int firmware_version(struct bladerf *dev, struct bladerf_version *version)
{
    (void)dev;
    version->major = 2;
    version->minor = 6;
    version->patch = 0;
    return 0;
}

static pthread_mutex_t event_lock = PTHREAD_MUTEX_INITIALIZER;
static struct libusb_transfer *pending;
static struct bladerf_stream *active_stream;
static int16_t samples[2048];
static unsigned int submissions, waits, unnecessary_waits, stale_flags;
static bool stop_on_start, stop_without_callback;
static bool startup_completion, fail_first_submission;
static bool startup_event_completion;
static bool startup_sync;
static bool startup_terminal, startup_terminal_ready;
static enum libusb_transfer_status startup_terminal_status;
static bool startup_progress, startup_owner_hold;
static bool startup_owner_ready, startup_lock_waiting;
static bool startup_completion_ready, startup_consumer_done;
static bool cancel_timeout, duplex_stop, transfers_retired, receiver_done,
    stopped_while_held;
static bool retry_pending_rx;
static pthread_mutex_t startup_gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t startup_changed = PTHREAD_COND_INITIALIZER;
static bool event_failures;
static uint8_t (*deferred_tx)[USB_MSG_SIZE_SS];
static bool prefill_tx;
static unsigned int extra_starts;
static int event_error;
static unsigned int disconnect_stage;
static int16_t startup_samples[4][2048];
static void *startup_buffers[] = {
    startup_samples[0], startup_samples[1], startup_samples[2], startup_samples[3],
};
static unsigned int startup_order[3], startup_callbacks;
static unsigned int startup_callback_order[3];
static unsigned int restart_inline, restart_callbacks;
static bool restart_ordered;

static int lock_events_mock(libusb_context *context, bool wait)
{
    (void)context;
    if (!wait && restart_inline == 3 && restart_callbacks == 0) {
        pending->status = LIBUSB_TRANSFER_COMPLETED;
        pending->actual_length = pending->length;
        pending->callback(pending);
    }
    if (wait && startup_progress) {
        pthread_mutex_lock(&startup_gate);
        startup_lock_waiting = true;
        pthread_cond_broadcast(&startup_changed);
        pthread_mutex_unlock(&startup_gate);
    }
    if (!wait && retry_pending_rx && waits == 0) {
        return 1;
    }
    if (startup_event_completion) {
        startup_event_completion = false;
        startup_terminal_ready = startup_terminal;
        if (startup_terminal &&
            startup_terminal_status == LIBUSB_TRANSFER_CANCELLED) {
            MUTEX_LOCK(&active_stream->lock);
            lusb_submit_stream_buffer(NULL, active_stream,
                                      BLADERF_STREAM_SHUTDOWN, NULL, 0, false);
            MUTEX_UNLOCK(&active_stream->lock);
        }
        finish_stream(NULL);
        if (startup_sync) {
            struct bladerf_sync *sync = active_stream->user_data;
            for (unsigned int round = 0; round < 2; ++round) {
                MUTEX_LOCK(&sync->buf_mgmt.lock);
                const bool ready = sync->buf_mgmt.status[0] == SYNC_BUFFER_FULL;
                MUTEX_UNLOCK(&sync->buf_mgmt.lock);
                if (ready) break;
                finish_stream(NULL);
            }
        }
    }
    if (wait) {
        return pthread_mutex_lock(&event_lock);
    }
    return pthread_mutex_trylock(&event_lock);
}

void unlock_events_mock(libusb_context *context)
{
    (void)context;
    if (startup_sync) {
        struct bladerf_sync *sync = active_stream->user_data;
        MUTEX_LOCK(&sync->worker->request_lock);
        sync->worker->requests = SYNC_WORKER_STOP;
        MUTEX_UNLOCK(&sync->worker->request_lock);
    }
    pthread_mutex_unlock(&event_lock);
}
static unsigned int cancellations;
static bool submit_stop;
static bool submit_retry;
static bool submit_restart, hold_restart_wakeup;
static unsigned int restart_starts;
static bool submit_deadline;
static bool submit_cancel_race;
static bool sync_submit_deadline;
static bool sync_terminal_error, terminal_finish;
static bool slow_reap, terminal_ready;
static unsigned int reaped;
static int terminal_error;
static unsigned int submit_timeout = 1000;
static int submit_error;
static enum libusb_transfer_status retirement = LIBUSB_TRANSFER_CANCELLED;
static pthread_mutex_t submit_gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t submit_changed = PTHREAD_COND_INITIALIZER;
static unsigned int producer_ready, producer_done, startup_waiters;
static unsigned int producer_count = 1;
struct submit_producer {
    struct bladerf_stream *stream;
    struct bladerf_sync *sync;
    void *buffer;
    int status;
    bool waiting_for_start, waiting_for_buffer;
};
static __thread struct submit_producer *submit_producer;
static size_t submit_length = sizeof(samples);

static int submit_wait(pthread_cond_t *condition, pthread_mutex_t *mutex)
{
    if (submit_stop && condition == &active_stream->stream_started &&
        !submit_producer->waiting_for_start) {
        submit_producer->waiting_for_start = true;
        pthread_mutex_lock(&submit_gate);
        ++startup_waiters;
        pthread_cond_broadcast(&submit_changed);
        pthread_mutex_unlock(&submit_gate);
    }
    if (submit_stop && condition == &active_stream->can_submit_buffer &&
        !submit_producer->waiting_for_buffer) {
        submit_producer->waiting_for_buffer = true;
        pthread_mutex_lock(&submit_gate);
        ++producer_ready;
        pthread_cond_broadcast(&submit_changed);
        pthread_mutex_unlock(&submit_gate);
    }
    return pthread_cond_wait(condition, mutex);
}

static int submit_timed_wait(pthread_cond_t *condition, pthread_mutex_t *mutex,
                             unsigned int timeout)
{
    if (submit_stop && condition == &active_stream->stream_started &&
        !submit_producer->waiting_for_start) {
        submit_producer->waiting_for_start = true;
        pthread_mutex_lock(&submit_gate);
        ++startup_waiters;
        pthread_cond_broadcast(&submit_changed);
        pthread_mutex_unlock(&submit_gate);
    }
    if (submit_stop && condition == &active_stream->can_submit_buffer &&
        !submit_producer->waiting_for_buffer) {
        submit_producer->waiting_for_buffer = true;
        pthread_mutex_lock(&submit_gate);
        ++producer_ready;
        pthread_cond_broadcast(&submit_changed);
        pthread_mutex_unlock(&submit_gate);
    }
    int status = posix_cond_timedwait(condition, mutex, timeout);
    if (submit_restart && status == 0) {
        /* Schedule the woken producer after the owner has restarted. */
        pthread_mutex_unlock(mutex);
        pthread_mutex_lock(&submit_gate);
        while (hold_restart_wakeup) {
            pthread_cond_wait(&submit_changed, &submit_gate);
        }
        pthread_mutex_unlock(&submit_gate);
        pthread_mutex_lock(mutex);
    }
    return status;
}

static bool hold_primed_worker, primed_stop;
static unsigned int primed_starts;

static int scheduled_run(struct bladerf_stream *stream,
                         bladerf_channel_layout layout)
{
    if (hold_primed_worker) {
        pthread_mutex_lock(&submit_gate);
        while (!primed_stop) {
            if (posix_cond_timedwait(&submit_changed, &submit_gate, 1000)) {
                pthread_mutex_unlock(&submit_gate);
                return BLADERF_ERR_TIMEOUT;
            }
        }
        pthread_mutex_unlock(&submit_gate);
    }
    return async_run_stream(stream, layout);
}

static int primed_backend(struct bladerf_stream *stream,
                          bladerf_channel_layout layout)
{
    ++primed_starts;
    MUTEX_LOCK(&stream->lock);
    stream->state = STREAM_DONE;
    MUTEX_UNLOCK(&stream->lock);
    return 0;
}

static int stream_backend(struct bladerf_stream *stream,
                          bladerf_channel_layout layout)
{
    struct bladerf_usb *usb = stream->dev->backend_data;
    if (prefill_tx) {
        assert(stream->state == STREAM_RUNNING);
        assert(sync_tx(stream->user_data, deferred_tx + 1,
                       2 * stream->samples_per_buffer, NULL, 100) == 0);
    }
    return lusb_stream(usb->driver, stream, layout);
}

static int submit_backend(struct bladerf_stream *stream, void *buffer,
                          size_t *length, unsigned int timeout, bool nonblock)
{
    int status = lusb_submit_stream_buffer(NULL, stream, buffer, length,
                                           timeout, nonblock);
    if (hold_primed_worker && buffer == BLADERF_STREAM_SHUTDOWN) {
        pthread_mutex_lock(&submit_gate);
        primed_stop = true;
        pthread_cond_signal(&submit_changed);
        pthread_mutex_unlock(&submit_gate);
    }
    return status;
}

static int submit_board(struct bladerf_stream *stream, void *buffer,
                        unsigned int timeout, bool nonblock)
{
    return async_submit_stream_buffer(stream, buffer, &submit_length, timeout,
                                      nonblock, false);
}

static void *submit_buffers(void *opaque)
{
    submit_producer = opaque;
    struct bladerf_stream *stream = submit_producer->stream;
    if (startup_progress) {
        submit_producer->status = stream_backend(stream, BLADERF_RX_X1);
        if (duplex_stop) {
            pthread_mutex_lock(&startup_gate);
            receiver_done = true;
            pthread_cond_broadcast(&startup_changed);
            pthread_mutex_unlock(&startup_gate);
        }
        return NULL;
    }
    if (submit_producer->buffer != NULL) {
        submit_producer->status = bladerf_submit_stream_buffer(
            stream, submit_producer->buffer, submit_timeout);
    } else if (submit_producer->sync != NULL) {
        struct bladerf_sync *sync = submit_producer->sync;
        if (sync_submit_deadline) {
            struct bladerf_metadata meta = { .timestamp = 0 };
            submit_producer->status = sync_tx(sync, samples, 1, &meta, 30);
        } else {
            MUTEX_LOCK(&sync->lock);
            MUTEX_LOCK(&sync->buf_mgmt.lock);
            submit_producer->status = advance_tx_buffer(sync, &sync->buf_mgmt,
                                                        NULL);
            MUTEX_UNLOCK(&sync->buf_mgmt.lock);
            MUTEX_UNLOCK(&sync->lock);
        }
    } else {
        submit_producer->status = bladerf_submit_stream_buffer(stream, samples,
                                                               submit_timeout);
        if (submit_producer->status == 0 && !submit_retry && !submit_cancel_race) {
            unsigned int timeout = 0;
            if (submit_deadline) {
                timeout = submit_timeout;
            }
            submit_producer->status = bladerf_submit_stream_buffer(
                stream, startup_samples[1], timeout);
        }
    }
    pthread_mutex_lock(&submit_gate);
    ++producer_done;
    pthread_cond_broadcast(&submit_changed);
    pthread_mutex_unlock(&submit_gate);
    return NULL;
}

static int LIBUSB_CALL cancel_transfer_mock(struct libusb_transfer *transfer)
{
    (void)transfer;
    ++cancellations;
    if (slow_reap && cancellations == 1) {
        pthread_mutex_lock(&submit_gate);
        terminal_finish = true;
        pthread_cond_signal(&submit_changed);
        pthread_mutex_unlock(&submit_gate);
    }
    if (submit_cancel_race && cancellations == 1) {
        return LIBUSB_ERROR_NOT_FOUND;
    }
    return 0;
}

static int LIBUSB_CALL submit_transfer_mock(struct libusb_transfer *transfer)
{
    pending = transfer;
    ++submissions;
    if (restart_inline && submissions <= restart_inline) {
        transfer->status = LIBUSB_TRANSFER_COMPLETED;
        transfer->actual_length = transfer->length;
        transfer->callback(transfer);
    }
    if (submit_cancel_race) {
        bladerf_submit_stream_buffer(active_stream, BLADERF_STREAM_SHUTDOWN, 0);
        return submit_error;
    }
    if (submit_retry) {
        if (submissions == 1) {
            pthread_mutex_lock(&submit_gate);
            while (producer_ready < producer_count - 1) {
                pthread_cond_wait(&submit_changed, &submit_gate);
            }
            pthread_mutex_unlock(&submit_gate);
        }
        if (submissions < producer_count ||
            submit_error == LIBUSB_ERROR_NO_DEVICE) {
            return submit_error;
        }
    }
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
    if (startup_progress && unused != NULL) {
        pthread_mutex_lock(&event_lock);
        pthread_mutex_lock(&startup_gate);
        startup_owner_ready = true;
        pthread_cond_broadcast(&startup_changed);
        while (!startup_lock_waiting) {
            pthread_cond_wait(&startup_changed, &startup_gate);
        }
        pthread_mutex_unlock(&startup_gate);
        struct lusb_stream_data *data = active_stream->backend_data;
        struct libusb_transfer *transfer = data->transfers[0];
        transfer->status = LIBUSB_TRANSFER_COMPLETED;
        transfer->actual_length = transfer->length;
        transfer->callback(transfer);
        pthread_mutex_lock(&startup_gate);
        startup_completion_ready = true;
        pthread_cond_broadcast(&startup_changed);
        while (startup_owner_hold && !startup_consumer_done) {
            pthread_cond_wait(&startup_changed, &startup_gate);
        }
        pthread_mutex_unlock(&startup_gate);
        if (duplex_stop) {
            for (size_t i = 0; i < data->num_transfers; ++i) {
                transfer = data->transfers[i];
                assert(data->transfer_status[i] == TRANSFER_CANCEL_PENDING);
                transfer->status = LIBUSB_TRANSFER_CANCELLED;
                if (cancel_timeout && i == 0) {
                    transfer->status = LIBUSB_TRANSFER_TIMED_OUT;
                }
                transfer->actual_length = 0;
                transfer->callback(transfer);
            }
            struct timespec deadline;
            clock_gettime(CLOCK_REALTIME, &deadline);
            ++deadline.tv_sec;
            pthread_mutex_lock(&startup_gate);
            transfers_retired = true;
            pthread_cond_broadcast(&startup_changed);
            while (!receiver_done) {
                if (pthread_cond_timedwait(&startup_changed, &startup_gate,
                                           &deadline) == ETIMEDOUT) {
                    break;
                }
            }
            stopped_while_held = receiver_done;
            pthread_mutex_unlock(&startup_gate);
        }
        pthread_mutex_unlock(&event_lock);
        return NULL;
    }
    if (startup_progress || startup_completion || disconnect_stage != 0 || event_failures) {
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
            } else if (startup_terminal_ready) {
                transfer->status = startup_terminal_status;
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
    if (submit_restart) {
        struct lusb_stream_data *data = active_stream->backend_data;
        MUTEX_LOCK(&active_stream->lock);
        const bool cancel = data->transfer_status[0] == TRANSFER_CANCEL_PENDING;
        MUTEX_UNLOCK(&active_stream->lock);
        if (cancel) {
            struct libusb_transfer *transfer = data->transfers[0];
            transfer->status = LIBUSB_TRANSFER_CANCELLED;
            transfer->actual_length = 0;
            transfer->callback(transfer);
        } else {
            usleep(1000);
        }
        return event_error;
    }
    if (retry_pending_rx) {
        if (waits == 1) {
            return 0;
        }
        if (waits == 2 && startup_callbacks == 0) {
            return LIBUSB_ERROR_OTHER;
        }
    }
    if (startup_progress) {
        pthread_mutex_lock(&startup_gate);
        startup_lock_waiting = true;
        pthread_cond_broadcast(&startup_changed);
        while (duplex_stop && !transfers_retired) {
            pthread_cond_wait(&startup_changed, &startup_gate);
        }
        pthread_mutex_unlock(&startup_gate);
        if (!duplex_stop) {
            finish_stream(NULL);
        }
        return 0;
    }
    if (sync_terminal_error) {
        pthread_mutex_lock(&submit_gate);
        if (slow_reap) {
            terminal_ready = true;
            pthread_cond_signal(&submit_changed);
        }
        while (terminal_error == 0 && !terminal_finish) {
            pthread_cond_wait(&submit_changed, &submit_gate);
        }
        const int error = terminal_error;
        pthread_mutex_unlock(&submit_gate);
        if (error != 0) {
            return error;
        }
        struct lusb_stream_data *data = active_stream->backend_data;
        for (size_t i = 0; i < data->num_transfers; ++i) {
            MUTEX_LOCK(&active_stream->lock);
            const transfer_status state = data->transfer_status[i];
            MUTEX_UNLOCK(&active_stream->lock);
            if (state == TRANSFER_CANCEL_PENDING) {
                if (slow_reap) {
                    usleep(112000);
                }
                ++reaped;
                data->transfers[i]->status = LIBUSB_TRANSFER_CANCELLED;
                data->transfers[i]->actual_length = 0;
                data->transfers[i]->callback(data->transfers[i]);
            }
        }
        return 0;
    }
    if (event_failures) {
        if (deferred_tx) {
            struct lusb_stream_data *data = active_stream->backend_data;
            if (waits == 1 && !prefill_tx) {
                unsigned int count = active_stream->samples_per_buffer;
                void *samples = deferred_tx[2];
                if (event_error) {
                    count *= 2;
                    samples = deferred_tx;
                }
                assert(sync_tx(active_stream->user_data, samples, count, NULL,
                               100) == 0);
            }
            if (!event_error) {
                stop_without_callback = data->num_avail == data->num_transfers;
                if (!stop_without_callback) {
                    assert(waits <= 2 && pending->length == USB_MSG_SIZE_SS);
                    assert(!memcmp(pending->buffer, deferred_tx[waits],
                                   USB_MSG_SIZE_SS));
                }
            }
        }
        if (waits == 1 && event_error != 0) {
            return event_error;
        }
        if (!deferred_tx && waits == 2 && event_error == LIBUSB_ERROR_IO) {
            return LIBUSB_ERROR_NO_MEM;
        }
        if (stop_without_callback) {
            if (event_error == 0 || event_error == LIBUSB_ERROR_INTERRUPTED ||
                event_error == LIBUSB_ERROR_TIMEOUT) {
                bladerf_submit_stream_buffer(active_stream,
                                              BLADERF_STREAM_SHUTDOWN, 0);
            }
            usleep(1000);
        } else {
            finish_stream(NULL);
        }
        return 0;
    }
    if (submit_cancel_race) {
        pthread_mutex_lock(&submit_gate);
        while (producer_done == 0) {
            pthread_cond_wait(&submit_changed, &submit_gate);
        }
        pthread_mutex_unlock(&submit_gate);
        if (submit_error == 0 && cancellations >= 2 &&
            active_stream->state != STREAM_DONE) {
            pending->status = LIBUSB_TRANSFER_CANCELLED;
            pending->actual_length = 0;
            pending->callback(pending);
        }
        return 0;
    }
    if (submit_retry) {
        pthread_mutex_lock(&submit_gate);
        while (producer_done < producer_count) {
            pthread_cond_wait(&submit_changed, &submit_gate);
        }
        pthread_mutex_unlock(&submit_gate);
        bladerf_submit_stream_buffer(active_stream, BLADERF_STREAM_SHUTDOWN, 0);
        if (submit_error == LIBUSB_ERROR_IO && submissions == producer_count) {
            pending->status = LIBUSB_TRANSFER_CANCELLED;
            pending->actual_length = 0;
            pending->callback(pending);
        }
        return 0;
    }
    if (submit_stop) {
        pthread_mutex_lock(&submit_gate);
        while (producer_ready < producer_count && producer_done == 0) {
            pthread_cond_wait(&submit_changed, &submit_gate);
        }
        pthread_mutex_unlock(&submit_gate);
        if (submit_deadline) {
            for (unsigned int wake = 0; wake < 30; ++wake) {
                usleep(20000);
                MUTEX_LOCK(&active_stream->lock);
                COND_SIGNAL(&active_stream->can_submit_buffer);
                MUTEX_UNLOCK(&active_stream->lock);
                pthread_mutex_lock(&submit_gate);
                const bool done = producer_done != 0;
                pthread_mutex_unlock(&submit_gate);
                if (done) {
                    break;
                }
            }
        }
        if (retirement == LIBUSB_TRANSFER_CANCELLED) {
            bladerf_submit_stream_buffer(active_stream,
                                          BLADERF_STREAM_SHUTDOWN, 0);
        }
        pending->status = retirement;
        pending->actual_length = 0;
        pending->callback(pending);
        pthread_mutex_lock(&submit_gate);
        while (producer_done < producer_count) {
            pthread_cond_wait(&submit_changed, &submit_gate);
        }
        pthread_mutex_unlock(&submit_gate);
        return 0;
    }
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
    if (prefill_tx) {
        if (buffer == NULL) {
            ++extra_starts;
            return BLADERF_STREAM_NO_DATA;
        }
        return tx_callback(dev, stream, meta, buffer, num_samples, user_data);
    }
    if (submit_restart && buffer == NULL) {
        pthread_mutex_lock(&submit_gate);
        ++restart_starts;
        pthread_cond_broadcast(&submit_changed);
        pthread_mutex_unlock(&submit_gate);
    }
    if (restart_inline) {
        unsigned int index = restart_callbacks++ % ARRAY_SIZE(startup_buffers);
        if (buffer != startup_buffers[index]) {
            fprintf(stderr, "Restart callback %u delivered the wrong buffer\n",
                    restart_callbacks);
            restart_ordered = false;
        }
        if (restart_callbacks == 1) return buffer;
        if (restart_callbacks == 5) return BLADERF_STREAM_SHUTDOWN;
        return BLADERF_STREAM_NO_DATA;
    }
    if (submit_stop) {
        return BLADERF_STREAM_NO_DATA;
    }
    if (disconnect_stage != 0) {
        return samples;
    }
    if (startup_completion) {
        if (startup_callbacks < ARRAY_SIZE(startup_callback_order)) {
            startup_callback_order[startup_callbacks] =
                ((unsigned char *)buffer - (unsigned char *)startup_samples) /
                sizeof(startup_samples[0]);
        }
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

static void *run_tx_stream(void *stream)
{
    return (void *)(intptr_t)bladerf_stream(stream, BLADERF_TX_X1);
}

static int test_submit_restart(struct bladerf *dev)
{
    const struct backend_fns backend = {
        .init_stream = init_backend, .deinit_stream = deinit_backend,
        .stream = stream_backend, .submit_stream_buffer = submit_backend,
    };
    const struct board_fns board = {
        .get_fw_version = firmware_version, .init_stream = async_init_stream,
        .deinit_stream = async_deinit_stream, .stream = async_run_stream,
        .submit_stream_buffer = submit_board,
    };
    dev->backend = &backend;
    dev->board = &board;
    MUTEX_INIT(&dev->lock);
    void **buffers;
    assert(bladerf_init_stream(&active_stream, dev, callback, &buffers, 2,
                               BLADERF_FORMAT_SC16_Q11, 2048, 1, NULL) == 0);
    submit_stop = submit_restart = true;
    submit_length = async_stream_buf_bytes(active_stream);
    submit_timeout = 2000;
    struct submit_producer producer = { .stream = active_stream,
                                        .buffer = buffers[1] };
    pthread_t owner, writer;
    void *result;
    unsigned int failures = 0;
    alarm(15);
    /* Wait for the first run and again for the next run of the same stream. */
    for (unsigned int run = 0; run < 2; ++run) {
        int nb = bladerf_submit_stream_buffer_nb(active_stream, buffers[1]);
        submit_producer = &producer;
        struct timespec before, after;
        clock_gettime(CLOCK_MONOTONIC, &before);
        int deadline = bladerf_submit_stream_buffer(active_stream, buffers[1], 30);
        clock_gettime(CLOCK_MONOTONIC, &after);
        double elapsed = (after.tv_sec - before.tv_sec) * 1000.0 +
                         (after.tv_nsec - before.tv_nsec) / 1000000.0;
        startup_waiters = producer_done = 0;
        producer.waiting_for_start = false;
        assert(pthread_create(&writer, NULL, submit_buffers, &producer) == 0);
        pthread_mutex_lock(&submit_gate);
        while (startup_waiters == 0 && producer_done == 0) {
            pthread_cond_wait(&submit_changed, &submit_gate);
        }
        pthread_mutex_unlock(&submit_gate);
        assert(pthread_create(&owner, NULL, run_tx_stream, active_stream) == 0);
        assert(pthread_join(writer, NULL) == 0);
        pthread_mutex_lock(&submit_gate);
        while (restart_starts <= run) {
            pthread_cond_wait(&submit_changed, &submit_gate);
        }
        pthread_mutex_unlock(&submit_gate);
        printf("run=%u nonblock=%d deadline=%d elapsed=%.1fms submit=%d "
               "transfers=%u\n", run, nb, deadline, elapsed, producer.status,
               submissions);
        failures += nb != BLADERF_ERR_WOULD_BLOCK || elapsed < 20 ||
                    elapsed > 500 || deadline != BLADERF_ERR_TIMEOUT ||
                    producer.status != 0 ||
                    submissions != run + 1 || pending->buffer != buffers[1];
        if (run == 0) {
            assert(bladerf_submit_stream_buffer(active_stream,
                                                BLADERF_STREAM_SHUTDOWN, 0) == 0);
            assert(pthread_join(owner, &result) == 0 && (intptr_t)result == 0);
        }
    }

    /* A producer already waiting for a slot belongs to the stopping run.
     * Delay its wake until the next run is ready to accept a buffer. */
    if (producer.status != 0) {
        assert(bladerf_submit_stream_buffer_nb(active_stream, buffers[1]) == 0);
    }
    hold_restart_wakeup = true;
    producer.buffer = buffers[0];
    assert(pthread_create(&writer, NULL, submit_buffers, &producer) == 0);
    pthread_mutex_lock(&submit_gate);
    while (producer_ready == 0) {
        pthread_cond_wait(&submit_changed, &submit_gate);
    }
    pthread_mutex_unlock(&submit_gate);
    assert(bladerf_submit_stream_buffer(active_stream, BLADERF_STREAM_SHUTDOWN,
                                        0) == 0);
    assert(pthread_join(owner, &result) == 0 && (intptr_t)result == 0);
    assert(pthread_create(&owner, NULL, run_tx_stream, active_stream) == 0);
    pthread_mutex_lock(&submit_gate);
    while (restart_starts < 3) {
        pthread_cond_wait(&submit_changed, &submit_gate);
    }
    hold_restart_wakeup = false;
    pthread_cond_broadcast(&submit_changed);
    pthread_mutex_unlock(&submit_gate);
    assert(pthread_join(writer, NULL) == 0);
    printf("prior run submit=%d transfers=%u\n", producer.status, submissions);
    failures += producer.status != BLADERF_ERR_UNEXPECTED || submissions != 2;
    assert(bladerf_submit_stream_buffer(active_stream, BLADERF_STREAM_SHUTDOWN,
                                        0) == 0);
    assert(pthread_join(owner, &result) == 0 && (intptr_t)result == 0);

    /* Explicit shutdown before another start also releases a waiting producer. */
    producer_done = startup_waiters = 0;
    producer.waiting_for_start = false;
    assert(pthread_create(&writer, NULL, submit_buffers, &producer) == 0);
    pthread_mutex_lock(&submit_gate);
    while (startup_waiters == 0 && producer_done == 0) {
        pthread_cond_wait(&submit_changed, &submit_gate);
    }
    pthread_mutex_unlock(&submit_gate);
    assert(bladerf_submit_stream_buffer(active_stream, BLADERF_STREAM_SHUTDOWN,
                                        0) == 0);
    assert(pthread_join(writer, NULL) == 0);
    failures += producer.status != BLADERF_ERR_UNEXPECTED;

    event_error = LIBUSB_ERROR_NO_DEVICE;
    int error = bladerf_stream(active_stream, BLADERF_TX_X1);
    int blocking = bladerf_submit_stream_buffer(active_stream, buffers[0], 30);
    int nb = bladerf_submit_stream_buffer_nb(active_stream, buffers[0]);
    printf("disconnect run=%d blocking=%d nonblock=%d\n", error, blocking, nb);
    failures += error != BLADERF_ERR_NODEV || blocking != error || nb != error;
    bladerf_deinit_stream(active_stream);
    MUTEX_DESTROY(&dev->lock);
    alarm(0);
    return failures != 0;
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
    if (argc == 2 && strcmp(argv[1], "--submit-restart") == 0) {
        return test_submit_restart(&dev);
    }
    active_stream = &stream;
    MUTEX_INIT(&stream.lock);
    COND_INIT(&stream.can_submit_buffer);
    unsigned int failures = 0;
    if (argc == 2 && strcmp(argv[1], "--tx-completion-race") == 0) {
        const struct backend_fns functions = {
            .stream = stream_backend,
            .submit_stream_buffer = submit_backend,
        };
        struct sync_worker worker = { .stream = &stream };
        struct bladerf_sync sync = { .worker = &worker, .initialized = true };
        struct buffer_mgmt *b = &sync.buf_mgmt;
        uint8_t input[4][USB_MSG_SIZE_SS], storage[4][USB_MSG_SIZE_SS];
        void *buffers[] = { storage[0], storage[1], storage[2], storage[3] };
        sync_buffer_status states[4];
        size_t lengths[4] = { 0 };
        b->actual_lengths = lengths;
        dev.backend = &functions;
        stream.cb = tx_callback;
        stream.user_data = &sync;
        stream.state = STREAM_RUNNING;
        stream.samples_per_buffer = USB_MSG_SIZE_SS / 4;
        sync.stream_config.layout = stream.layout;
        sync.stream_config.format = stream.format;
        sync.stream_config.samples_per_buffer = stream.samples_per_buffer;
        sync.stream_config.bytes_per_sample = 4;
        b->buffers = buffers;
        b->status = states;
        b->num_buffers = ARRAY_SIZE(buffers);
        MUTEX_INIT(&sync.lock);
        MUTEX_INIT(&worker.request_lock);
        MUTEX_INIT(&worker.state_lock);
        MUTEX_INIT(&b->lock);
        COND_INIT(&b->buf_ready);
        for (unsigned int n = 1; n <= 2; ++n) {
            for (unsigned int k = 0; k <= n; ++k) {
                memset(states, 0, sizeof(states));
                status[0] = status[1] = TRANSFER_AVAIL;
                for (unsigned int i = 0; i < n + 2; ++i) {
                    memset(input[i], 10 + i, sizeof(input[i]));
                }
                b->prod_i = 0;
                b->submitter = SYNC_TX_SUBMITTER_FN;
                sync.state = SYNC_STATE_BUFFER_READY;
                sync.stream_config.num_xfers = n;
                data.num_transfers = data.num_avail = n;
                data.i = 0;
                submissions = 0;
                complete_during_handoff = k;
                int result = sync_tx(&sync, input,
                                     (n + 2) * stream.samples_per_buffer,
                                     NULL, 1000);
                unsigned int i = k;
                unsigned int pending_count = n - data.num_avail;
                while (data.num_avail < n && i < n + 2) {
                    struct libusb_transfer *xfer = data.transfers[i % n];
                    failures += xfer->length != USB_MSG_SIZE_SS ||
                                memcmp(xfer->buffer, input[i], USB_MSG_SIZE_SS);
                    xfer->status = LIBUSB_TRANSFER_COMPLETED;
                    xfer->actual_length = xfer->length;
                    xfer->callback(xfer);
                    ++i;
                }
                printf("slots=%u handoff=%u status=%d pending=%u "
                       "sent=%u expected=%u\n",
                       n, k, result, pending_count, submissions, n + 2);
                failures += result != 0 || complete_during_handoff ||
                            submissions != n + 2 || data.num_avail != n ||
                            i != n + 2;
            }
        }
        /* Lose the first transfer with the second buffer still deferred. */
        b->prod_i = 0;
        b->num_buffers = 2;
        b->submitter = SYNC_TX_SUBMITTER_FN;
        sync.state = SYNC_STATE_BUFFER_READY;
        sync.stream_config.num_xfers = 1;
        data.num_transfers = data.num_avail = 1;
        data.i = submissions = waits = 0;
        stream.state = STREAM_IDLE;
        COND_INIT(&stream.stream_started);
        event_failures = true;
        const struct board_fns board = { .submit_stream_buffer = submit_board };
        dev.board = &board;
        deferred_tx = input;
        event_error = LIBUSB_ERROR_IO;
        const int error = async_run_stream(&stream, BLADERF_TX_X1);
        assert(error == BLADERF_ERR_IO && submissions == 1 && cancellations == 1);
        assert(states[1] == SYNC_BUFFER_FULL);
        worker.requests = SYNC_WORKER_START;
        worker.state = exec_idle_state(&sync);
        assert(worker.state == SYNC_WORKER_STATE_RUNNING);
        waits = submissions = event_error = 0;
        const int retry = async_run_stream(&stream, BLADERF_TX_X1);
        printf("Restart after TX error %d: retry=%d submitted=%u expected=2\n",
               error, retry, submissions);
        failures += retry != 0 || submissions != 2 ||
                    b->submitter != SYNC_TX_SUBMITTER_FN;
        prefill_tx = true;
        stop_without_callback = false;
        stream.cb = callback;
        waits = submissions = 0;
        const int prefilled = async_run_stream(&stream, BLADERF_TX_X1);
        printf("Occupied TX slot: callbacks without space=%u submitted=%u\n",
               extra_starts, submissions);
        failures += prefilled != 0 || extra_starts != 0 || submissions != 2;
        COND_DESTROY(&stream.stream_started);
        COND_DESTROY(&b->buf_ready);
        MUTEX_DESTROY(&b->lock);
        MUTEX_DESTROY(&worker.state_lock);
        MUTEX_DESTROY(&worker.request_lock);
        MUTEX_DESTROY(&sync.lock);
        COND_DESTROY(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--primed-teardown") == 0) {
        const struct backend_fns functions = {
            .init_stream          = init_backend,
            .deinit_stream        = deinit_backend,
            .stream               = primed_backend,
            .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = {
            .get_fw_version   = firmware_version,
            .get_capabilities = capabilities,
        };
        struct bladerf_sync sync = { .initialized = false };
        dev.backend              = &functions;
        dev.board                = &board;
        hold_primed_worker       = true;
        assert(sync_init(&sync, &dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11, 4,
                         8192, USB_MSG_SIZE_SS, 2, 0) == 0);
        assert(sync_prime_stream(&sync, 1000) == 0);
        assert(sync.active_calls == 0);
        const int status = sync_deinit(&sync);
        printf("primed RX teardown: status=%d post-stop backend starts=%u\n",
               status, primed_starts);
        COND_DESTROY(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return status != 0 || primed_starts != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--rx-restart-order") == 0) {
        struct libusb_transfer third = { .dev_handle = NULL };
        struct libusb_transfer fourth = { .dev_handle = NULL };
        struct libusb_transfer *ring[] = { &transfer, &second, &third, &fourth };
        transfer_status states[] = { TRANSFER_AVAIL, TRANSFER_AVAIL,
                                     TRANSFER_AVAIL, TRANSFER_AVAIL };
        data.transfers = ring;
        data.transfer_status = states;
        data.num_transfers = data.num_avail = ARRAY_SIZE(ring);
        stream.layout = BLADERF_RX_X1;
        stream.buffers = startup_buffers;
        restart_ordered = true;
        for (unsigned int run = 0; run < 3; ++run) {
            restart_inline = run == 2 ? 3 : 4;
            submissions = restart_callbacks = 0;
            stream.state = STREAM_RUNNING;
            if (lusb_stream(&backend, &stream, stream.layout) != 0 ||
                stream.error_code || restart_callbacks != 5 ||
                data.num_avail != ARRAY_SIZE(ring)) {
                ++failures;
            }
        }
        COND_DESTROY(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures || !restart_ordered;
    }
    if (argc == 2 && strcmp(argv[1], "--rx-startup-pending-errors") == 0) {
        char *options[] = {
            "--rx-startup-pending-nodev", "--rx-startup-pending-io",
            "--rx-startup-pending-timeout", "--rx-startup-pending-stop",
        };
        for (size_t i = 0; i < ARRAY_SIZE(options); ++i) {
            fflush(NULL);
            const pid_t child = fork();
            assert(child >= 0);
            if (child == 0) {
                char *arguments[] = {argv[0], options[i], NULL};
                exit(main(2, arguments));
            }
            int status;
            assert(waitpid(child, &status, 0) == child);
            failures += !WIFEXITED(status) || WEXITSTATUS(status) != 0;
        }
        printf("RX pending terminal cases=4 failures=%u\n", failures);
        COND_DESTROY(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    slow_reap = argc == 2 && strcmp(argv[1], "--slow-reap") == 0;
    if (slow_reap || (argc == 2 && strcmp(argv[1], "--sync-terminal-errors") == 0)) {
        const struct backend_fns functions = {
            .init_stream = init_backend, .deinit_stream = deinit_backend,
            .stream = stream_backend, .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = {
            .get_fw_version = firmware_version, .get_capabilities = capabilities,
        };
        const bladerf_format formats[] = {
            BLADERF_FORMAT_SC16_Q11, BLADERF_FORMAT_SC8_Q7,
            BLADERF_FORMAT_SC16_Q11_META, BLADERF_FORMAT_SC8_Q7_META,
        };
        const int errors[] = {LIBUSB_ERROR_IO, LIBUSB_ERROR_NO_DEVICE};
        const unsigned int timeouts[] = {30, 0};
        dev.backend = &functions;
        dev.board = &board;
        stream_capabilities = BLADERF_CAP_FPGA_8BIT_SAMPLES;
        sync_terminal_error = true;
        if (slow_reap) {
            struct bladerf_sync sync = { .initialized = false };
            alarm(10);
            assert(sync_init(&sync, &dev, BLADERF_RX_X1,
                             BLADERF_FORMAT_SC8_Q7_META, 256, 32768,
                             USB_MSG_SIZE_SS, 32, 5000) == 0);
            active_stream = sync.worker->stream;
            assert(sync_prime_stream(&sync, 1000) == 0);
            pthread_mutex_lock(&submit_gate);
            while (!terminal_ready) {
                pthread_cond_wait(&submit_changed, &submit_gate);
            }
            pthread_mutex_unlock(&submit_gate);
            const int result = sync_deinit(&sync);
            alarm(0);
            printf("RX shutdown: %d, submitted=%u cancelled=%u reaped=%u live=%u\n",
                   result, submissions, cancellations, reaped, live_transfers);
            COND_DESTROY(&stream.can_submit_buffer);
            MUTEX_DESTROY(&stream.lock);
            return result != BLADERF_ERR_TIMEOUT || submissions != 32 ||
                   cancellations != 32 || reaped != 32 || live_transfers ||
                   stream_allocations;
        }
        for (unsigned int profile = 0; profile < ARRAY_SIZE(formats) * 2;
             ++profile) {
            for (unsigned int reason = 0; reason < ARRAY_SIZE(errors); ++reason) {
                for (unsigned int timed = 0; timed < ARRAY_SIZE(timeouts); ++timed) {
                    fflush(NULL);
                    const pid_t child = fork();
                    assert(child >= 0);
                    if (child == 0) {
                        const bool metadata = profile / 2 >= 2;
                        const unsigned int channels = 1 + profile % 2;
                        const bladerf_channel_layout layout =
                            BLADERF_TX_X1 + 2 * (channels - 1);
                        struct bladerf_sync sync = { .initialized = false };
                        struct bladerf_metadata meta = {
                            .flags = BLADERF_META_FLAG_TX_BURST_START |
                                     BLADERF_META_FLAG_TX_NOW,
                        };
                        struct bladerf_metadata *user_meta = NULL;
                        if (metadata) user_meta = &meta;
                        alarm(3);
                        assert(sync_init(&sync, &dev, layout,
                            formats[profile / 2], 4, 8192, USB_MSG_SIZE_SS,
                            2, 0) == 0);
                        active_stream = sync.worker->stream;
                        unsigned int count = sync.stream_config.samples_per_buffer;
                        if (metadata) {
                            count = sync.meta.msg_per_buf * sync.meta.samples_per_msg;
                        }
                        const size_t bytes = samples2bytes(&sync, count);
                        uint8_t *payload = malloc(bytes);
                        assert(payload != NULL);
                        memset(payload, 0x35, bytes);
                        assert(sync_tx(&sync, payload, count - channels,
                                       user_meta, 1000) == 0);
                        assert(submissions == 0);
                        pthread_mutex_lock(&submit_gate);
                        terminal_error = errors[reason];
                        pthread_cond_broadcast(&submit_changed);
                        pthread_mutex_unlock(&submit_gate);
                        assert(sync_worker_wait_for_state(sync.worker,
                            SYNC_WORKER_STATE_IDLE, 1000) == 0);
                        meta.flags = 0;
                        const int expected = error_conv(errors[reason]);
                        const int result = sync_tx(&sync, payload, channels,
                                                   user_meta, timeouts[timed]);
                        printf("terminal profile=%u reason=%d timeout=%u "
                               "result=%d expected=%d submissions=%u\n",
                               profile, errors[reason], timeouts[timed],
                               result, expected, submissions);
                        fflush(NULL);
                        bool passed = result == expected && submissions == 0;
                        if (passed) {
                            const size_t retained_bytes =
                                async_stream_buf_bytes(active_stream);
                            uint8_t *retained = malloc(retained_bytes);
                            assert(retained != NULL);
                            memcpy(retained, sync.buf_mgmt.buffers[0],
                                   retained_bytes);
                            const int cached = sync_tx(&sync, payload, channels,
                                                       user_meta, 1000);
                            passed = cached == expected && submissions == 0;
                            pthread_mutex_lock(&submit_gate);
                            terminal_error = 0;
                            pthread_mutex_unlock(&submit_gate);
                            const int retry = sync_tx(&sync, payload, channels,
                                                      user_meta, 1000);
                            passed &= retry == 0 && submissions == 1 &&
                                memcmp(sync.buf_mgmt.buffers[0], retained,
                                       retained_bytes) == 0;
                            free(retained);
                            printf("terminal cached=%d retry=%d submissions=%u "
                                   "passed=%u\n", cached, retry, submissions,
                                   passed);
                            size_t length = 0;
                            async_submit_stream_buffer(active_stream,
                                BLADERF_STREAM_SHUTDOWN, &length, 1000,
                                true, false);
                            pthread_mutex_lock(&submit_gate);
                            terminal_finish = true;
                            pthread_cond_broadcast(&submit_changed);
                            pthread_mutex_unlock(&submit_gate);
                            assert(sync_worker_wait_for_state(sync.worker,
                                SYNC_WORKER_STATE_IDLE, 1000) == 0);
                            passed &= sync.worker->err_code == 0;
                        }
                        free(payload);
                        sync_deinit(&sync);
                        COND_DESTROY(&stream.can_submit_buffer);
                        MUTEX_DESTROY(&stream.lock);
                        alarm(0);
                        fflush(NULL);
                        exit(!passed);
                    }
                    int child_status;
                    assert(waitpid(child, &child_status, 0) == child);
                    printf("terminal profile=%u reason=%u timed=%u status=%d\n",
                           profile, reason, timed, child_status);
                    failures += !WIFEXITED(child_status) ||
                                WEXITSTATUS(child_status) != 0;
                }
            }
        }
        COND_DESTROY(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--event-failures") == 0 ||
                     strcmp(argv[1], "--event-recovery") == 0 ||
                      strcmp(argv[1], "--event-wait-timeout") == 0)) {
        const bool wait_timeout = strcmp(argv[1], "--event-wait-timeout") == 0;
        const bool recovery = strcmp(argv[1], "--event-recovery") == 0;
        const struct backend_fns stream_fns = {
            .stream = stream_backend, .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = {
            .stream = async_run_stream, .submit_stream_buffer = submit_board,
        };
        const struct {
            bladerf_channel_layout layout;
            unsigned int active;
            bool drain;
        } profiles[] = {
            {BLADERF_TX_X1, 0, false},
            {BLADERF_TX_X1, 1, false}, {BLADERF_TX_X1, 2, false},
            {BLADERF_RX_X1, 1, false}, {BLADERF_RX_X1, 2, false},
            {BLADERF_TX_X1, 1, true}, {BLADERF_TX_X1, 2, true},
        };
        const int errors[] = {LIBUSB_ERROR_IO, LIBUSB_ERROR_NO_MEM,
                              LIBUSB_ERROR_INTERRUPTED, 0, LIBUSB_ERROR_TIMEOUT};
        const int expected[] = {BLADERF_ERR_IO, BLADERF_ERR_MEM, 0, 0, 0};
        const struct rlimit no_core = {0, 0};
        setrlimit(RLIMIT_CORE, &no_core);
        dev.backend = &stream_fns;
        dev.board = &board;
        COND_INIT(&stream.stream_started);
        event_failures = true;
        for (unsigned int profile = 0; profile < ARRAY_SIZE(profiles); ++profile) {
            for (unsigned int reason = 0; reason < ARRAY_SIZE(errors); ++reason) {
                if ((errors[reason] == LIBUSB_ERROR_TIMEOUT) != wait_timeout) {
                    continue;
                }
                fflush(NULL);
                const pid_t child = fork();
                if (child < 0) {
                    return 1;
                }
                if (child == 0) {
                    stop_without_callback = profiles[profile].active == 0;
                    event_error = errors[reason];
                    if (profiles[profile].active != 0) {
                        data.num_transfers = profiles[profile].active;
                    }
                    data.num_avail = data.num_transfers;
                    stream.buffers = startup_buffers;
                    stream.transfer_timeout = 0;
                    if (profiles[profile].drain) {
                        stream.drain_on_shutdown = true;
                        stream.transfer_timeout = 1000;
                    }
                    alarm(3);
                    const int result = bladerf_stream(&stream,
                                                      profiles[profile].layout);
                    alarm(0);
                    const bool canceled = expected[reason] == 0 ||
                        cancellations == profiles[profile].active;
                    printf("event-failure profile=%u reason=%u result=%d "
                           "state=%d available=%zu canceled=%u\n", profile,
                           reason, result, stream.state, data.num_avail,
                           cancellations);
                    bool passed = result == expected[reason] && canceled &&
                        stream.state == STREAM_DONE &&
                        data.num_avail == data.num_transfers;
                    if (recovery && passed) {
                        event_error = 0;
                        waits = 0;
                        const int retry = bladerf_stream(&stream,
                            profiles[profile].layout);
                        printf("event-recovery profile=%u reason=%u retry=%d "
                               "error=%d\n", profile, reason, retry,
                               stream.error_code);
                        passed = retry == 0 && stream.error_code == 0 &&
                            stream.state == STREAM_DONE &&
                            data.num_avail == data.num_transfers;
                    }
                    fflush(NULL);
                    _exit(!passed);
                }
                int child_status;
                if (waitpid(child, &child_status, 0) != child) {
                    return 1;
                }
                printf("event-failure profile=%u reason=%u child_status=%d\n",
                       profile, reason, child_status);
                failures += !WIFEXITED(child_status) ||
                            WEXITSTATUS(child_status) != 0;
            }
        }
        pthread_cond_destroy(&stream.stream_started);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--submit-cancel-race") == 0) {
        const struct backend_fns submit_fns = {
            .stream = stream_backend, .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = { .submit_stream_buffer = submit_board };
        const int errors[] = {LIBUSB_ERROR_IO, LIBUSB_ERROR_NO_DEVICE, 0};
        const int expected[] = {BLADERF_ERR_IO, BLADERF_ERR_NODEV, 0};
        const struct rlimit no_core = {0, 0};
        setrlimit(RLIMIT_CORE, &no_core);
        dev.backend = &submit_fns;
        dev.board = &board;
        COND_INIT(&stream.stream_started);
        submit_stop = submit_cancel_race = true;
        for (unsigned int transfers_count = 1; transfers_count <= 2;
             ++transfers_count) {
            for (unsigned int reason = 0; reason < ARRAY_SIZE(errors); ++reason) {
                fflush(NULL);
                const pid_t child = fork();
                if (child < 0) {
                    return 1;
                }
                if (child == 0) {
                    submit_error = errors[reason];
                    data.num_transfers = data.num_avail = transfers_count;
                    stream.state = STREAM_IDLE;
                    stream.transfer_timeout = 0;
                    struct submit_producer producer = { .stream = &stream };
                    pthread_t thread;
                    alarm(3);
                    pthread_create(&thread, NULL, submit_buffers, &producer);
                    const int result = async_run_stream(&stream, BLADERF_TX_X1);
                    pthread_join(thread, NULL);
                    alarm(0);
                    printf("cancel-race transfers=%u reason=%u result=%d "
                           "producer=%d state=%d available=%zu\n",
                           transfers_count, reason, result, producer.status,
                           stream.state, data.num_avail);
                    fflush(NULL);
                    _exit(result != 0 || producer.status != expected[reason] ||
                          stream.state != STREAM_DONE ||
                          data.num_avail != data.num_transfers);
                }
                int child_status;
                if (waitpid(child, &child_status, 0) != child) {
                    return 1;
                }
                printf("cancel-race transfers=%u reason=%u child_status=%d\n",
                       transfers_count, reason, child_status);
                failures += !WIFEXITED(child_status) ||
                            WEXITSTATUS(child_status) != 0;
            }
        }
        pthread_cond_destroy(&stream.stream_started);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--submit-deadline") == 0 ||
                     strcmp(argv[1], "--submit-start-deadline") == 0)) {
        const bool before_start = strcmp(argv[1], "--submit-start-deadline") == 0;
        const struct backend_fns submit_fns = {
            .stream = stream_backend, .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = { .submit_stream_buffer = submit_board };
        dev.backend = &submit_fns;
        dev.board = &board;
        COND_INIT(&stream.stream_started);
        stream.state = STREAM_IDLE;
        submit_stop = submit_deadline = true;
        submit_timeout = 100;
        struct submit_producer producer = { .stream = &stream };
        pthread_t thread;
        struct timespec before, after;
        clock_gettime(CLOCK_MONOTONIC, &before);
        alarm(4);
        pthread_create(&thread, NULL, submit_buffers, &producer);
        int result = 0;
        if (before_start) {
            pthread_mutex_lock(&submit_gate);
            while (startup_waiters == 0 && producer_done == 0) {
                pthread_cond_wait(&submit_changed, &submit_gate);
            }
            pthread_mutex_unlock(&submit_gate);
            for (unsigned int wake = 0; wake < 30; ++wake) {
                usleep(20000);
                MUTEX_LOCK(&stream.lock);
                COND_SIGNAL(&stream.stream_started);
                MUTEX_UNLOCK(&stream.lock);
                pthread_mutex_lock(&submit_gate);
                const bool done = producer_done != 0;
                pthread_mutex_unlock(&submit_gate);
                if (done) {
                    break;
                }
            }
        } else {
            result = async_run_stream(&stream, BLADERF_TX_X1);
        }
        pthread_join(thread, NULL);
        alarm(0);
        clock_gettime(CLOCK_MONOTONIC, &after);
        const double elapsed_ms = (after.tv_sec - before.tv_sec) * 1000.0 +
                                  (after.tv_nsec - before.tv_nsec) / 1000000.0;
        printf("deadline result=%d producer=%d submissions=%u elapsed=%.3fms\n",
               result, producer.status, submissions, elapsed_ms);
        const bool passed = result == 0 && producer.status == BLADERF_ERR_TIMEOUT &&
                            submissions == !before_start && elapsed_ms >= 80 &&
                            elapsed_ms < 350;
        pthread_cond_destroy(&stream.stream_started);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return !passed;
    }
    if (argc == 2 && strcmp(argv[1], "--init-capabilities") == 0) {
        const struct backend_fns init_fns = {
            .init_stream = init_backend, .deinit_stream = deinit_backend,
        };
        const struct board_fns board = {
            .name = "bladerf2", .init_stream = async_init_stream,
            .get_fw_version = firmware_version, .get_capabilities = capabilities,
        };
        const uint64_t packet = BLADERF_CAP_FW_SHORT_PACKET |
                                BLADERF_CAP_FPGA_PACKET_META;
        const uint64_t supported = packet | BLADERF_CAP_FPGA_8BIT_SAMPLES;
        const struct {
            bladerf_format format;
            uint64_t capabilities;
            int expected;
        } cases[] = {
            {BLADERF_FORMAT_SC8_Q7, 0, BLADERF_ERR_UNSUPPORTED},
            {BLADERF_FORMAT_SC8_Q7_META, 0, BLADERF_ERR_UNSUPPORTED},
            {BLADERF_FORMAT_PACKET_META, 0, BLADERF_ERR_UNSUPPORTED},
            {BLADERF_FORMAT_PACKET_META, BLADERF_CAP_FW_SHORT_PACKET,
             BLADERF_ERR_UNSUPPORTED},
            {BLADERF_FORMAT_PACKET_META, BLADERF_CAP_FPGA_PACKET_META,
             BLADERF_ERR_UNSUPPORTED},
            {BLADERF_FORMAT_SC8_Q7, supported, 0},
            {BLADERF_FORMAT_SC8_Q7_META, supported, 0},
            {BLADERF_FORMAT_PACKET_META, supported, 0},
        };
        dev.backend = &init_fns;
        dev.board = &board;
        MUTEX_INIT(&dev.lock);
        for (unsigned int i = 0; i < ARRAY_SIZE(cases); ++i) {
            struct bladerf_stream *initialized = NULL;
            stream_capabilities = cases[i].capabilities;
            stream_allocations = 0;
            const int result = bladerf_init_stream(&initialized, &dev, callback,
                NULL, 4, cases[i].format, 8192, 4, NULL);
            if (result == 0) {
                async_deinit_stream(initialized);
            }
            printf("capabilities case=%u format=%d result=%d allocations=%u\n",
                   i, cases[i].format, result, stream_allocations);
            failures += result != cases[i].expected || stream_allocations != 0;
        }
        MUTEX_DESTROY(&dev.lock);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--init-transfer-failures") == 0 ||
                     strcmp(argv[1], "--init-host-allocations") == 0 ||
                     strcmp(argv[1], "--init-resource-failures") == 0)) {
        const bool resource_failures =
            strcmp(argv[1], "--init-resource-failures") == 0;
        const bool host_failures =
            resource_failures || strcmp(argv[1], "--init-host-allocations") == 0;
        const struct backend_fns init_fns = {
            .init_stream = init_backend, .deinit_stream = deinit_backend,
        };
        const struct board_fns board = {
            .init_stream = async_init_stream, .get_fw_version = firmware_version,
        };
        const struct rlimit no_core = {0, 0};
        setrlimit(RLIMIT_CORE, &no_core);
        dev.backend = &init_fns;
        dev.board = &board;
        for (unsigned int public_api = 0; public_api < 2; ++public_api) {
            unsigned int allocations = 4;
            if (host_failures) {
                allocations = 3;
                if (public_api) {
                    allocations = 9;
                }
            }
            unsigned int cases = allocations;
            if (resource_failures && public_api) {
                cases += 2;
            }
            for (unsigned int failure = 0; failure <= cases; ++failure) {
                fflush(NULL);
                const pid_t child = fork();
                if (child < 0) {
                    return 1;
                }
                if (child == 0) {
                    struct bladerf_stream *initialized = NULL;
                    transfer_allocations = live_transfers = 0;
                    stream_allocations = host_allocations = 0;
                    if (resource_failures && failure > allocations) {
                        fail_condition_init = failure - allocations;
                    } else if (host_failures) {
                        fail_host_allocation = failure;
                    } else {
                        fail_transfer = failure;
                    }
                    MUTEX_INIT(&dev.lock);
                    int result;
                    if (public_api) {
                        result = bladerf_init_stream(&initialized, &dev,
                            callback, NULL, 4, BLADERF_FORMAT_SC16_Q11,
                            8192, 4, NULL);
                        if (result == 0) {
                            async_deinit_stream(initialized);
                        }
                    } else {
                        stream.backend_data = NULL;
                        result = lusb_init_stream(NULL, &stream, 4);
                        if (result == 0) {
                            lusb_deinit_stream(NULL, &stream);
                        }
                    }
                    MUTEX_DESTROY(&dev.lock);
                    int expected = 0;
                    if (failure != 0) {
                        expected = BLADERF_ERR_MEM;
                    }
                    if (resource_failures && failure > allocations) {
                        expected = BLADERF_ERR_UNEXPECTED;
                    }
                    printf("init public=%u allocation=%u result=%d live=%u "
                           "host=%u mutexes=%u conditions=%u\n", public_api,
                           failure, result, live_transfers, stream_allocations,
                           stream_mutexes, stream_conditions);
                    fflush(NULL);
                    _exit(result != expected || live_transfers != 0 ||
                          stream_allocations != 0 || (resource_failures &&
                          (stream_mutexes != 0 || stream_conditions != 0)));
                }
                int child_status;
                if (waitpid(child, &child_status, 0) != child) {
                    return 1;
                }
                const bool passed = WIFEXITED(child_status) &&
                                    WEXITSTATUS(child_status) == 0;
                printf("init public=%u allocation=%u child_status=%d\n",
                       public_api, failure, child_status);
                failures += !passed;
            }
        }
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--sync-startup") == 0 ||
                     strcmp(argv[1], "--sync-submit-deadline") == 0 ||
                     strcmp(argv[1], "--sync-submit-recovery") == 0)) {
        const bool recovery = strcmp(argv[1], "--sync-submit-recovery") == 0;
        sync_submit_deadline = recovery ||
            strcmp(argv[1], "--sync-submit-deadline") == 0;
        const struct backend_fns submit_fns = {
            .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = { .submit_stream_buffer = submit_board };
        dev.backend = &submit_fns;
        dev.board = &board;
        COND_INIT(&stream.stream_started);
        submit_stop = true;
        alarm(15);
        const bladerf_stream_state states[] = {STREAM_IDLE, STREAM_DONE};
        const unsigned int stream_timeouts[] = {1000, 0, 10};
        const bladerf_format formats[] = {
            BLADERF_FORMAT_SC16_Q11, BLADERF_FORMAT_SC16_Q11_META,
            BLADERF_FORMAT_SC8_Q7_META, BLADERF_FORMAT_PACKET_META,
        };
        unsigned int cases = ARRAY_SIZE(states);
        if (sync_submit_deadline) cases *= ARRAY_SIZE(stream_timeouts);
        if (recovery) cases *= ARRAY_SIZE(formats);
        for (unsigned int i = 0; i < cases; ++i) {
            const bladerf_stream_state prior = states[i % ARRAY_SIZE(states)];
            stream.state = prior;
            producer_done = startup_waiters = submissions = 0;
            sync_buffer_status buffers_status[] = {
                SYNC_BUFFER_PARTIAL, SYNC_BUFFER_EMPTY,
            };
            void *buffers[] = {samples, startup_samples[1]};
            size_t lengths[] = {0, 0};
            struct sync_worker worker = {
                .stream = &stream, .state = SYNC_WORKER_STATE_RUNNING,
            };
            struct bladerf_sync sync = {
                .worker = &worker, .initialized = true,
                .state = SYNC_STATE_USING_BUFFER,
                .stream_config = {
                    .format = BLADERF_FORMAT_SC16_Q11, .timeout_ms = 1000,
                    .layout = BLADERF_TX_X1, .samples_per_buffer = 1024,
                    .num_xfers = 1, .bytes_per_sample = 4,
                },
                .buf_mgmt = {
                    .status = buffers_status, .buffers = buffers,
                    .num_buffers = 2, .submitter = SYNC_TX_SUBMITTER_FN,
                    .partial_off = 1024,
                },
            };
            struct submit_producer producer = { .stream = &stream,
                                                .sync = &sync };
            if (sync_submit_deadline) {
                sync.stream_config.timeout_ms =
                    stream_timeouts[(i / ARRAY_SIZE(states)) %
                                    ARRAY_SIZE(stream_timeouts)];
            }
            if (recovery) {
                const bladerf_format format = formats[i /
                    (ARRAY_SIZE(states) * ARRAY_SIZE(stream_timeouts))];
                const unsigned int bytes = samples_to_bytes(format, 1);
                stream.format = sync.stream_config.format = format;
                stream.samples_per_buffer =
                    sync.stream_config.samples_per_buffer = sizeof(samples) / bytes;
                stream.cb = tx_callback;
                stream.user_data = &sync;
                sync.stream_config.bytes_per_sample = bytes;
                sync.buf_mgmt.actual_lengths = lengths;
                sync.meta.msg_size = sizeof(samples);
                sync.meta.msg_per_buf = 1;
                sync.meta.samples_per_msg = (sizeof(samples) -
                                             METADATA_HEADER_SIZE) / bytes;
                sync.meta.curr_msg_off = sync.meta.samples_per_msg - 1;
                sync.meta.curr_msg = (uint8_t *)samples;
                sync.meta.samples_per_ts = 1;
                sync.meta.in_burst = true;
                sync.meta.state = SYNC_META_STATE_SAMPLES;
                if (format == BLADERF_FORMAT_PACKET_META) {
                    sync.state = SYNC_STATE_USING_PACKET_META;
                } else if (format != BLADERF_FORMAT_SC16_Q11) {
                    sync.state = SYNC_STATE_USING_BUFFER_META;
                }
                COND_INIT(&sync.buf_mgmt.buf_ready);
                MUTEX_INIT(&worker.request_lock);
            }
            MUTEX_INIT(&sync.lock);
            MUTEX_INIT(&sync.buf_mgmt.lock);
            MUTEX_INIT(&worker.state_lock);
            struct timespec before, after;
            clock_gettime(CLOCK_MONOTONIC, &before);
            pthread_t thread;
            pthread_create(&thread, NULL, submit_buffers, &producer);
            pthread_mutex_lock(&submit_gate);
            while (startup_waiters == 0 && producer_done == 0) {
                pthread_cond_wait(&submit_changed, &submit_gate);
            }
            pthread_mutex_unlock(&submit_gate);
            if (sync_submit_deadline) {
                for (unsigned int wake = 0; wake < 15; ++wake) {
                    usleep(20000);
                    pthread_mutex_lock(&submit_gate);
                    const bool done = producer_done != 0;
                    pthread_mutex_unlock(&submit_gate);
                    if (done) break;
                }
            }
            pthread_mutex_lock(&submit_gate);
            const bool done = producer_done != 0;
            pthread_mutex_unlock(&submit_gate);
            if (!done) {
                MUTEX_LOCK(&stream.lock);
                stream.state = STREAM_RUNNING;
                pthread_cond_broadcast(&stream.stream_started);
                MUTEX_UNLOCK(&stream.lock);
            }
            pthread_join(thread, NULL);
            clock_gettime(CLOCK_MONOTONIC, &after);
            const double elapsed_ms = (after.tv_sec - before.tv_sec) * 1000.0 +
                                      (after.tv_nsec - before.tv_nsec) / 1000000.0;
            const bool packet = stream.format == BLADERF_FORMAT_PACKET_META;
            bool passed = producer.status == 0 && submissions == 1 &&
                buffers_status[0] == SYNC_BUFFER_IN_FLIGHT &&
                sync.buf_mgmt.submitter == SYNC_TX_SUBMITTER_FN;
            if (sync_submit_deadline) {
                const sync_buffer_status expected =
                    packet ? SYNC_BUFFER_EMPTY : SYNC_BUFFER_FULL;
                passed = producer.status == BLADERF_ERR_TIMEOUT &&
                         submissions == 0 && elapsed_ms < 150 &&
                         buffers_status[0] == expected;
            }
            printf("sync-startup prior=%d status=%d submissions=%u buffer=%d "
                   "submitter=%d stream_timeout=%u elapsed_ms=%.2f passed=%u\n", prior,
                   producer.status, submissions, buffers_status[0],
                   sync.buf_mgmt.submitter, sync.stream_config.timeout_ms,
                   elapsed_ms, passed);
            failures += !passed;
            if (recovery) {
                uint8_t retained[sizeof(samples)];
                const int16_t next_sample[] = {0x123, 0x456};
                struct bladerf_metadata meta = { .timestamp = 0 };
                memcpy(retained, samples, sizeof(samples));
                MUTEX_LOCK(&stream.lock);
                stream.state = STREAM_RUNNING;
                MUTEX_UNLOCK(&stream.lock);
                fail_first_submission = true;
                const int failed = sync_tx(&sync, next_sample, 1, &meta, 100);
                fail_first_submission = false;
                const int result = sync_tx(&sync, next_sample, 1, &meta, 100);
                passed = failed == BLADERF_ERR_IO && result == 0 &&
                         submissions == 2;
                size_t offset = METADATA_HEADER_SIZE;
                if (stream.format == BLADERF_FORMAT_SC16_Q11) {
                    offset = 0;
                }
                if (packet) {
                    const uint32_t deferred[] = { 1, 2 };
                    passed = passed && pending->buffer == buffers[0] &&
                             pending->length == (int)(offset + sizeof(next_sample)) &&
                             buffers_status[1] == SYNC_BUFFER_EMPTY &&
                             memcmp(pending->buffer + offset, next_sample,
                                    sizeof(next_sample)) == 0;
                    if (passed) {
                        passed = sync_tx(&sync, deferred, ARRAY_SIZE(deferred),
                                         &meta, 100) == 0 && submissions == 2;
                    }
                    if (passed) {
                        pending->status = LIBUSB_TRANSFER_COMPLETED;
                        pending->actual_length = pending->length;
                        pending->callback(pending);
                        passed = submissions == 3 &&
                                 pending->buffer == buffers[1] &&
                                 pending->length == (int)(offset + sizeof(deferred)) &&
                                 memcmp(pending->buffer + offset, deferred,
                                        sizeof(deferred)) == 0;
                    }
                } else {
                    passed &= memcmp(retained, samples, sizeof(samples)) == 0;
                    passed &= memcmp((uint8_t *)buffers[1] + offset, next_sample,
                                     sync.stream_config.bytes_per_sample) == 0;
                }
                printf("sync-recovery format=%d prior=%d failed=%d retry=%d "
                       "submissions=%u passed=%u\n", stream.format, prior,
                       failed, result, submissions, passed);
                failures += !passed;
            }
            if (submissions != 0) {
                bladerf_submit_stream_buffer(&stream,
                                               BLADERF_STREAM_SHUTDOWN, 0);
                pending->status = LIBUSB_TRANSFER_CANCELLED;
                pending->callback(pending);
            }
            if (recovery) {
                COND_DESTROY(&sync.buf_mgmt.buf_ready);
                MUTEX_DESTROY(&worker.request_lock);
            }
            MUTEX_DESTROY(&sync.buf_mgmt.lock);
            MUTEX_DESTROY(&sync.lock);
            MUTEX_DESTROY(&worker.state_lock);
        }
        alarm(0);
        pthread_cond_destroy(&stream.stream_started);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--submit-idle") == 0) {
        const struct backend_fns submit_fns = {
            .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = { .submit_stream_buffer = submit_board };
        dev.backend = &submit_fns;
        dev.board = &board;
        COND_INIT(&stream.stream_started);
        stream.state = STREAM_IDLE;
        puts("Submitting before stream startup with the nonblocking API");
        fflush(stdout);
        alarm(2);
        const int result = bladerf_submit_stream_buffer_nb(&stream, samples);
        alarm(0);
        const bool passed = result == BLADERF_ERR_WOULD_BLOCK &&
            submissions == 0;
        printf("submit-idle result=%d submissions=%u\n", result, submissions);
        pthread_cond_destroy(&stream.stream_started);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return !passed;
    }
    if (argc == 2 && strcmp(argv[1], "--submit-retry") == 0) {
        const struct backend_fns submit_fns = {
            .stream = stream_backend, .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = { .submit_stream_buffer = submit_board };
        dev.backend = &submit_fns;
        dev.board = &board;
        COND_INIT(&stream.stream_started);
        stream.state = STREAM_IDLE;
        submit_stop = submit_retry = true;
        producer_count = 3;
        struct submit_producer producers[3];
        pthread_t threads[3];
        alarm(10);
        const int errors[] = { LIBUSB_ERROR_IO, LIBUSB_ERROR_NO_DEVICE };
        const int expected[] = { BLADERF_ERR_IO, BLADERF_ERR_NODEV };
        for (unsigned int reason = 0; reason < ARRAY_SIZE(errors); ++reason) {
            submit_error = errors[reason];
            stream.state = STREAM_IDLE;
            submissions = producer_ready = producer_done = startup_waiters = 0;
            memset(producers, 0, sizeof(producers));
            for (unsigned int i = 0; i < producer_count; ++i) {
                producers[i].stream = &stream;
                pthread_create(&threads[i], NULL, submit_buffers, &producers[i]);
            }
            const int result = async_run_stream(&stream, BLADERF_TX_X1);
            unsigned int successful = 0, failed = 0;
            for (unsigned int i = 0; i < producer_count; ++i) {
                pthread_join(threads[i], NULL);
                successful += producers[i].status == 0;
                failed += producers[i].status == expected[reason];
                printf("retry reason=%u producer=%u status=%d\n", reason, i,
                       producers[i].status);
            }
            unsigned int expected_successful = reason == 0;
            const bool passed = result == 0 &&
                successful == expected_successful &&
                failed == producer_count - expected_successful &&
                submissions == producer_count && stream.state == STREAM_DONE &&
                data.num_avail == data.num_transfers;
            printf("retry reason=%u result=%d submissions=%u available=%zu "
                   "state=%d\n", reason, result, submissions, data.num_avail,
                   stream.state);
            failures += !passed;
        }
        pthread_cond_destroy(&stream.stream_started);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--submit-stop") == 0 ||
                      strcmp(argv[1], "--submit-multiple") == 0 ||
                      strcmp(argv[1], "--submit-before-stop") == 0)) {
        const bool before_start = strcmp(argv[1], "--submit-before-stop") == 0;
        if (strcmp(argv[1], "--submit-multiple") == 0 || before_start) {
            producer_count = 2;
        }
        const struct backend_fns submit_fns = {
            .stream = stream_backend, .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = { .submit_stream_buffer = submit_board };
        alarm(10);
        dev.backend = &submit_fns;
        dev.board = &board;
        COND_INIT(&stream.stream_started);
        stream.state = STREAM_IDLE;
        submit_stop = true;
        const enum libusb_transfer_status reasons[] = {
            LIBUSB_TRANSFER_CANCELLED, LIBUSB_TRANSFER_NO_DEVICE,
            LIBUSB_TRANSFER_TIMED_OUT, LIBUSB_TRANSFER_ERROR,
        };
        const int errors[] = {
            0, BLADERF_ERR_NODEV, BLADERF_ERR_TIMEOUT, BLADERF_ERR_IO,
        };
        unsigned int reason_count = ARRAY_SIZE(reasons);
        unsigned int expected_submissions = 1;
        if (before_start) {
            reason_count = 1;
            expected_submissions = 0;
        }
        for (unsigned int i = 0; i < reason_count; ++i) {
            retirement = reasons[i];
            stream.state = STREAM_IDLE;
            stream.error_code = 0;
            producer_ready = producer_done = startup_waiters = 0;
            submissions = 0;
            struct submit_producer producers[2];
            pthread_t threads[2];
            memset(producers, 0, sizeof(producers));
            for (unsigned int j = 0; j < producer_count; ++j) {
                producers[j].stream = &stream;
                pthread_create(&threads[j], NULL, submit_buffers, &producers[j]);
            }
            if (producer_count == 2) {
                pthread_mutex_lock(&submit_gate);
                while (startup_waiters < producer_count) {
                    pthread_cond_wait(&submit_changed, &submit_gate);
                }
                pthread_mutex_unlock(&submit_gate);
            }
            int result;
            if (before_start) {
                result = bladerf_submit_stream_buffer(
                    &stream, BLADERF_STREAM_SHUTDOWN, 0);
            } else {
                result = async_run_stream(&stream, BLADERF_TX_X1);
            }
            for (unsigned int j = 0; j < producer_count; ++j) {
                pthread_join(threads[j], NULL);
            }
            int expected = errors[i];
            if (expected == 0) {
                expected = BLADERF_ERR_UNEXPECTED;
            }
            bool passed = result == errors[i] &&
                          submissions == expected_submissions &&
                          data.num_avail == 1;
            for (unsigned int j = 0; j < producer_count; ++j) {
                passed = passed && producers[j].status == expected;
                printf("reason=%u producer=%u result=%d status=%d "
                       "submissions=%u available=%zu state=%d\n", i, j,
                       result, producers[j].status, submissions,
                       data.num_avail, stream.state);
            }
            if (!passed) {
                ++failures;
            }
            if (data.num_avail == 0) {
                pending->status = LIBUSB_TRANSFER_CANCELLED;
                pending->callback(pending);
            }
        }
        pthread_cond_destroy(&stream.stream_started);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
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
                if (!passed) {
                ++failures;
            }
            }
        }
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--rx-startup-progress") == 0 ||
                      strcmp(argv[1], "--rx-startup-progress-release") == 0 ||
                      strcmp(argv[1], "--rx-duplex-stop") == 0 ||
                      strcmp(argv[1], "--rx-cancel-timeout") == 0)) {
        sync_buffer_status buffers[] = {
            SYNC_BUFFER_IN_FLIGHT, SYNC_BUFFER_IN_FLIGHT,
            SYNC_BUFFER_EMPTY, SYNC_BUFFER_EMPTY,
        };
        size_t lengths[4] = {0};
        uint32_t sequences[4];
        struct sync_worker worker = {
            .stream = &stream, .state = SYNC_WORKER_STATE_RUNNING,
        };
        struct bladerf_sync sync = {
            .worker = &worker, .initialized = true,
            .state = SYNC_STATE_WAIT_FOR_BUFFER,
            .stream_config = {
                .layout = BLADERF_RX_X1, .format = BLADERF_FORMAT_SC16_Q11,
                .samples_per_buffer = 1024, .num_xfers = 2,
                .bytes_per_sample = 4,
            },
            .meta = {.samples_per_ts = 1},
            .buf_mgmt = {
                .buffers = startup_buffers, .status = buffers,
                .actual_lengths = lengths, .buffer_seq = sequences,
                .num_buffers = 4, .prod_i = 2,
            },
        };
        MUTEX_INIT(&worker.request_lock);
        MUTEX_INIT(&worker.state_lock);
        MUTEX_INIT(&sync.lock);
        MUTEX_INIT(&sync.buf_mgmt.lock);
        COND_INIT(&sync.buf_mgmt.buf_ready);
        sync_reset_sequence_tracking(&sync.buf_mgmt, 2);
        startup_progress = true;
        cancel_timeout   = strcmp(argv[1], "--rx-cancel-timeout") == 0;
        duplex_stop =
            cancel_timeout || strcmp(argv[1], "--rx-duplex-stop") == 0;
        startup_owner_hold = strcmp(argv[1], "--rx-startup-progress-release") != 0;
        startup_samples[0][0] = 0x123;
        startup_samples[0][1] = 0x456;
        stream.layout = BLADERF_RX_X1;
        stream.state = STREAM_RUNNING;
        stream.buffers = startup_buffers;
        stream.cb = rx_callback;
        stream.user_data = &sync;
        data.num_transfers = data.num_avail = 2;
        pthread_t owner, receiver;
        struct submit_producer producer = {.stream = &stream};
        alarm(5);
        assert(pthread_create(&owner, NULL, finish_stream, &event_lock) == 0);
        pthread_mutex_lock(&startup_gate);
        while (!startup_owner_ready) {
            pthread_cond_wait(&startup_changed, &startup_gate);
        }
        pthread_mutex_unlock(&startup_gate);
        assert(pthread_create(&receiver, NULL, submit_buffers, &producer) == 0);
        pthread_mutex_lock(&startup_gate);
        while (!startup_completion_ready) {
            pthread_cond_wait(&startup_changed, &startup_gate);
        }
        pthread_mutex_unlock(&startup_gate);
        int16_t received[] = {0, 0};
        struct timespec before, after;
        clock_gettime(CLOCK_MONOTONIC, &before);
        const int result = sync_rx(&sync, received, 1, NULL, 100);
        clock_gettime(CLOCK_MONOTONIC, &after);
        const double elapsed_ms = (after.tv_sec - before.tv_sec) * 1000.0 +
                                  (after.tv_nsec - before.tv_nsec) / 1000000.0;
        const bool delivered = result == 0 && received[0] == 0x123 &&
                               received[1] == 0x456 && elapsed_ms < 500;
        MUTEX_LOCK(&worker.request_lock);
        worker.requests = SYNC_WORKER_STOP;
        MUTEX_UNLOCK(&worker.request_lock);
        if (duplex_stop) {
            MUTEX_LOCK(&stream.lock);
            lusb_submit_stream_buffer(NULL, &stream, BLADERF_STREAM_SHUTDOWN,
                                      NULL, 0, false);
            MUTEX_UNLOCK(&stream.lock);
        }
        pthread_mutex_lock(&startup_gate);
        startup_consumer_done = true;
        pthread_cond_broadcast(&startup_changed);
        pthread_mutex_unlock(&startup_gate);
        assert(pthread_join(owner, NULL) == 0);
        assert(pthread_join(receiver, NULL) == 0);
        const bool retired = producer.status == 0 && stream.error_code == 0 &&
            stream.state == STREAM_DONE && data.num_avail == 2;
        const bool passed = delivered && retired &&
                            (!duplex_stop || stopped_while_held);
        printf("RX progress held=%d status=%d payload=%x,%x elapsed_ms=%.2f "
               "retired=%d passed=%d\n", startup_owner_hold, result,
               received[0], received[1], elapsed_ms, retired,
               passed);
        COND_DESTROY(&sync.buf_mgmt.buf_ready);
        MUTEX_DESTROY(&sync.buf_mgmt.lock);
        MUTEX_DESTROY(&sync.lock);
        MUTEX_DESTROY(&worker.state_lock);
        MUTEX_DESTROY(&worker.request_lock);
        COND_DESTROY(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        alarm(0);
        if (duplex_stop) {
            printf("RX stopped while TX retained event ownership: %d\n",
                   stopped_while_held);
        }
        return !passed;
    }
    if (argc == 2 && strcmp(argv[1], "--rx-startup-sync") == 0) {
        sync_buffer_status buffers[] = {
            SYNC_BUFFER_IN_FLIGHT, SYNC_BUFFER_IN_FLIGHT,
            SYNC_BUFFER_EMPTY, SYNC_BUFFER_EMPTY,
        };
        size_t lengths[4] = {0};
        uint32_t sequences[4];
        struct sync_worker worker = { .stream = NULL };
        struct bladerf_sync sync = {
            .worker = &worker,
            .stream_config = {.layout = BLADERF_RX_X1, .num_xfers = 2},
            .buf_mgmt = {
                .buffers = startup_buffers, .status = buffers,
                .actual_lengths = lengths, .buffer_seq = sequences,
                .num_buffers = 4, .prod_i = 2,
            },
        };
        MUTEX_INIT(&worker.request_lock);
        MUTEX_INIT(&sync.buf_mgmt.lock);
        COND_INIT(&sync.buf_mgmt.buf_ready);
        sync_reset_sequence_tracking(&sync.buf_mgmt, 2);
        startup_completion = startup_event_completion = startup_sync = true;
        stream.layout = BLADERF_RX_X1;
        stream.state = STREAM_RUNNING;
        stream.buffers = startup_buffers;
        stream.cb = rx_callback;
        stream.user_data = &sync;
        data.num_transfers = data.num_avail = 2;
        const int result = lusb_stream(&backend, &stream, BLADERF_RX_X1);
        const bool passed = result == 0 && stream.error_code == 0 &&
            stream.state == STREAM_DONE && data.num_avail == 2 &&
            buffers[0] == SYNC_BUFFER_FULL && buffers[1] == SYNC_BUFFER_FULL &&
            lengths[0] == 1024 && lengths[1] == 1024 &&
            sync.buf_mgmt.expected_seq == 2 && sync.buf_mgmt.reorder_len == 0 &&
            !sync.buf_mgmt.overrun_pending;
        printf("RX startup status=%d ready=%d,%d expected=%u held=%zu "
               "overrun=%d submissions=%u\n", result, buffers[0], buffers[1],
               sync.buf_mgmt.expected_seq, sync.buf_mgmt.reorder_len,
               sync.buf_mgmt.overrun_pending, submissions);
        COND_DESTROY(&sync.buf_mgmt.buf_ready);
        MUTEX_DESTROY(&sync.buf_mgmt.lock);
        MUTEX_DESTROY(&worker.request_lock);
        COND_DESTROY(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return !passed;
    }
    if (argc == 2 && (strcmp(argv[1], "--rx-startup") == 0 ||
                      strcmp(argv[1], "--rx-startup-handoff") == 0 ||
                      strcmp(argv[1], "--rx-startup-retry") == 0 ||
                      strncmp(argv[1], "--rx-startup-pending-", 21) == 0 ||
                      strcmp(argv[1], "--rx-startup-error") == 0)) {
        startup_terminal = strncmp(argv[1], "--rx-startup-pending-", 21) == 0;
        startup_terminal_status = LIBUSB_TRANSFER_CANCELLED;
        int terminal_status = 0;
        if (strcmp(argv[1], "--rx-startup-pending-nodev") == 0) {
            startup_terminal_status = LIBUSB_TRANSFER_NO_DEVICE;
            terminal_status = BLADERF_ERR_NODEV;
        } else if (strcmp(argv[1], "--rx-startup-pending-io") == 0) {
            startup_terminal_status = LIBUSB_TRANSFER_ERROR;
            terminal_status = BLADERF_ERR_IO;
        } else if (strcmp(argv[1], "--rx-startup-pending-timeout") == 0) {
            startup_terminal_status = LIBUSB_TRANSFER_TIMED_OUT;
            terminal_status = BLADERF_ERR_TIMEOUT;
        }
        startup_completion = true;
        startup_event_completion = startup_terminal ||
            strcmp(argv[1], "--rx-startup-handoff") == 0;
        retry_pending_rx = strcmp(argv[1], "--rx-startup-retry") == 0;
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
        if (strcmp(argv[1], "--rx-startup-handoff") == 0) {
            passed = passed && startup_callbacks == 2 &&
                     startup_callback_order[0] == 0 &&
                     startup_callback_order[1] == 1;
        }
        if (fail_first_submission) {
            passed = result == BLADERF_ERR_IO &&
                     stream.error_code == BLADERF_ERR_IO &&
                     stream.state == STREAM_DONE && data.num_avail == 2 &&
                     submissions == 1 && waits == 0;
        }
        if (startup_terminal) {
            passed = result == 0 && stream.error_code == terminal_status &&
                     stream.state == STREAM_DONE && data.num_avail == 2 &&
                     startup_callbacks == 0 && submissions == 2;
            printf("RX pending terminal=%d error=%d expected=%d callbacks=%u "
                   "submissions=%u retired=%d passed=%d\n",
                   startup_terminal_status, stream.error_code, terminal_status,
                   startup_callbacks, submissions,
                   stream.state == STREAM_DONE && data.num_avail == 2, passed);
        }
        printf("status=%d submissions=%u order=%u,%u,%u callbacks=%u,%u\n",
               result, submissions, startup_order[0], startup_order[1],
               startup_order[2], startup_callback_order[0],
               startup_callback_order[1]);
        pthread_cond_destroy(&stream.can_submit_buffer);
        MUTEX_DESTROY(&stream.lock);
        return !passed;
    }
    if (argc == 2 && strcmp(argv[1], "--tx-reconfigure") == 0) {
        const struct backend_fns functions = {
            .init_stream = init_backend, .deinit_stream = deinit_backend,
            .stream = stream_backend, .submit_stream_buffer = submit_backend,
        };
        const struct board_fns board = {
            .get_fw_version = firmware_version, .get_capabilities = capabilities,
        };
        dev.backend = &functions;
        dev.board = &board;
        for (unsigned int delivered = 0; delivered <= 1; ++delivered) {
            struct bladerf_sync sync = { .initialized = false };
            const bladerf_format format = BLADERF_FORMAT_SC16_Q11_META;
            assert(sync_init(&sync, &dev, BLADERF_TX_X1, format, 4, 2048,
                             USB_MSG_SIZE_SS, 1, 0) == 0);
            struct bladerf_stream *tx = sync.worker->stream;
            uint8_t *buffer = sync.buf_mgmt.buffers[0];
            size_t length = USB_MSG_SIZE_SS;
            metadata_set(buffer, 1000000, 0);
            sync.buf_mgmt.status[0] = SYNC_BUFFER_IN_FLIGHT;
            MUTEX_LOCK(&tx->lock);
            tx->layout = BLADERF_TX_X1;
            tx->state = STREAM_RUNNING;
            assert(submit_backend(tx, buffer, &length, 0, false) == 0);
            tx->retiring = true;
            assert(submit_backend(tx, BLADERF_STREAM_SHUTDOWN, NULL, 0, false) == 0);
            MUTEX_UNLOCK(&tx->lock);
            pending->status = delivered ? LIBUSB_TRANSFER_COMPLETED
                                        : LIBUSB_TRANSFER_CANCELLED;
            pending->actual_length = delivered ? pending->length : 0;
            lusb_stream_cb(pending);
            assert(tx->state == STREAM_DONE);
            assert(sync_init(&sync, &dev, BLADERF_TX_X1, format, 4, 2048,
                             USB_MSG_SIZE_SS, 1, 0) == 0);
            const uint64_t expected = delivered ? 1002044 : 0;
            printf("Late TX delivered=%u restart=%llu expected=%llu\n",
                   delivered, (unsigned long long)sync.meta.curr_timestamp,
                   (unsigned long long)expected);
            failures += sync.meta.curr_timestamp != expected;
            assert(sync_deinit(&sync) == 0);
        }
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
