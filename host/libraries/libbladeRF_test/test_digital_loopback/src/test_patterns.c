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

#include "async.h"
#include "helpers/timeout.h"

static unsigned int rx_backend_calls, tx_backend_calls;
static bool idle_rfic_tx, rx_module_started;
static unsigned int shutdown_mask;
static int test_stream(struct bladerf_stream *stream,
                        bladerf_channel_layout layout);
#define bladerf_stream(...) test_stream(__VA_ARGS__)
#define main digital_loopback_main
#include "main.c"
#undef main
#undef bladerf_stream

static int test_stream(struct bladerf_stream *stream,
                        bladerf_channel_layout layout)
{
    struct tx_buffer_state *state = stream->user_data;
    if (layout == BLADERF_RX_X1) {
        MUTEX_LOCK(&stream->lock);
        ++rx_backend_calls;
        stream->state = STREAM_RUNNING;
        COND_BROADCAST(&stream->stream_started);
        int status = 0;
        while (tx_backend_calls == 0 && status == 0) {
            status = COND_TIMED_WAIT(&stream->stream_started, &stream->lock,
                                     1000);
        }
        stream->state = STREAM_DONE;
        MUTEX_UNLOCK(&stream->lock);
        if (status != 0) {
            return BLADERF_ERR_TIMEOUT;
        }
        return 0;
    }
    MUTEX_LOCK(&state->rx_stream->lock);
    bool running = state->rx_stream->state == STREAM_RUNNING;
    if (running) {
        ++tx_backend_calls;
        COND_BROADCAST(&state->rx_stream->stream_started);
    }
    MUTEX_UNLOCK(&state->rx_stream->lock);
    if (!running) {
        return BLADERF_ERR_UNEXPECTED;
    }
    return 0;
}

static void *start_rx(void *context)
{
    struct bladerf_stream *stream = context;
    MUTEX_LOCK(&stream->lock);
    COND_TIMED_WAIT(&stream->stream_started, &stream->lock, 100);
    stream->state = STREAM_RUNNING;
    COND_BROADCAST(&stream->stream_started);
    MUTEX_UNLOCK(&stream->lock);
    return NULL;
}

static unsigned int startup_case(bool start, int error)
{
    struct bladerf_stream rx = { .error_code = error, .state = STREAM_IDLE };
    struct tx_buffer_state state = { .rx_stream = &rx };
    struct bladerf_stream tx = { .user_data = &state };
    THREAD thread;
    MUTEX_INIT(&rx.lock);
    (void)COND_INIT(&rx.stream_started);
    if (error != 0) {
        rx.state = STREAM_DONE;
    }
    do_shutdown = false;
    tx_status = 0;
    if (start && THREAD_CREATE(&thread, start_rx, &rx) != THREAD_SUCCESS) {
        COND_DESTROY(&rx.stream_started);
        MUTEX_DESTROY(&rx.lock);
        return 1;
    }
    tx_streamer(&tx);
    if (start) {
        THREAD_JOIN(thread, NULL);
    }
    int expected = error;
    if (!start && error == 0) {
        expected = BLADERF_ERR_TIMEOUT;
    }
    bool passed = tx_status == expected && do_shutdown == !start;
    printf("startup start=%u error=%d status=%d passed=%u\n",
           start, error, tx_status, passed);
    COND_DESTROY(&rx.stream_started);
    MUTEX_DESTROY(&rx.lock);
    return !passed;
}

static void *wake_rx(void *context)
{
    struct bladerf_stream *stream = context;
    struct timespec deadline;
    unsigned int remaining;
    COND tick;
    (void)COND_INIT(&tick);
    populate_abs_timeout(&deadline, 1500);
    MUTEX_LOCK(&stream->lock);
    while (remaining_timeout_ms(&deadline, &remaining) == 0) {
        if (remaining > 100) {
            remaining = 100;
        }
        COND_TIMED_WAIT(&tick, &stream->lock, remaining);
        COND_BROADCAST(&stream->stream_started);
    }
    MUTEX_UNLOCK(&stream->lock);
    COND_DESTROY(&tick);
    return NULL;
}

