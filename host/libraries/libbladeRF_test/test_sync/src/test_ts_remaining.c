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

#include <unistd.h>
#include "thread.h"

static int buffer_wait(COND *condition, MUTEX *lock, unsigned int timeout_ms);
#undef COND_TIMED_WAIT
#undef COND_WAIT
#define COND_TIMED_WAIT(c, m, t) buffer_wait(c, m, t)
#define COND_WAIT(c, m) buffer_wait(c, m, 0)
#include "streaming/sync.c"
#include "streaming/sync_worker.c"

static struct bladerf_sync *reorder_sync;
static unsigned int reorder_runs;
static bool reorder_shutdown;
static bool worker_release;
static bool reorder_partial;
static struct bladerf_sync *disconnect_sync;
static unsigned int disconnect_runs;
static unsigned int unexpected_submissions;
static struct bladerf_sync *startup_sync;
static int startup_error;
static unsigned int startup_runs;
static bool startup_observed;
static bool startup_released;

static void *startup_worker(void *argument)
{
    struct bladerf_sync *sync = argument;
    MUTEX_LOCK(&sync->worker->request_lock);
    while (!startup_released) {
        pthread_cond_wait(&sync->worker->requests_pending,
                           &sync->worker->request_lock);
    }
    MUTEX_UNLOCK(&sync->worker->request_lock);
    return sync_worker_task(sync);
}

struct deadline_wake {
    struct bladerf_sync *sync;
    unsigned int count;
    unsigned int delay_us;
    bool publish;
    bool stop;
    bool worker;
    bool startup;
};

static void *wake_deadline_buffer(void *argument)
{
    struct deadline_wake *wake = argument;
    struct buffer_mgmt *b = &wake->sync->buf_mgmt;
    MUTEX *lock = &b->lock;
    COND *condition = &b->buf_ready;
    if (wake->worker) {
        lock = &wake->sync->worker->state_lock;
        condition = &wake->sync->worker->state_changed;
    }
    for (unsigned int i = 0; i < wake->count; ++i) {
        usleep(wake->delay_us);
        MUTEX_LOCK(lock);
        if (wake->stop) {
            MUTEX_UNLOCK(lock);
            break;
        }
        if (wake->worker && wake->publish && i + 1 == wake->count) {
            wake->sync->worker->state = SYNC_WORKER_STATE_RUNNING;
            if (!wake->startup &&
                wake->sync->stream_config.layout == BLADERF_TX_X1) {
                wake->sync->worker->state = SYNC_WORKER_STATE_STOPPED;
            }
        }
        if (wake->worker || !wake->publish) COND_SIGNAL(condition);
        MUTEX_UNLOCK(lock);
        if ((!wake->worker || wake->startup) && wake->publish) {
            struct bladerf_metadata meta = { .status = 0 };
            if (wake->sync->stream_config.layout == BLADERF_TX_X1) {
                tx_callback(NULL, NULL, &meta, b->buffers[i], 2048, wake->sync);
            } else {
                rx_callback(NULL, NULL, &meta, b->buffers[i], 2048, wake->sync);
            }
        }
    }
    return NULL;
}

static int buffer_wait(COND *condition, MUTEX *lock, unsigned int timeout_ms)
{
    if (startup_sync != NULL &&
        condition == &startup_sync->worker->state_changed) {
        MUTEX_UNLOCK(lock);
        MUTEX_LOCK(&startup_sync->worker->request_lock);
        startup_released = true;
        COND_SIGNAL(&startup_sync->worker->requests_pending);
        MUTEX_UNLOCK(&startup_sync->worker->request_lock);
        for (unsigned int wait = 0; wait < 1000; ++wait) {
            MUTEX_LOCK(lock);
            if (startup_sync->worker->state == SYNC_WORKER_STATE_IDLE &&
                startup_sync->worker->err_code != 0) {
                startup_observed = true;
                return 0;
            }
            MUTEX_UNLOCK(lock);
            usleep(1000);
        }
        MUTEX_LOCK(lock);
        return THREAD_TIMEOUT;
    }
    if (reorder_sync != NULL && condition == &reorder_sync->buf_mgmt.buf_ready) {
        MUTEX_LOCK(&reorder_sync->worker->request_lock);
        worker_release = true;
        COND_SIGNAL(&reorder_sync->worker->requests_pending);
        MUTEX_UNLOCK(&reorder_sync->worker->request_lock);
    }
    if (timeout_ms == 0) return pthread_cond_wait(condition, lock);
    return posix_cond_timedwait(condition, lock, timeout_ms);
}

int async_submit_stream_buffer(struct bladerf_stream *stream, void *buffer,
                               size_t *length, unsigned int timeout_ms,
                               bool nonblock, bool wait_for_start)
{
    (void)stream;
    (void)buffer;
    (void)length;
    (void)timeout_ms;
    (void)nonblock;
    (void)wait_for_start;
    ++unexpected_submissions;
    return BLADERF_ERR_UNEXPECTED;
}

int async_run_stream(struct bladerf_stream *stream, bladerf_channel_layout layout)
{
    struct bladerf_sync *sync = reorder_sync;
    (void)stream;
    (void)layout;
    if (startup_sync != NULL) {
        ++startup_runs;
        return startup_error;
    }
    if (disconnect_sync != NULL) {
        ++disconnect_runs;
        MUTEX_LOCK(&sync->worker->request_lock);
        while (!worker_release) {
            COND_WAIT(&sync->worker->requests_pending,
                       &sync->worker->request_lock);
        }
        MUTEX_UNLOCK(&sync->worker->request_lock);
        return BLADERF_ERR_NODEV;
    }
    ++reorder_runs;
    if (reorder_runs == 1) {
        MUTEX_LOCK(&sync->worker->request_lock);
        while (!worker_release &&
               !(sync->worker->requests & SYNC_WORKER_STOP)) {
            COND_WAIT(&sync->worker->requests_pending,
                       &sync->worker->request_lock);
        }
        MUTEX_UNLOCK(&sync->worker->request_lock);
        const unsigned int first = reorder_partial ? 1 : 0;
        void **buffers = sync->buf_mgmt.buffers;
        rx_callback(NULL, NULL, NULL, buffers[first + 1], 512, sync);
        reorder_shutdown = rx_callback(NULL, NULL, NULL,
            buffers[first], 512, sync) == BLADERF_STREAM_SHUTDOWN;
        if (reorder_shutdown) return 0;
    } else {
        uint8_t *buffer = sync->buf_mgmt.buffers[0];
        metadata_set(buffer, 2000, 0);
        buffer[METADATA_HEADER_SIZE] = 42;
        rx_callback(NULL, NULL, NULL, buffer, 512, sync);
    }
    MUTEX_LOCK(&sync->worker->request_lock);
    while (!(sync->worker->requests & SYNC_WORKER_STOP)) {
        COND_WAIT(&sync->worker->requests_pending,
                   &sync->worker->request_lock);
    }
    MUTEX_UNLOCK(&sync->worker->request_lock);
    return 0;
}

enum tx_tail { full_frame, split_frame, partial_frame, retimed_frame };

static bool tx_burst_tail(unsigned int channels, unsigned int bytes,
                          unsigned int spare, unsigned int user_zeros,
                          unsigned int messages, unsigned int sent,
                          enum tx_tail tail)
{
    const unsigned int ticks = samples_per_msg(USB_MSG_SIZE_SS, bytes) / channels;
    const unsigned int frames = messages * ticks - spare;
    const unsigned int frame_bytes = channels * bytes;
    uint8_t data[16 * USB_MSG_SIZE_SS];
    uint8_t storage[3][16 * USB_MSG_SIZE_SS];
    void *buffers[] = { storage[0], storage[1], storage[2] };
    sync_buffer_status states[] = {
        SYNC_BUFFER_EMPTY, SYNC_BUFFER_EMPTY, SYNC_BUFFER_EMPTY
    };
    struct bladerf_sync sync = { .initialized = true };
    struct bladerf_metadata meta = {
        .flags = BLADERF_META_FLAG_TX_BURST_START, .timestamp = 1000
    };
    const unsigned int queued = spare + user_zeros < 3 ? 2 : 1;
    const uint8_t zero[8] = { 0 };