static unsigned int spurious_startup_case(bool receive)
{
    struct rx_buffer_state rx_state = { .tx_thread_ready = false };
    struct bladerf_stream rx = { .state = STREAM_IDLE, .user_data = &rx_state };
    struct tx_buffer_state state = { .rx_stream = &rx };
    struct bladerf_stream tx = { .user_data = &state };
    struct timespec before, after;
    THREAD thread;
    MUTEX_INIT(&rx.lock);
    (void)COND_INIT(&rx.stream_started);
    do_shutdown = false;
    tx_status = rx_status = 0;
    rx_backend_calls = tx_backend_calls = 0;
    if (THREAD_CREATE(&thread, wake_rx, &rx) != THREAD_SUCCESS) {
        COND_DESTROY(&rx.stream_started);
        MUTEX_DESTROY(&rx.lock);
        return 1;
    }
    populate_abs_timeout(&before, 0);
    if (receive) {
        rx_streamer(&rx);
    } else {
        tx_streamer(&tx);
    }
    populate_abs_timeout(&after, 0);
    const double elapsed = after.tv_sec - before.tv_sec +
                           (after.tv_nsec - before.tv_nsec) / 1e9;
    int status = tx_status;
    bool stopped = do_shutdown;
    if (receive) {
        status = rx_status;
        stopped = rx_backend_calls == 0 && rx.state == STREAM_DONE &&
                  rx.error_code == BLADERF_ERR_TIMEOUT;
    }
    bool passed = status == BLADERF_ERR_TIMEOUT && stopped && elapsed < 1.5;
    printf("spurious startup rx=%u status=%d elapsed=%.6f passed=%u\n",
           receive, status, elapsed, passed);
    THREAD_JOIN(thread, NULL);
    COND_DESTROY(&rx.stream_started);
    MUTEX_DESTROY(&rx.lock);
    return !passed;
}

static unsigned int pattern_case(enum data_mode mode, bladerf_format format,
                                 unsigned int offset, unsigned int fault)
{
    const unsigned int count = 128;
    unsigned int bytes = 4;
    if (format == BLADERF_FORMAT_SC8_Q7) {
        bytes = 2;
    }
    void *generated = calloc(offset + count + 1, bytes);
    unsigned char *capture = calloc(count + 1, bytes);
    if (generated == NULL || capture == NULL) {
        free(generated);
        free(capture);
        return 1;
    }
    struct tx_buffer_state tx = {
        .buffers = &generated, .num = 1, .mode = mode,
        .lb_mode = LOOPBACK_FPGA,
    };
    void *rx_buffer = capture;
    struct rx_buffer_state rx = {
        .buffers = &rx_buffer, .num = 1, .mode = mode,
        .lb_mode = LOOPBACK_FPGA,
    };
    struct bladerf_stream stream = { .format = format };
    struct bladerf_metadata metadata = { .timestamp = 0 };
    randval_init(&tx.rand_state, 0);
    randval_init(&rx.rand_state, 0);
    do_shutdown = false;
    good_count = bad_count = 0;
    uint64_t initial_random = rx.rand_state;
    void *empty_result = rx_callback(NULL, &stream, &metadata, capture, 0, &rx);
    bool empty_valid = empty_result == capture && !rx.aligned &&
        rx.rand_state == initial_random && rx.i_count == 0 && rx.q_count == 0 &&
        good_count == 0 && bad_count == 0 && !do_shutdown;
    tx_callback(NULL, &stream, &metadata, NULL, offset + count + 1, &tx);
    bool generated_valid = true;
    if (mode == DATA_COUNTING) {
        for (unsigned int i = 0; i < offset + count + 1; ++i) {
            int16_t in_phase;
            int16_t quadrature;
            if (bytes == 2) {
                in_phase = ((int8_t *)generated)[i * 2];
                quadrature = ((int8_t *)generated)[i * 2 + 1];
            } else {
                in_phase = ((int16_t *)generated)[i * 2];
                quadrature = ((int16_t *)generated)[i * 2 + 1];
            }
            generated_valid &= in_phase == -quadrature;
        }
    }
    memcpy(capture, (unsigned char *)generated + offset * bytes,
           (count + 1) * bytes);
    if (fault == 1) {
        capture[96 * bytes] ^= 1;
    } else if (fault == 2) {
        memmove(capture + 97 * bytes, capture + 96 * bytes, 31 * bytes);
    } else if (fault == 3) {
        memmove(capture + 96 * bytes, capture + 97 * bytes, 32 * bytes);
    } else if (fault == 4) {
        for (unsigned int i = 0; i < count; ++i) {
            unsigned char *q = capture + i * bytes + bytes / 2;
            memcpy(q, q + bytes, bytes / 2);
        }
    } else if (fault == 5) {
        memmove(capture + bytes, capture, (count - 1) * bytes);
        if (bytes == 2) {
            memset(capture, 0x80, bytes);
        } else {
            ((int16_t *)capture)[0] = -2048;
            ((int16_t *)capture)[1] = 2048;
        }
    }
    rx_callback(NULL, &stream, &metadata, capture, count / 2, &rx);
    rx_callback(NULL, &stream, &metadata, capture + count / 2 * bytes,
                count / 2, &rx);
    bool passed = bad_count == 0 && good_count == count;
    if (fault != 0) {
        passed = bad_count != 0;
    }
    passed &= generated_valid && empty_valid;
    printf("pattern mode=%d format=%d offset=%u fault=%u good=%" PRIu64
           " bad=%" PRIu64 " passed=%u\n", mode, format, offset, fault,
           good_count, bad_count, passed);
    free(capture);
    free(generated);
    return !passed;
}