    memset(storage, 0x55, sizeof(storage));
    memset(data, 0x36, sizeof(data));
    memset(data + (frames - user_zeros) * frame_bytes, 0,
           user_zeros * frame_bytes);
    /* One nonzero component on the final channel is enough to keep the DAC on. */
    memset(data + (frames - user_zeros - 1) * frame_bytes, 0, frame_bytes - 1);
    sync.state = SYNC_STATE_BUFFER_READY;
    sync.stream_config.layout = channels == 1 ? BLADERF_TX_X1 : BLADERF_TX_X2;
    sync.stream_config.format =
        bytes == 2 ? BLADERF_FORMAT_SC8_Q7_META : BLADERF_FORMAT_SC16_Q11_META;
    sync.stream_config.bytes_per_sample = bytes;
    sync.stream_config.samples_per_buffer = messages * USB_MSG_SIZE_SS / bytes;
    size_t lengths[3] = { messages * USB_MSG_SIZE_SS };
    sync.buf_mgmt.actual_lengths = lengths;
    sync.buf_mgmt.buffers = buffers;
    sync.buf_mgmt.status = states;
    sync.buf_mgmt.num_buffers = ARRAY_SIZE(buffers);
    sync.buf_mgmt.submitter = SYNC_TX_SUBMITTER_CALLBACK;
    sync.meta.msg_size = USB_MSG_SIZE_SS;
    sync.meta.msg_per_buf = messages;
    sync.meta.samples_per_msg = ticks * channels;
    sync.meta.samples_per_ts = channels;
    MUTEX_INIT(&sync.lock);
    MUTEX_INIT(&sync.buf_mgmt.lock);

    unsigned int first = (frames - 1) * channels;
    unsigned int last  = channels;
    if (tail == split_frame) {
        ++first;
        --last;
    } else if (tail == partial_frame) {
        --last;
    } else if (tail == retimed_frame) {
        --first;
        memset(data + first * bytes, 0, bytes);
    }
    int status = sync_tx(&sync, data, first, &meta, 100);
    meta.flags = BLADERF_META_FLAG_TX_BURST_END;
    if (tail == retimed_frame) {
        meta.flags |= BLADERF_META_FLAG_TX_UPDATE_TIMESTAMP;
        meta.timestamp += frames - 1;
        ++first;
    }
    if (status == 0) {
        status = sync_tx(&sync, data + first * bytes, last, &meta, 100);
    }
    bool passed = status == 0 && sync.buf_mgmt.prod_i == queued;
    if (sent && lengths[0] != sent * USB_MSG_SIZE_SS) {
        fprintf(stderr, "X%u %u-byte samples, wire bytes %zu, expected %u\n",
                channels, bytes, lengths[0], sent * USB_MSG_SIZE_SS);
        passed = false;
    }
    meta.flags = BLADERF_META_FLAG_TX_BURST_START;
    meta.timestamp = 1000 + queued * messages * ticks;
    if (passed) {
        --meta.timestamp;
        passed = sync_tx(&sync, data, channels, &meta, 100) == BLADERF_ERR_TIME_PAST;
        ++meta.timestamp;
    }
    if (passed) {
        passed = sync_tx(&sync, data, channels, &meta, 100) == 0 &&
                 metadata_get_timestamp(storage[queued]) == meta.timestamp &&
                 memcmp(storage[queued] + METADATA_HEADER_SIZE, data, frame_bytes) == 0;
    }
    for (unsigned int t = 0; passed && t < queued * messages * ticks; ++t) {
        unsigned int msg = t / ticks;
        unsigned int physical = msg % messages;
        if (sent && msg >= sent - 1) {
            if (msg != messages - 1) {
                continue;
            }
            physical = sent - 1;
        }
        uint8_t *header = storage[msg / messages] + physical * USB_MSG_SIZE_SS;
        uint8_t *frame = header + METADATA_HEADER_SIZE + (t % ticks) * frame_bytes;
        const uint8_t *expected = t < frames ? data + t * frame_bytes : zero;
        passed = metadata_get_timestamp(header) == 1000 + msg * ticks &&
                 memcmp(frame, expected, frame_bytes) == 0;
    }
    MUTEX_DESTROY(&sync.buf_mgmt.lock);
    MUTEX_DESTROY(&sync.lock);
    if (!passed) {
        fprintf(stderr, "X%u %u-byte samples, %u free frames, %u user zeros, tail %u: "
                "expected %u queued buffers, got %u (status %d)\n",
                channels, bytes, spare, user_zeros, tail, queued, sync.buf_mgmt.prod_i,
                status);
    }
    return passed;
}