static unsigned int ownership_case(enum data_mode mode, bladerf_format format)
{
    uint16_t memory[3][256];
    uint16_t active[2][256];
    void *buffers[] = {memory[0], memory[1], memory[2]};
    void *generated = memory[2];
    struct tx_buffer_state tx = {
        .buffers = buffers, .num = 3, .mode = mode,
        .lb_mode = LOOPBACK_FPGA,
    };
    struct tx_buffer_state generator = {
        .buffers = &generated, .num = 1, .mode = mode,
        .lb_mode = LOOPBACK_FPGA,
    };
    struct rx_buffer_state rx = {
        .buffers = buffers, .num = 3, .mode = mode,
        .lb_mode = LOOPBACK_FPGA,
    };
    struct bladerf_stream stream = { .format = format };
    struct bladerf_metadata metadata = { .timestamp = 0 };
    memset(memory, 0x55, sizeof(memory));
    memcpy(active, memory, sizeof(active));
    randval_init(&tx.rand_state, 0);
    randval_init(&generator.rand_state, 0);
    randval_init(&rx.rand_state, 0);
    do_shutdown = false;
    void *returned = tx_callback(NULL, &stream, &metadata, memory[2], 128, &tx);
    bool tx_owned = returned == memory[2] &&
                    memcmp(active, memory, sizeof(active)) == 0;
    memcpy(memory, active, sizeof(active));
    tx_callback(NULL, &stream, &metadata, NULL, 128, &generator);
    do_shutdown = false;
    good_count = bad_count = 0;
    returned = rx_callback(NULL, &stream, &metadata, memory[2], 128, &rx);
    bool rx_owned = returned == memory[2] && good_count == 128 && bad_count == 0 &&
                    memcmp(active, memory, sizeof(active)) == 0;
    printf("ownership mode=%d format=%d tx=%u rx=%u\n", mode, format,
           tx_owned, rx_owned);
    return !(tx_owned && rx_owned);
}

static unsigned int startup_cleanup_case(unsigned int fail_thread, bool check_routes);

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--rfic-start-timeout") == 0) {
        idle_rfic_tx = true;
        return startup_cleanup_case(0, false);
    }
    if (argc == 2 && strcmp(argv[1], "--restore-routing") == 0) {
        return startup_cleanup_case(1, true) + startup_cleanup_case(2, true);
    }
    const bladerf_format formats[] = {
        BLADERF_FORMAT_SC16_Q11, BLADERF_FORMAT_SC8_Q7,
    };
    const unsigned int offsets[] = {0, 1, 17, 4096};
    unsigned int failures = 0;
    log_set_verbosity(BLADERF_LOG_LEVEL_CRITICAL);
    failures += startup_case(true, 0);
    failures += startup_case(false, BLADERF_ERR_NODEV);
    failures += startup_case(false, 0);
    failures += spurious_startup_case(false);
    failures += spurious_startup_case(true);
    failures += startup_cleanup_case(1, false);
    failures += startup_cleanup_case(2, false);
    failures += startup_cleanup_case(0, false);
    for (unsigned int f = 0; f < ARRAY_SIZE(formats); ++f) {
        for (int mode = DATA_CONSTANT; mode <= DATA_RANDOM; ++mode) {
            failures += ownership_case(mode, formats[f]);
            if (mode == DATA_COUNTING) {
                const unsigned int wrap =
                    formats[f] == BLADERF_FORMAT_SC8_Q7 ? 128 : 2048;
                failures += pattern_case(mode, formats[f], wrap, 5);
            }
            for (unsigned int o = 0; o < ARRAY_SIZE(offsets); ++o) {
                const unsigned int faults = mode == DATA_COUNTING ? 5 : 4;
                for (unsigned int fault = 0; fault < faults; ++fault) {
                    if (mode == DATA_CONSTANT && fault > 1) {
                        continue;
                    }
                    failures += pattern_case(mode, formats[f], offsets[o],
                                              fault);
                }
            }
        }
        for (int loopback = LOOPBACK_FPGA; loopback <= LOOPBACK_RFIC;
             ++loopback) {
            unsigned int required = 2;
            if (loopback == LOOPBACK_RFIC) {
                required = 3;
            }
            for (unsigned int count = 1; count < required; ++count) {
                unsigned int bytes = 4;
                if (formats[f] == BLADERF_FORMAT_SC8_Q7) {
                    bytes = 2;
                }
                void *capture = calloc(count, bytes);
                if (capture == NULL) {
                    return 1;
                }
                struct rx_buffer_state rx = {
                    .buffers = &capture, .num = 1, .mode = DATA_RANDOM,
                    .lb_mode = loopback,
                };
                struct bladerf_stream stream = { .format = formats[f] };
                struct bladerf_metadata metadata = { .timestamp = 0 };
                randval_init(&rx.rand_state, 0);
                uint64_t initial_random = rx.rand_state;
                uint64_t candidate = initial_random;
                uint64_t first = randval_update(&candidate);
                if (bytes == 2) {
                    ((int8_t *)capture)[0] = (first >> 32) & 0x3ff;
                    ((int8_t *)capture)[1] = first & 0x3ff;
                } else {
                    ((int16_t *)capture)[0] = (first >> 32) & 0x3ff;
                    ((int16_t *)capture)[1] = first & 0x3ff;
                }
                do_shutdown = false;
                good_count = bad_count = 0;
                void *result = rx_callback(NULL, &stream, &metadata, capture,
                                           count, &rx);
                bool passed = result == BLADERF_STREAM_SHUTDOWN &&
                    do_shutdown && bad_count == 1 && good_count == 0 &&
                    !rx.aligned && rx.rand_state == initial_random;
                printf("short random format=%d loopback=%d count=%u passed=%u\n",
                       formats[f], loopback, count, passed);
                failures += !passed;
                free(capture);
            }
        }
    }
    return failures != 0;
}

static THREAD created_threads[2];
static unsigned int created_count, joined_count, close_count, deinit_count, deinit_mask;
static struct bladerf_stream *expected_rx, *expected_tx;
static unsigned int fail_thread;
static bool closed_with_unjoined_threads;

static int create_test_thread(THREAD *thread, void *(*function)(void *),
                              void *context)
{
    if ((fail_thread == 1 && function == rx_streamer) ||
        (fail_thread == 2 && function == tx_streamer)) {
        return EAGAIN;
    }
    int status = THREAD_CREATE(thread, function, context);
    if (status == THREAD_SUCCESS) {
        created_threads[created_count++] = *thread;
    }
    return status;
}

static int join_test_thread(THREAD thread, void **result)
{
    int status = THREAD_JOIN(thread, result);
    if (status == THREAD_SUCCESS) {
        ++joined_count;
    }
    return status;
}

static int enable_test_module(struct bladerf *device, bladerf_channel channel,
                               bool enable)
{
    (void)device;
    if (channel == BLADERF_CHANNEL_RX(0) && enable) {
        rx_module_started = true;
    }
    return 0;
}

static inline int stop_test_stream(struct bladerf_stream *stream, void *buffer)
{
    if (buffer != BLADERF_STREAM_SHUTDOWN) {
        return BLADERF_ERR_INVAL;
    }
    if (stream == expected_rx) {
        shutdown_mask |= 1;
    } else if (stream == expected_tx) {
        shutdown_mask |= 2;
    }
    return 0;
}

static void close_test_device(struct bladerf *device)
{
    (void)device;
    ++close_count;
    closed_with_unjoined_threads |= created_count != joined_count;
}