static bool tx_sparse_timestamp(unsigned int channels, unsigned int bytes,
                                unsigned int msg_size, unsigned int messages,
                                unsigned int first_frames, bool backpressure)
{
    const unsigned int ticks = samples_per_msg(msg_size, bytes) / channels;
    const unsigned int frame_bytes = channels * bytes;
    const unsigned int buf_bytes = messages * msg_size;
    const uint64_t start = 123456;
    uint64_t target = start + UINT64_C(10000001);
    if (messages == 1) {
        target += UINT64_C(1) << 34;
    }
    uint8_t first[2 * USB_MSG_SIZE_SS];
    uint8_t storage[4][2 * USB_MSG_SIZE_SS];
    void *buffers[] = { storage[0], storage[1], storage[2], storage[3] };
    sync_buffer_status states[] = { SYNC_BUFFER_EMPTY, SYNC_BUFFER_EMPTY,
                                    SYNC_BUFFER_EMPTY, SYNC_BUFFER_EMPTY };
    struct sync_worker worker = { .state = SYNC_WORKER_STATE_RUNNING };
    struct bladerf_sync sync = { .initialized = true, .worker = &worker };
    struct bladerf_metadata meta = {
        .flags = BLADERF_META_FLAG_TX_BURST_START, .timestamp = start
    };
    const uint8_t pulse[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const uint8_t zero[8] = { 0 };

    const bool start_now = messages == 1 && first_frames == ticks - 3;
    if (start_now) {
        meta.flags |= BLADERF_META_FLAG_TX_NOW;
    }
    memset(first, 0x36, sizeof(first));
    memset(storage, 0x55, sizeof(storage));
    sync.state = SYNC_STATE_BUFFER_READY;
    sync.stream_config.layout = channels == 1 ? BLADERF_TX_X1 : BLADERF_TX_X2;
    sync.stream_config.format =
        bytes == 2 ? BLADERF_FORMAT_SC8_Q7_META : BLADERF_FORMAT_SC16_Q11_META;
    sync.stream_config.bytes_per_sample = bytes;
    sync.stream_config.samples_per_buffer = buf_bytes / bytes;
    size_t lengths[4] = { 0 };
    sync.buf_mgmt.actual_lengths = lengths;
    sync.buf_mgmt.buffers = buffers;
    sync.buf_mgmt.status = states;
    sync.buf_mgmt.num_buffers = ARRAY_SIZE(buffers);
    sync.buf_mgmt.submitter = SYNC_TX_SUBMITTER_CALLBACK;
    sync.meta.msg_size = msg_size;
    sync.meta.msg_per_buf = messages;
    sync.meta.samples_per_msg = ticks * channels;
    sync.meta.samples_per_ts = channels;
    MUTEX_INIT(&sync.lock);
    MUTEX_INIT(&worker.state_lock);
    MUTEX_INIT(&sync.buf_mgmt.lock);
    COND_INIT(&sync.buf_mgmt.buf_ready);

    int status = sync_tx(&sync, first, first_frames * channels, &meta, 20);
    meta.flags = BLADERF_META_FLAG_TX_UPDATE_TIMESTAMP |
                 BLADERF_META_FLAG_TX_BURST_END;
    meta.timestamp = target;
    if (backpressure && status == 0) {
        states[1] = SYNC_BUFFER_IN_FLIGHT;
        meta.timestamp += UINT64_C(1) << 34;
        status = sync_tx(&sync, pulse, channels, &meta, 20);
        meta.timestamp = target;
        states[1] = SYNC_BUFFER_EMPTY;
        if (status == BLADERF_ERR_TIMEOUT) {
            status = 0;
        } else {
            status = BLADERF_ERR_UNEXPECTED;
        }
    }
    if (status == 0) {
        status = sync_tx(&sync, pulse, channels, &meta, 20);
    }
    bool passed = status == 0;
    unsigned int buffers_queued = 0, jumps = 0, pulses = 0, trailing_zeros = 0;
    uint64_t next = start;
    while (buffers_queued < ARRAY_SIZE(buffers) &&
           states[buffers_queued] == SYNC_BUFFER_FULL) {
        for (unsigned int m = 0; m < messages; ++m) {
            uint8_t *header = storage[buffers_queued] + m * msg_size;
            uint64_t ts = metadata_get_timestamp(header);
            if (start_now && jumps == 0 && ts == 0) {
                ts = next;
            }
            if (ts != next) {
                ++jumps;
                passed &= m == 0 && trailing_zeros >= 3 && ts > next &&
                          ts <= target - ticks;
            }
            for (unsigned int t = 0; t < ticks; ++t, ++ts) {
                const uint8_t *expected = zero;
                if (ts < start + first_frames) {
                    expected = first;
                }
                if (ts == target) {
                    expected = pulse;
                    ++pulses;
                }
                trailing_zeros = expected == zero ? trailing_zeros + 1 : 0;
                passed &= memcmp(header + METADATA_HEADER_SIZE + t * frame_bytes,
                                 expected, frame_bytes) == 0;
            }
            next = ts;
        }
        ++buffers_queued;
    }
    passed &= jumps == 1 && pulses == 1 && trailing_zeros >= 3;
    if (!passed) {
        fprintf(stderr, "Sparse TX X%u %u-byte samples, %u x %u-byte messages,"
                " %u first frames, backpressure %u: status %d, buffers %u,"
                " jumps %u, pulses %u\n", channels, bytes, messages, msg_size,
                first_frames, backpressure, status, buffers_queued, jumps, pulses);
    }
    COND_DESTROY(&sync.buf_mgmt.buf_ready);
    MUTEX_DESTROY(&sync.buf_mgmt.lock);
    MUTEX_DESTROY(&worker.state_lock);
    MUTEX_DESTROY(&sync.lock);
    return passed;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--tx-sparse-timestamp") == 0) {
        const unsigned int sizes[] = { USB_MSG_SIZE_HS_LEGACY, USB_MSG_SIZE_SS_LEGACY,
                                       USB_MSG_SIZE_HS, USB_MSG_SIZE_SS };
        bool passed = true;
        for (unsigned int channels = 1; channels <= 2; ++channels) {
            for (unsigned int bytes = 2; bytes <= 4; bytes += 2) {
                for (size_t i = 0; i < ARRAY_SIZE(sizes); ++i) {
                    unsigned int ticks = samples_per_msg(sizes[i], bytes) / channels;
                    passed &= tx_sparse_timestamp(channels, bytes, sizes[i], 2, 1, true);
                    for (unsigned int spare = 0; spare <= 3; ++spare) {
                        passed &= tx_sparse_timestamp(channels, bytes, sizes[i],
                                                      1, ticks - spare, false);
                    }
                }
            }
        }
        return !passed;
    }
    if (argc == 2 && strcmp(argv[1], "--tx-burst-budget") == 0) {
        bool passed = true;
        for (unsigned int channels = 1; channels <= 2; ++channels) {
            for (unsigned int bytes = 2; bytes <= 4; bytes += 2) {
                const unsigned int ticks =
                    samples_per_msg(USB_MSG_SIZE_SS, bytes) / channels;
                const unsigned int frames = 4098;
                const unsigned int payload = (frames + ticks - 1) / ticks;
                passed &= tx_burst_tail(channels, bytes, 16 * ticks - frames,
                                        2, 16, payload + 1, full_frame);
                passed &= tx_burst_tail(channels, bytes, 12 * ticks + 3,
                                        0, 16, 5, full_frame);
                passed &= tx_burst_tail(channels, bytes, 12 * ticks + 2,
                                        0, 16, 6, full_frame);
            }
        }
        return !passed;
    }
    if (argc == 2 && strcmp(argv[1], "--tx-burst-tail") == 0) {
        unsigned int failures = 0;
        for (unsigned int bytes = 2; bytes <= 4; bytes += 2) {
            failures += !tx_burst_tail(2, bytes, 3, 0, 1, 0, split_frame);
            failures += !tx_burst_tail(2, bytes, 3, 1, 1, 0, partial_frame);
            failures += !tx_burst_tail(2, bytes, 3, 0, 1, 0, retimed_frame);
        }
        for (unsigned int channels = 1; channels <= 2; ++channels) {
            for (unsigned int bytes = 2; bytes <= 4; bytes += 2) {
                for (unsigned int spare = 0; spare <= 4; ++spare) {
                    for (unsigned int zeros = 0; zeros <= 3; ++zeros) {
                        if (!tx_burst_tail(channels, bytes, spare, zeros,
                                           2, 0, full_frame)) {
                            ++failures;
                        }
                    }
                }
            }
        }
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--tx-timestamp-padding") == 0) {
        unsigned int failures = 0;
        for (unsigned int channels = 1; channels <= 2; ++channels) {
            for (unsigned int bytes = 2; bytes <= 4; bytes += 2) {
                const unsigned int slots =
                    samples_per_msg(USB_MSG_SIZE_SS, bytes);
                const unsigned int ticks  = slots / channels;
                const unsigned int gaps[] = { ticks - 1,     ticks,
                                              ticks + 1,     2 * ticks - 1,
                                              2 * ticks,     2 * ticks + 1,
                                              3 * ticks + 17 };
                for (size_t i = 0; i < ARRAY_SIZE(gaps); ++i) {
                    uint8_t storage[2][2 * USB_MSG_SIZE_SS];
                    void *buffers[]              = { storage[0], storage[1] };
                    sync_buffer_status states[]  = { SYNC_BUFFER_EMPTY,
                                                     SYNC_BUFFER_EMPTY };
                    struct bladerf_sync sync     = { .initialized = true };
                    struct bladerf_metadata meta = {
                        .flags     = BLADERF_META_FLAG_TX_BURST_START,
                        .timestamp = 1000,
                    };
                    const uint8_t pulse[8] = { 1, 1, 1, 1, 2, 2, 2, 2 };
                    const uint8_t zero[8]  = { 0 };

                    memset(storage, 0x55, sizeof(storage));
                    sync.state = SYNC_STATE_BUFFER_READY;
                    sync.stream_config.layout =
                        channels == 1 ? BLADERF_TX_X1 : BLADERF_TX_X2;
                    sync.stream_config.format =
                        bytes == 2 ? BLADERF_FORMAT_SC8_Q7_META
                                   : BLADERF_FORMAT_SC16_Q11_META;
                    sync.stream_config.bytes_per_sample = bytes;
                    sync.stream_config.samples_per_buffer =
                        sizeof(storage[0]) / bytes;
                    size_t lengths[ARRAY_SIZE(buffers)] = { 0 };
                    sync.buf_mgmt.actual_lengths = lengths;
                    sync.buf_mgmt.buffers     = buffers;
                    sync.buf_mgmt.status      = states;
                    sync.buf_mgmt.num_buffers = ARRAY_SIZE(buffers);
                    sync.buf_mgmt.submitter   = SYNC_TX_SUBMITTER_CALLBACK;
                    sync.meta.msg_size        = USB_MSG_SIZE_SS;
                    sync.meta.msg_per_buf     = 2;
                    sync.meta.samples_per_msg = slots;
                    sync.meta.samples_per_ts  = channels;
                    MUTEX_INIT(&sync.lock);
                    MUTEX_INIT(&sync.buf_mgmt.lock);
                    int status = sync_tx(&sync, pulse, channels, &meta, 100);
                    meta.flags = BLADERF_META_FLAG_TX_UPDATE_TIMESTAMP;
                    meta.timestamp += gaps[i];
                    if (status == 0) {
                        status = sync_tx(&sync, pulse, channels, &meta, 100);
                    }
                    MUTEX_DESTROY(&sync.buf_mgmt.lock);
                    MUTEX_DESTROY(&sync.lock);

                    bool passed = status == 0;
                    for (unsigned int t = 0; passed && t <= gaps[i]; ++t) {
                        unsigned int msg = t / ticks;
                        uint8_t *header =
                            storage[msg / 2] + (msg % 2) * USB_MSG_SIZE_SS;
                        uint8_t *frame = header + METADATA_HEADER_SIZE +
                                         (t % ticks) * channels * bytes;
                        const uint8_t *expected =
                            (t == 0 || t == gaps[i]) ? pulse : zero;
                        passed = metadata_get_timestamp(header) ==
                                     1000 + msg * ticks &&
                                 memcmp(frame, expected, channels * bytes) == 0;
                    }
                    if (!passed) {
                        fprintf(stderr,
                                "TX X%u %u-byte samples, gap %u: incorrect "
                                "frame or timestamp (status %d)\n",
                                channels, bytes, gaps[i], status);
                        ++failures;
                    }
                }
            }
        }
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--startup-error") == 0) {
        const int errors[] = {BLADERF_ERR_NODEV, BLADERF_ERR_IO,
                               BLADERF_ERR_MEM, BLADERF_ERR_UNEXPECTED};
        unsigned int failures = 0;
        alarm(10);
        for (unsigned int direction = 0; direction < 2; ++direction) {
            for (unsigned int i = 0; i < ARRAY_SIZE(errors); ++i) {
                struct bladerf_sync sync = { .dev = NULL };
                struct bladerf_stream stream = { .state = STREAM_IDLE };
                struct sync_worker worker = { .stream = &stream };
                uint8_t storage[2][8192] = { { 0 } };
                void *buffers[] = { storage[0], storage[1] };
                size_t lengths[] = { 2048, 2048 };
                sync_buffer_status states[] = {
                    SYNC_BUFFER_EMPTY, SYNC_BUFFER_EMPTY,
                };
                int16_t samples[2] = { 0 };
                MUTEX_INIT(&stream.lock);
                MUTEX_INIT(&sync.lock);
                MUTEX_INIT(&sync.buf_mgmt.lock);
                COND_INIT(&sync.buf_mgmt.buf_ready);
                MUTEX_INIT(&worker.state_lock);
                MUTEX_INIT(&worker.request_lock);
                COND_INIT(&worker.state_changed);
                COND_INIT(&worker.requests_pending);
                sync.initialized = true;
                sync.worker = &worker;
                sync.state = SYNC_STATE_START_WORKER;
                sync.stream_config.layout = BLADERF_RX_X1;
                if (direction == 1) sync.stream_config.layout = BLADERF_TX_X1;
                sync.stream_config.format = BLADERF_FORMAT_SC16_Q11;
                sync.stream_config.samples_per_buffer = 2048;
                sync.stream_config.bytes_per_sample = 4;
                sync.stream_config.num_xfers = 1;
                sync.meta.samples_per_ts = 1;
                sync.buf_mgmt.num_buffers = 2;
                sync.buf_mgmt.buffers = buffers;
                sync.buf_mgmt.actual_lengths = lengths;
                sync.buf_mgmt.status = states;
                worker.state = SYNC_WORKER_STATE_IDLE;
                startup_sync = &sync;
                startup_error = errors[i];
                startup_runs = 0;
                startup_observed = false;
                startup_released = false;
                if (THREAD_CREATE(&worker.thread, startup_worker, &sync) != 0) {
                    return 1;
                }
                int result;
                if (direction == 0) {
                    result = sync_rx(&sync, samples, 1, NULL, 100);
                } else {
                    result = sync_tx(&sync, samples, 1, NULL, 100);
                }
                sync_worker_submit_request(&worker, SYNC_WORKER_STOP);
                THREAD_JOIN(worker.thread, NULL);
                const bool passed = result == errors[i] && startup_observed &&
                                    startup_runs == 1 && worker.err_code == 0;
                printf("startup-error direction=%u error=%d result=%d "
                       "observed=%u runs=%u remaining_error=%d passed=%u\n",
                       direction, errors[i], result, startup_observed,
                       startup_runs, worker.err_code, passed);
                failures += !passed;
                pthread_cond_destroy(&worker.requests_pending);
                pthread_cond_destroy(&worker.state_changed);
                MUTEX_DESTROY(&worker.request_lock);
                MUTEX_DESTROY(&worker.state_lock);
                pthread_cond_destroy(&sync.buf_mgmt.buf_ready);
                MUTEX_DESTROY(&sync.buf_mgmt.lock);
                MUTEX_DESTROY(&sync.lock);
                MUTEX_DESTROY(&stream.lock);
            }
        }
        printf("startup-error cases=%zu failures=%u\n",
               2 * ARRAY_SIZE(errors), failures);
        return failures != 0 || unexpected_submissions != 0;
    }
    const bool empty_packets =
        argc == 2 && strcmp(argv[1], "--packet-empty-transfers") == 0;
    if (empty_packets || (argc == 2 && strcmp(argv[1], "--packet-bounds") == 0)) {
        const struct {
            unsigned int direction, length, capacity, received;
            bool rejected;
        } cases[] = {
            {0, 1, 1, 5, false},
            {0, 4, 4, 8, false},
            {0, 2044, 2044, 2048, false},
            {0, 2, 1, 6, true},
            {0, 1, 4, 3, true},
            {0, 4, 4, 7, true},
            {0, 2045, 2045, 2048, true},
            {0, 2044, 2048, 2048, false},
            {1, 1, 1, 0, false},
            {1, 2044, 2044, 0, false},
            {1, 2045, 2045, 0, true},
            {1, 2048, 2048, 0, true},
            {1, 2049, 2049, 0, true},
            {1, 65535, 65535, 0, false},
            {1, 65536, 65536, 0, true},
        };
        unsigned int failures = 0;
        for (unsigned int i = 0; i < ARRAY_SIZE(cases); ++i) {
            struct bladerf_sync sync = { .dev = NULL };
            struct sync_worker worker = { .stream = NULL };
            unsigned int buffer_size = 2048;
            if (cases[i].capacity > 2049) buffer_size = 131072;
            uint32_t *storage[] = {
                calloc(buffer_size + 16, sizeof(uint32_t)),
                calloc(buffer_size + 16, sizeof(uint32_t)),
            };
            uint32_t *samples = calloc(cases[i].capacity + 16, sizeof(uint32_t));
            if (storage[0] == NULL || storage[1] == NULL || samples == NULL) {
                free(storage[0]);
                free(storage[1]);
                free(samples);
                return 1;
            }
            void *buffers[] = { storage[0], storage[1] };
            size_t lengths[] = { cases[i].received, 0 };
            sync_buffer_status states[] = {
                SYNC_BUFFER_FULL, SYNC_BUFFER_EMPTY,
            };
            struct bladerf_metadata meta = { .actual_count = 99 };
            for (unsigned int word = 0; word < buffer_size + 16; ++word) {
                storage[0][word] = 42;
                storage[1][word] = 42;
            }
            for (unsigned int word = 0; word < cases[i].capacity + 16; ++word) {
                samples[word] = 0xdeadbeef;
                if (cases[i].direction == 1) samples[word] = 42;
            }
            storage[0][buffer_size] = 0xdeadbeef;
            metadata_set_packet((uint8_t *)storage[0], 1234, 0,
                                 cases[i].length, 0, 0);
            MUTEX_INIT(&sync.lock);
            MUTEX_INIT(&sync.buf_mgmt.lock);
            COND_INIT(&sync.buf_mgmt.buf_ready);
            MUTEX_INIT(&worker.state_lock);
            sync.initialized = true;
            sync.worker = &worker;
            sync.state = SYNC_STATE_WAIT_FOR_BUFFER;
            sync.stream_config.layout = BLADERF_RX_X1;
            if (cases[i].direction == 1) {
                sync.stream_config.layout = BLADERF_TX_X1;
                states[0] = SYNC_BUFFER_EMPTY;
            }
            sync.stream_config.format = BLADERF_FORMAT_PACKET_META;
            sync.stream_config.samples_per_buffer = buffer_size;
            sync.stream_config.bytes_per_sample = 4;
            sync.stream_config.num_xfers = 1;
            sync.meta.samples_per_ts = 1;
            sync.buf_mgmt.num_buffers = 2;
            sync.buf_mgmt.buffers = buffers;
            sync.buf_mgmt.actual_lengths = lengths;
            sync.buf_mgmt.status = states;
            sync.buf_mgmt.submitter = SYNC_TX_SUBMITTER_CALLBACK;
            worker.state = SYNC_WORKER_STATE_RUNNING;
            int result;
            bool passed;
            if (cases[i].direction == 0) {
                if (empty_packets) {
                    sync.buf_mgmt.cons_i = 1;
                    states[1] = SYNC_BUFFER_FULL;
                }
                result = sync_rx(&sync, samples, cases[i].capacity, &meta, 120);
                passed = result == 0 && meta.actual_count == cases[i].length;
                if (cases[i].rejected) {
                    passed = result < 0 && meta.actual_count == 0;
                }
                for (unsigned int word = 0; word < cases[i].capacity + 16;
                     ++word) {
                    uint32_t expected = 0xdeadbeef;
                    if (!cases[i].rejected && word < cases[i].length) {
                        expected = 42;
                    }
                    if (samples[word] != expected) passed = false;
                }
                if (passed && cases[i].rejected) {
                    const unsigned int next = sync.buf_mgmt.cons_i;
                    metadata_set_packet((uint8_t *)buffers[next], 4321,
                                         0, 1, 0, 0);
                    states[next] = SYNC_BUFFER_FULL;
                    lengths[next] = 5;
                    result = sync_rx(&sync, samples, 4, &meta, 120);
                    passed = result == 0 && meta.actual_count == 1 &&
                             samples[0] == 42;
                }
            } else {
                result = sync_tx(&sync, samples, cases[i].capacity, &meta, 120);
                passed = result == 0;
                if (cases[i].rejected) passed = result < 0;
                if (storage[0][buffer_size] != 0xdeadbeef) passed = false;
                if (!cases[i].rejected) {
                    passed &= metadata_get_packet_len((uint8_t *)buffers[0]) ==
                              cases[i].length;
                }
            }
            if (empty_packets && i == 0 && passed) {
                states[1] = SYNC_BUFFER_FULL;
                result = sync_rx(&sync, samples, 1, &meta, 120);
                passed = result == BLADERF_ERR_TIMEOUT && meta.actual_count == 0;
            }
            printf("packet-bounds case=%u direction=%u length=%u capacity=%u "
                   "received=%u rejected=%u result=%d passed=%u\n", i,
                   cases[i].direction, cases[i].length, cases[i].capacity,
                   cases[i].received, cases[i].rejected, result, passed);
            failures += !passed;
            MUTEX_DESTROY(&worker.state_lock);
            pthread_cond_destroy(&sync.buf_mgmt.buf_ready);
            MUTEX_DESTROY(&sync.buf_mgmt.lock);
            MUTEX_DESTROY(&sync.lock);
            free(storage[0]);
            free(storage[1]);
            free(samples);
        }
        printf("packet-bounds cases=%zu failures=%u\n",
               ARRAY_SIZE(cases), failures);
        return failures != 0 || unexpected_submissions != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--buffer-deadline") == 0 ||
                      strcmp(argv[1], "--worker-deadline") == 0 ||
                      strcmp(argv[1], "--startup-deadline") == 0)) {
        const bool state_wait = strcmp(argv[1], "--worker-deadline") == 0;
        const bool startup = strcmp(argv[1], "--startup-deadline") == 0;
        const struct {
            unsigned int timeout_ms, samples, wakes, delay_us;
            bool publish;
            int expected;
        } cases[] = {
            {120, 1, 20, 20000, false, BLADERF_ERR_TIMEOUT},
            {120, 1, 0, 0, false, BLADERF_ERR_TIMEOUT},
            {500, 1, 1, 80000, true, 0},
            {0, 1, 1, 80000, true, 0},
            {120, 2049, 2, 80000, true, BLADERF_ERR_TIMEOUT},
            {500, 2049, 2, 80000, true, 0},
        };
        unsigned int failures = 0;
        alarm(15);
        for (unsigned int direction = 0; direction < 2; ++direction) {
            for (unsigned int i = 0; i < ARRAY_SIZE(cases); ++i) {
                if (startup && i >= 4) continue;
                struct bladerf_sync sync = { .dev = NULL };
                struct sync_worker worker = { .stream = NULL };
                uint8_t storage[2][8192] = { { 0 } };
                void *buffers[] = { storage[0], storage[1] };
                size_t lengths[] = { 2048, 2048 };
                uint32_t sequence[2] = { 0 };
                sync_buffer_status states[] = {
                    SYNC_BUFFER_IN_FLIGHT, SYNC_BUFFER_IN_FLIGHT,
                };
                int16_t samples[4098] = { 0 };
                THREAD waker;
                struct timespec start, end;
                MUTEX *wake_lock = &sync.buf_mgmt.lock;
                struct deadline_wake wake = {
                    .sync = &sync, .count = cases[i].wakes,
                    .delay_us = cases[i].delay_us, .publish = cases[i].publish,
                    .worker = state_wait || startup, .startup = startup,
                };
                MUTEX_INIT(&sync.lock);
                MUTEX_INIT(&sync.buf_mgmt.lock);
                COND_INIT(&sync.buf_mgmt.buf_ready);
                MUTEX_INIT(&worker.state_lock);
                MUTEX_INIT(&worker.request_lock);
                COND_INIT(&worker.state_changed);
                COND_INIT(&worker.requests_pending);
                sync.initialized = true;
                sync.worker = &worker;
                sync.state = SYNC_STATE_WAIT_FOR_BUFFER;
                sync.stream_config.layout = BLADERF_RX_X1;
                if (direction == 1) sync.stream_config.layout = BLADERF_TX_X1;
                sync.stream_config.format = BLADERF_FORMAT_SC16_Q11;
                sync.stream_config.samples_per_buffer = 2048;
                sync.stream_config.bytes_per_sample = 4;
                sync.stream_config.num_xfers = 1;
                sync.meta.samples_per_ts = 1;
                sync.buf_mgmt.num_buffers = 2;
                sync.buf_mgmt.buffers = buffers;
                sync.buf_mgmt.actual_lengths = lengths;
                sync.buf_mgmt.buffer_seq = sequence;
                sync.buf_mgmt.submitter = SYNC_TX_SUBMITTER_CALLBACK;
                sync.buf_mgmt.status = states;
                states[1] = SYNC_BUFFER_FULL;
                sync.buf_mgmt.cons_i = 1;
                if (direction == 0) {
                    states[1] = SYNC_BUFFER_EMPTY;
                    sync.buf_mgmt.cons_i = 0;
                    sync.buf_mgmt.prod_i = 1;
                    sync.buf_mgmt.next_seq = 1;
                }
                worker.state = SYNC_WORKER_STATE_RUNNING;
                if (state_wait || startup) {
                    worker.state = SYNC_WORKER_STATE_IDLE;
                    wake_lock = &worker.state_lock;
                    if (!startup && direction == 1) {
                        worker.state = SYNC_WORKER_STATE_SHUTTING_DOWN;
                    }
                }
                if (startup) sync.state = SYNC_STATE_START_WORKER;
                unsigned int timeout_ms = cases[i].timeout_ms;
                double wait_limit_ms = 350;
                if (startup && timeout_ms == 120) {
                    timeout_ms = 30;
                    wait_limit_ms = 150;
                }
                if (THREAD_CREATE(&waker, wake_deadline_buffer, &wake) != 0) {
                    return 1;
                }
                clock_gettime(CLOCK_MONOTONIC, &start);
                int result;
                if (state_wait) {
                    sync_worker_state target = SYNC_WORKER_STATE_RUNNING;
                    if (direction == 1) target = SYNC_WORKER_STATE_STOPPED;
                    result = sync_worker_wait_for_state(&worker, target,
                                                        timeout_ms);
                } else if (direction == 0) {
                    result = sync_rx(&sync, samples, cases[i].samples, NULL,
                                     timeout_ms);
                } else {
                    result = sync_tx(&sync, samples, cases[i].samples, NULL,
                                     timeout_ms);
                }
                clock_gettime(CLOCK_MONOTONIC, &end);
                const double elapsed_ms = (end.tv_sec - start.tv_sec) * 1000.0 +
                    (end.tv_nsec - start.tv_nsec) / 1000000.0;
                MUTEX_LOCK(wake_lock);
                wake.stop = true;
                MUTEX_UNLOCK(wake_lock);
                THREAD_JOIN(waker, NULL);
                bool passed = result == cases[i].expected;
                if (cases[i].timeout_ms == 120 && elapsed_ms > wait_limit_ms) {
                    passed = false;
                }
                if (startup && direction == 1 && cases[i].wakes == 0) {
                    struct bladerf_metadata burst = {
                        .timestamp = 20000,
                        .flags = BLADERF_META_FLAG_TX_BURST_START |
                                 BLADERF_META_FLAG_TX_BURST_END,
                    };
                    sync.stream_config.format = BLADERF_FORMAT_SC16_Q11_META;
                    sync.meta.msg_size = sizeof(storage[0]);
                    sync.meta.msg_per_buf = 1;
                    sync.meta.samples_per_msg = 2044;
                    sync.meta.curr_timestamp = 10000;
                    states[0] = states[1] = SYNC_BUFFER_EMPTY;
                    sync.buf_mgmt.cons_i = 0;
                    const int first = sync_tx(&sync, samples, 1, &burst, 5);
                    passed &= first == BLADERF_ERR_TIMEOUT &&
                              states[0] == SYNC_BUFFER_EMPTY &&
                              states[1] == SYNC_BUFFER_EMPTY &&
                              sync.meta.curr_timestamp == 10000;
                    worker.state = SYNC_WORKER_STATE_RUNNING;
                    const int retry = sync_tx(&sync, samples, 1, &burst, 100);
                    printf("TX burst startup=%d retry=%d\n", first, retry);
                    passed &= retry == 0 && states[0] == SYNC_BUFFER_FULL &&
                              states[1] == SYNC_BUFFER_EMPTY &&
                              metadata_get_timestamp(storage[0]) ==
                                  burst.timestamp;
                }
                printf("%s direction=%u case=%u timeout=%u "
                       "result=%d elapsed_ms=%.2f passed=%u\n", argv[1], direction, i,
                       timeout_ms, result, elapsed_ms, passed);
                failures += !passed;
                MUTEX_DESTROY(&worker.request_lock);
                pthread_cond_destroy(&worker.requests_pending);
                pthread_cond_destroy(&worker.state_changed);
                MUTEX_DESTROY(&worker.state_lock);
                pthread_cond_destroy(&sync.buf_mgmt.buf_ready);
                MUTEX_DESTROY(&sync.buf_mgmt.lock);
                MUTEX_DESTROY(&sync.lock);
            }
        }
        unsigned int count = 2 * ARRAY_SIZE(cases);
        if (startup) count = 8;
        printf("%s cases=%u failures=%u\n", argv[1], count, failures);
        return failures != 0 || unexpected_submissions != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--packed") == 0) {
        const int16_t iq[] = { 0, 0, 1, -1, -2048, 2047, 0x123, -0x234 };
        const uint8_t wire[] = { 0, 0, 0, 1, 0xf0, 0xff,
                                 0, 0xf8, 0x7f, 0x23, 0xc1, 0xdc };
        const unsigned int sizes[] = { 1, 2, 3, 7, 17, 31 };
        unsigned int failures = 0;
        unsigned int cases = 0;
        for (unsigned int direction = 0; direction < 2; ++direction) {
            for (unsigned int channels = 1; channels <= 2; ++channels) {
                for (size_t size = 0; size < ARRAY_SIZE(sizes); ++size) {
                    uint8_t storage[2][24576];
                    void *buffers[] = { storage[0], storage[1] };
                    sync_buffer_status states[] = {
                        SYNC_BUFFER_PARTIAL, SYNC_BUFFER_IN_FLIGHT,
                    };
                    struct sync_worker worker = {
                        .state = SYNC_WORKER_STATE_RUNNING,
                    };
                    struct bladerf_sync sync = {
                        .initialized = true,
                        .state = SYNC_STATE_USING_BUFFER,
                        .worker = &worker,
                        .stream_config = {
                            .format = BLADERF_FORMAT_SC16_Q11_PACKED,
                            .layout = BLADERF_RX_X1,
                            .samples_per_buffer = 8192,
                            .num_xfers = 1,
                            .bytes_per_sample = 3,
                        },
                        .meta = { .samples_per_ts = channels },
                    };
                    if (channels == 2) {
                        sync.stream_config.layout = BLADERF_RX_X2;
                    }
                    if (direction == 1) {
                        sync.stream_config.layout = BLADERF_TX_X1;
                        if (channels == 2) {
                            sync.stream_config.layout = BLADERF_TX_X2;
                        }
                        memset(storage, 0x5a, sizeof(storage));
                        states[1] = SYNC_BUFFER_EMPTY;
                    } else {
                        for (size_t i = 0; i < sizeof(storage[0]); ++i) {
                            storage[0][i] = wire[i % sizeof(wire)];
                        }
                        sync.buf_mgmt.prod_i = 1;
                    }
                    size_t lengths[ARRAY_SIZE(buffers)] = { 0 };
                    sync.buf_mgmt.actual_lengths = lengths;
                    sync.buf_mgmt.buffers = buffers;
                    sync.buf_mgmt.num_buffers = ARRAY_SIZE(buffers);
                    sync.buf_mgmt.status = states;
                    MUTEX_INIT(&sync.lock);
                    MUTEX_INIT(&sync.buf_mgmt.lock);
                    for (unsigned int part = 0; part < 2; ++part) {
                        const unsigned int count =
                            (sizes[size] + part) * channels;
                        const unsigned int offset = sync.buf_mgmt.partial_off;
                        int16_t samples[2 * 66 + 4];
                        int status;
                        bool passed = true;
                        for (size_t i = 0; i < ARRAY_SIZE(samples); ++i) {
                            samples[i] = 0x5555;
                        }
                        if (direction == 0) {
                            status = sync_rx(&sync, samples + 2, count,
                                             NULL, 1000);
                            for (size_t i = 0; i < 2 * count; ++i) {
                                passed &= samples[i + 2] ==
                                    iq[(2 * offset + i) % ARRAY_SIZE(iq)];
                            }
                            passed &= samples[2 * count + 2] == 0x5555 &&
                                      samples[2 * count + 3] == 0x5555;
                        } else {
                            for (size_t i = 0; i < 2 * count; ++i) {
                                samples[i + 2] = iq[i % ARRAY_SIZE(iq)];
                            }
                            status = sync_tx(&sync, samples + 2, count,
                                             NULL, 1000);
                            for (size_t i = 0; i < 3 * count; ++i) {
                                passed &= storage[0][3 * offset + i] ==
                                          wire[i % sizeof(wire)];
                            }
                            passed &= storage[0][3 * (offset + count)] == 0x5a;
                        }
                        passed &= status == 0 && samples[0] == 0x5555 &&
                                  samples[1] == 0x5555 &&
                                  sync.buf_mgmt.partial_off == offset + count;
                        ++cases;
                        if (!passed) {
                            fprintf(stderr, "packed direction=%u X%u "
                                    "count=%u offset=%u status=%d\n",
                                    direction, channels, count, offset, status);
                            ++failures;
                        }
                    }
                    MUTEX_DESTROY(&sync.buf_mgmt.lock);
                    MUTEX_DESTROY(&sync.lock);
                }
            }
        }
        printf("packed partial buffers: %u/%u cases passed\n",
               cases - failures, cases);
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--disconnect") == 0 ||
                      strcmp(argv[1], "--disconnect-infinite") == 0)) {
        const unsigned int timeout_ms =
            strcmp(argv[1], "--disconnect-infinite") == 0 ? 0 : 30;
        unsigned int failures = 0;
        alarm(5);
        for (unsigned int direction = 0; direction < 2; ++direction) {
            for (unsigned int running = 0; running < 3; ++running) {
                struct bladerf_sync sync = { .dev = NULL };
                struct bladerf_stream stream = { .state = STREAM_IDLE };
                struct sync_worker worker = { .stream = &stream };
                uint8_t storage[2][8192] = { { 0 } };
                void *buffers[] = { storage[0], storage[1] };
                size_t lengths[] = { 2048, 2048 };
                uint32_t sequence[2];
                sync_buffer_status states[] = {
                    SYNC_BUFFER_IN_FLIGHT, SYNC_BUFFER_FULL,
                };
                int16_t samples[4098] = { 0 };
                MUTEX_INIT(&stream.lock);
                MUTEX_INIT(&sync.lock);
                MUTEX_INIT(&sync.buf_mgmt.lock);
                COND_INIT(&sync.buf_mgmt.buf_ready);
                MUTEX_INIT(&worker.request_lock);
                COND_INIT(&worker.requests_pending);
                MUTEX_INIT(&worker.state_lock);
                COND_INIT(&worker.state_changed);
                sync.initialized = true;
                sync.worker = &worker;
                sync.state = SYNC_STATE_WAIT_FOR_BUFFER;
                sync.stream_config.layout = BLADERF_RX_X1;
                if (direction == 1) sync.stream_config.layout = BLADERF_TX_X1;
                sync.stream_config.format = BLADERF_FORMAT_SC16_Q11;
                sync.stream_config.samples_per_buffer = 2048;
                sync.stream_config.bytes_per_sample = 4;
                sync.stream_config.num_xfers = 1;
                sync.meta.samples_per_ts = 1;
                sync.buf_mgmt.num_buffers = 2;
                sync.buf_mgmt.buffers = buffers;
                sync.buf_mgmt.actual_lengths = lengths;
                sync.buf_mgmt.submitter = SYNC_TX_SUBMITTER_CALLBACK;
                sync.buf_mgmt.cons_i = 1;
                sync.buf_mgmt.status = states;
                if (direction == 0) {
                    sync.buf_mgmt.buffer_seq = sequence;
                    sync.buf_mgmt.prod_i = 1;
                    sync.buf_mgmt.cons_i = 0;
                    states[1] = SYNC_BUFFER_EMPTY;
                }
                worker.state = SYNC_WORKER_STATE_IDLE;
                worker.err_code = BLADERF_ERR_NODEV;
                worker_release = false;
                disconnect_runs = 0;
                disconnect_sync = &sync;
                reorder_sync = &sync;
                int result = 0;
                if (running) {
                    worker.err_code = 0;
                    result = THREAD_CREATE(&worker.thread, sync_worker_task,
                                            &sync);
                    if (result != 0) return 1;
                    if (running == 1) {
                        sync_worker_submit_request(&worker, SYNC_WORKER_START);
                        result = sync_worker_wait_for_state(&worker,
                            SYNC_WORKER_STATE_RUNNING, 1000);
                        if (result != 0) return 1;
                    }
                    if (direction == 1) {
                        MUTEX_LOCK(&sync.buf_mgmt.lock);
                        states[0] = SYNC_BUFFER_IN_FLIGHT;
                        MUTEX_UNLOCK(&sync.buf_mgmt.lock);
                    }
                }
                if (direction == 0) {
                    result = sync_rx(&sync, samples, 1, NULL, timeout_ms);
                } else {
                    unsigned int count = 1;
                    if (running == 2) {
                        count = sync.stream_config.samples_per_buffer + 1;
                    }
                    result = sync_tx(&sync, samples, count, NULL, timeout_ms);
                }
                printf("direction=%u running=%u timeout=%u status=%d\n",
                       direction, running, timeout_ms, result);
                fflush(stdout);
                if (result != BLADERF_ERR_NODEV) ++failures;
                if (running) {
                    if (result == BLADERF_ERR_NODEV) {
                        MUTEX_LOCK(&worker.request_lock);
                        worker_release = false;
                        MUTEX_UNLOCK(&worker.request_lock);
                        if (direction == 0) {
                            result = sync_rx(&sync, samples, 1, NULL, 100);
                        } else {
                            result = sync_tx(&sync, samples,
                                sync.stream_config.samples_per_buffer + 1,
                                NULL, 100);
                        }
                        printf("restart direction=%u status=%d runs=%u\n",
                               direction, result, disconnect_runs);
                        if (result != BLADERF_ERR_NODEV || disconnect_runs != 2) {
                            ++failures;
                        }
                    }
                    sync_worker_submit_request(&worker, SYNC_WORKER_STOP);
                    THREAD_JOIN(worker.thread, NULL);
                }
                pthread_cond_destroy(&worker.state_changed);
                MUTEX_DESTROY(&worker.state_lock);
                pthread_cond_destroy(&worker.requests_pending);
                MUTEX_DESTROY(&worker.request_lock);
                pthread_cond_destroy(&sync.buf_mgmt.buf_ready);
                MUTEX_DESTROY(&sync.buf_mgmt.lock);
                MUTEX_DESTROY(&sync.lock);
                MUTEX_DESTROY(&stream.lock);
            }
        }
        return failures != 0 || unexpected_submissions != 0;
    }
    const bool restart = argc == 2 && strcmp(argv[1], "--rx-restart") == 0;
    reorder_partial = argc == 2 && strcmp(argv[1], "--rx-reorder-partial") == 0;
    if (restart || reorder_partial ||
        (argc == 2 && strcmp(argv[1], "--rx-reorder") == 0)) {
        uint8_t storage[4][2048] = { { 0 } };
        void *buffers[] = {storage[0], storage[1], storage[2], storage[3]};
        sync_buffer_status states[4] = { SYNC_BUFFER_EMPTY };
        uint32_t sequence[4];
        size_t lengths[4] = { 0 };
        struct bladerf_sync sync = { .dev = NULL };
        struct bladerf_stream stream = { .state = STREAM_IDLE };
        struct sync_worker worker = { .stream = &stream };
        struct bladerf_metadata meta = { .flags = BLADERF_META_FLAG_RX_NOW };
        int16_t output[2 * 512];
        alarm(5);
        MUTEX_INIT(&stream.lock);
        MUTEX_INIT(&sync.lock);
        MUTEX_INIT(&sync.buf_mgmt.lock);
        COND_INIT(&sync.buf_mgmt.buf_ready);
        MUTEX_INIT(&worker.request_lock);
        COND_INIT(&worker.requests_pending);
        MUTEX_INIT(&worker.state_lock);
        COND_INIT(&worker.state_changed);
        sync.initialized = true;
        sync.worker = &worker;
        sync.stream_config.layout = BLADERF_RX_X1;
        sync.stream_config.format = BLADERF_FORMAT_SC16_Q11_META;
        sync.stream_config.samples_per_buffer = 512;
        sync.stream_config.bytes_per_sample = 4;
        sync.stream_config.num_xfers = 3;
        sync.buf_mgmt.num_buffers = ARRAY_SIZE(buffers);
        sync.buf_mgmt.buffers = buffers;
        sync.buf_mgmt.status = states;
        sync.buf_mgmt.buffer_seq = sequence;
        sync.buf_mgmt.actual_lengths = lengths;
        sync.meta.msg_size = 2048;
        sync.meta.msg_per_buf = 1;
        sync.meta.samples_per_msg = (2048 - METADATA_HEADER_SIZE) / 4;
        sync.meta.samples_per_ts = 1;
        if (restart) {
            worker.state = SYNC_WORKER_STATE_IDLE;
            if (sync_rx(&sync, output, 1, &meta, 20) != BLADERF_ERR_TIMEOUT ||
                !(worker.requests & SYNC_WORKER_START)) return 1;
            sync_worker_state next = exec_idle_state(&sync);
            if (sync_rx(&sync, output, 1, &meta, 20) != BLADERF_ERR_TIMEOUT) return 1;
            const bool pending = (worker.requests & SYNC_WORKER_START) != 0;
            set_state(&worker, next);
            metadata_set(storage[0], 1000, 0);
            storage[0][METADATA_HEADER_SIZE] = 10;
            storage[0][METADATA_HEADER_SIZE + 4] = 11;
            rx_callback(NULL, NULL, NULL, buffers[0], 512, &sync);
            if (sync_rx(&sync, output, 1, &meta, 500) != 0 ||
                meta.timestamp != 1000 || output[0] != 10) return 1;
            set_state(&worker, SYNC_WORKER_STATE_IDLE);
            const bool queued = (worker.requests & SYNC_WORKER_START) != 0;
            if (queued) {
                set_state(&worker, exec_idle_state(&sync));
                metadata_set(storage[0], 2000, 0);
                storage[0][METADATA_HEADER_SIZE + 4] = 21;
                rx_callback(NULL, NULL, NULL, buffers[0], 512, &sync);
            }
            int result = sync_rx(&sync, output, 1, &meta, 500);
            printf("pending=%u queued=%u status=%d time=%llu sample=%d\n",
                   pending, queued, result, (unsigned long long)meta.timestamp,
                   output[0]);
            return pending || queued || result != 0 || meta.actual_count != 1 ||
                   meta.timestamp != 1001 || output[0] != 11;
        }
        reorder_sync = &sync;
        int status = THREAD_CREATE(&worker.thread, sync_worker_task, &sync);
        if (status == THREAD_SUCCESS) {
            status = sync_worker_wait_for_state(&worker,
                                                SYNC_WORKER_STATE_IDLE, 1000);
            if (status == 0) status = sync_prime_stream(&sync, 1000);
            if (status == 0 && reorder_partial) {
                const unsigned int count = sync.meta.samples_per_msg;
                metadata_set(storage[0], 1000, 0);
                storage[0][METADATA_HEADER_SIZE] = 24;
                rx_callback(NULL, NULL, NULL, buffers[0], 512, &sync);
                status = sync_rx(&sync, output, count + 1, &meta, 500);
                printf("prefix count=%u time=%llu flags=%x\n", meta.actual_count,
                       (unsigned long long)meta.timestamp, meta.status);
                if (meta.actual_count != count || meta.timestamp != 1000 ||
                    meta.status != BLADERF_META_STATUS_OVERRUN || output[0] != 24) {
                    status = BLADERF_ERR_UNEXPECTED;
                }
            }
            if (status == 0) status = sync_rx(&sync, output, 1, &meta, 500);
            sync_worker_submit_request(&worker, SYNC_WORKER_STOP);
            THREAD_JOIN(worker.thread, NULL);
        }
        const unsigned int expected = reorder_partial ? 0 : BLADERF_META_STATUS_OVERRUN;
        const bool passed = status == 0 && reorder_shutdown &&
            reorder_runs == 2 && output[0] == 42 && meta.actual_count == 1 &&
            meta.timestamp == 2000 && meta.status == expected;
        printf("status=%d shutdown=%u runs=%u count=%u flags=%x\n",
               status, reorder_shutdown, reorder_runs, meta.actual_count,
               meta.status);
        pthread_cond_destroy(&worker.state_changed);
        MUTEX_DESTROY(&worker.state_lock);
        pthread_cond_destroy(&worker.requests_pending);
        MUTEX_DESTROY(&worker.request_lock);
        pthread_cond_destroy(&sync.buf_mgmt.buf_ready);
        MUTEX_DESTROY(&sync.buf_mgmt.lock);
        MUTEX_DESTROY(&sync.lock);
        MUTEX_DESTROY(&stream.lock);
        return !passed;
    }
    if (argc == 2 && (strcmp(argv[1], "--rx-status") == 0 ||
                      strcmp(argv[1], "--rx-seek") == 0 ||
                      strcmp(argv[1], "--rx-hardware") == 0)) {
        const bool hardware = strcmp(argv[1], "--rx-hardware") == 0;
        const bool seek = strcmp(argv[1], "--rx-seek") == 0;
        unsigned int failures = 0;
        if (seek) {
            alarm(5);
        }
        for (unsigned int channels = 1; channels <= 2; ++channels) {
            for (size_t bytes = 2; bytes <= 4; bytes += 2) {
                uint8_t storage[4][8192] = { { 0 } };
                uint8_t output[4096] = { 0 };
                void *buffers[] = { storage[0], storage[1],
                                    storage[2], storage[3] };
                sync_buffer_status states[] = {
                    SYNC_BUFFER_IN_FLIGHT, SYNC_BUFFER_IN_FLIGHT,
                    SYNC_BUFFER_PARTIAL, SYNC_BUFFER_FULL,
                };
                struct sync_worker worker = { .stream = NULL };
                struct bladerf_sync sync = { .dev = NULL };
                struct bladerf_metadata meta = {
                    .flags = BLADERF_META_FLAG_RX_NOW,
                };
                const unsigned int count = (2048 - METADATA_HEADER_SIZE) / bytes;
                MUTEX_INIT(&sync.lock);
                MUTEX_INIT(&sync.buf_mgmt.lock);
                MUTEX_INIT(&worker.request_lock);
                sync.initialized = true;
                sync.state = SYNC_STATE_USING_BUFFER_META;
                sync.worker = &worker;
                sync.stream_config.layout = BLADERF_RX_X1;
                sync.stream_config.format = BLADERF_FORMAT_SC16_Q11_META;
                if (channels == 2) {
                    sync.stream_config.layout = BLADERF_RX_X2;
                }
                if (bytes == 2) {
                    sync.stream_config.format = BLADERF_FORMAT_SC8_Q7_META;
                }
                sync.stream_config.bytes_per_sample = bytes;
                sync.stream_config.num_xfers = 2;
                size_t lengths[ARRAY_SIZE(buffers)] = { 0 };
                sync.buf_mgmt.actual_lengths = lengths;
                sync.buf_mgmt.buffers = buffers;
                sync.buf_mgmt.status = states;
                sync.buf_mgmt.num_buffers = ARRAY_SIZE(buffers);
                sync.buf_mgmt.cons_i = sync.buf_mgmt.prod_i = 2;
                sync.meta.state = SYNC_META_STATE_HEADER;
                sync.meta.msg_size = 2048;
                sync.meta.msg_per_buf = seek ? 4 : 2;
                sync.stream_config.samples_per_buffer =
                    sync.meta.msg_per_buf * sync.meta.msg_size / bytes;
                sync.meta.samples_per_msg = count;
                sync.meta.samples_per_ts = channels;
                const unsigned int ticks = count / channels;
                const unsigned int offsets[] = { 0, 1, 3, 5, 6 };
                const unsigned int reads = seek ? ARRAY_SIZE(offsets) : 3;
                uint32_t flags = 0;
                if (hardware) {
                    flags = (1u << 0) | (1u << 16) | (1u << 17);
                }
                for (unsigned int i = 0; i < reads; ++i) {
                    uint8_t *msg = storage[2 + i / sync.meta.msg_per_buf] +
                                   (i % sync.meta.msg_per_buf) * sync.meta.msg_size;
                    uint64_t stamp = 1000 + i * ticks;
                    unsigned int marker = METADATA_HEADER_SIZE;
                    if (seek && i != 0) {
                        stamp = 1000 + offsets[i] * ticks;
                        marker += 2 * channels * bytes;
                    } else if (!hardware && i != 0) {
                        stamp = 2000 + (i - 1) * ticks;
                    }
                    metadata_set(msg, stamp, flags);
                    flags = 0;
                    msg[marker] = 42 + i;
                }
                if (!hardware && !seek &&
                    rx_callback(NULL, NULL, NULL, storage[0],
                                             4096 / bytes, &sync) != storage[0]) {
                    fprintf(stderr, "Did not reach RX overrun recovery\n");
                    ++failures;
                }
                for (unsigned int read = 0; read < reads; ++read) {
                    unsigned int requested = count;
                    if (seek) {
                        requested = 4 * channels;
                        if (read != 0) {
                            meta.flags = 0;
                            meta.timestamp = 1000 + offsets[read] * ticks + 2;
                        }
                    }
                    const int status = sync_rx(&sync, output, requested,
                                                &meta, 100);
                    uint32_t expected = 0;
                    if (hardware && read == 0) {
                        expected = (1u << 2) | (1u << 16) | (1u << 17);
                    } else if ((!hardware && !seek && read < 2) ||
                               (seek && (read == 2 || read == 3))) {
                        expected = BLADERF_META_STATUS_OVERRUN;
                    }
                    if (status != 0 || meta.actual_count != requested ||
                        meta.status != expected || (read == 0 && output[0] != 42) ||
                        (seek && output[0] != 42 + read)) {
                        fprintf(stderr, "X%u bytes=%zu read=%u: status=%d "
                                "flags=%x count=%u\n", channels, bytes, read,
                                status, meta.status, meta.actual_count);
                        ++failures;
                    }
                }
                if (!hardware && !seek) {
                    sync.stream_config.format = BLADERF_FORMAT_SC16_Q11;
                    if (bytes == 2) {
                        sync.stream_config.format = BLADERF_FORMAT_SC8_Q7;
                    }
                    sync.state = SYNC_STATE_USING_BUFFER;
                    sync.buf_mgmt.overrun_pending = true;
                    for (unsigned int read = 0; read < 2; ++read) {
                        const int status = sync_rx(&sync, output, channels,
                                                   &meta, 100);
                        const uint32_t expected =
                            read == 0 ? BLADERF_META_STATUS_OVERRUN : 0;
                        if (status || meta.actual_count != channels ||
                            meta.status != expected) {
                            fprintf(stderr, "Plain X%u bytes=%zu read=%u: "
                                    "status=%d flags=%x count=%u\n", channels,
                                    bytes, read, status, meta.status,
                                    meta.actual_count);
                            ++failures;
                        }
                    }
                }
                MUTEX_DESTROY(&worker.request_lock);
                MUTEX_DESTROY(&sync.buf_mgmt.lock);
                MUTEX_DESTROY(&sync.lock);
            }
        }
        return failures != 0;
    }
    struct bladerf_sync sync = { .dev = NULL };
    const struct {
        unsigned int offset;
        unsigned int remaining[2];
    } cases[] = {
        { 600, { 420, 210 } },
        { 0, { 1020, 510 } },
        { 2, { 1018, 509 } },
        { 1018, { 2, 1 } },
        { 1020, { 0, 0 } },
    };

    sync.meta.samples_per_msg = 1020;
    for (unsigned int channels = 1; channels <= 2; ++channels) {
        sync.meta.samples_per_ts = channels;
        for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
            sync.meta.curr_msg_off = cases[i].offset;
            const unsigned int expected = cases[i].remaining[channels - 1];
            const unsigned int actual = ts_remaining(&sync);
            if (actual != expected) {
                fprintf(stderr, "X%u offset %u: %u steps, expected %u\n",
                        channels, cases[i].offset, actual, expected);
                return EXIT_FAILURE;
            }
        }
    }
    puts("PASS: partially consumed X1/X2 timestamp intervals");
    return EXIT_SUCCESS;
}