static inline void deinit_test_stream(struct bladerf_stream *stream)
{
    ++deinit_count;
    if (stream == expected_rx) {
        deinit_mask |= 1;
    } else if (stream == expected_tx) {
        deinit_mask |= 2;
    }
    closed_with_unjoined_threads |= created_count != joined_count;
}

#undef THREAD_CREATE
#undef THREAD_JOIN
#define THREAD_CREATE(...) create_test_thread(__VA_ARGS__)
#define THREAD_JOIN(...) join_test_thread(__VA_ARGS__)
#define bladerf_enable_module(...) enable_test_module(__VA_ARGS__)
#define bladerf_submit_stream_buffer_nb(...) stop_test_stream(__VA_ARGS__)
#define bladerf_close(...) close_test_device(__VA_ARGS__)
#define bladerf_deinit_stream(...) deinit_test_stream(__VA_ARGS__)

static bladerf_rx_mux active_mux;
static bladerf_loopback active_loopback;
#define bladerf_set_rx_mux(dev, mux) (active_mux = (mux), 0)
#define bladerf_set_loopback(dev, mode) (active_loopback = (mode), 0)

static unsigned int startup_cleanup_case(unsigned int failure, bool check_routes)
{
    struct rx_buffer_state rx_state = { .tx_thread_ready = false };
    struct bladerf_stream rx = { .user_data = &rx_state, .state = STREAM_IDLE };
    struct tx_buffer_state tx_state = { .rx_stream = &rx };
    struct bladerf_stream tx = { .user_data = &tx_state };
    struct bladerf_stream *rx_stream = &rx, *tx_stream = &tx;
    struct bladerf *dev = NULL;
    THREAD rx_thread, tx_thread;
    int status = 0;
    MUTEX_INIT(&rx.lock);
    (void)COND_INIT(&rx.stream_started);
    do_shutdown = false;
    tx_status = rx_status = 0;
    fail_thread = failure;
    created_count = joined_count = close_count = rx_backend_calls = tx_backend_calls = 0;
    deinit_count = deinit_mask = 0;
    const bool restore_routes = true;
    bool tx_enabled = false, rx_enabled = false;
    const bladerf_rx_mux rx_mux = BLADERF_RX_MUX_12BIT_COUNTER;
    const bladerf_loopback loopback = BLADERF_LB_FIRMWARE;
    active_mux = BLADERF_RX_MUX_DIGITAL_LOOPBACK;
    active_loopback = BLADERF_LB_NONE;
    expected_rx = rx_stream;
    expected_tx = tx_stream;
    if (idle_rfic_tx) {
        tx_state.lb_mode = LOOPBACK_RFIC;
    }
    closed_with_unjoined_threads = false;
#include "loopback_startup.inc"
    const unsigned int joined_before_cleanup = joined_count;
    while (joined_count < created_count) {
        join_test_thread(created_threads[joined_count], NULL);
    }
    bool passed = status == EAGAIN && close_count == 1 &&
                  !closed_with_unjoined_threads && rx_backend_calls == 0 &&
                  deinit_count == 2 && deinit_mask == 3;
    if (check_routes) {
        printf("restored mux=%d expected=%d loopback=%d expected=%d\n",
               active_mux, rx_mux, active_loopback, loopback);
        passed &= active_mux == rx_mux && active_loopback == loopback;
    }
    if (failure == 0) {
        passed = status == 0 && close_count == 0 && created_count == 2 &&
                 rx_backend_calls == 1 && tx_backend_calls == 1 && deinit_count == 0;
    }
    if (idle_rfic_tx) {
        passed = status == BLADERF_ERR_TIMEOUT && !rx_module_started &&
                 shutdown_mask == 3 && rx_backend_calls == 1 &&
                 tx_backend_calls == 1 && joined_count == 2;
        printf("RFIC idle TX status=%d RX started=%u shutdown mask=%u\n",
               status, rx_module_started, shutdown_mask);
    }
    printf("startup cleanup fail_thread=%u created=%u joined_at_branch_exit=%u "
           "rx_backend=%u tx_backend=%u deinit=%u passed=%u\n", failure, created_count,
           joined_before_cleanup, rx_backend_calls, tx_backend_calls, deinit_count, passed);
    COND_DESTROY(&rx.stream_started);
    MUTEX_DESTROY(&rx.lock);
    return !passed;
}
