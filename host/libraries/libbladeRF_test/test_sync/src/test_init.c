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

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include "thread.h"

static unsigned int allocation_calls, fail_allocation, allocations;
static unsigned int condition_calls, fail_condition, conditions, mutexes;
static unsigned int streams, fail_stage, worker_delay;
static unsigned int premature_worker_releases;
static bool worker_created, worker_joined;
static pthread_t worker_thread;
static void *(*worker_entry)(void *);
static void *worker_arg;
static struct sync_worker *worker_state;

static void *allocate_mock(size_t size);
static void *calloc_mock(size_t count, size_t size);
static void free_mock(void *ptr);
static int mutex_init_mock(pthread_mutex_t *mutex);
static int mutex_destroy_mock(pthread_mutex_t *mutex);
static int condition_init_mock(pthread_cond_t *cond);
int condition_destroy_mock(pthread_cond_t *cond);
static int thread_create_mock(pthread_t *thread, void *(*entry)(void *),
                              void *arg);
static int thread_join_mock(pthread_t thread, void **result);

#undef MUTEX_INIT
#undef MUTEX_DESTROY
#undef COND_INIT
#undef COND_DESTROY
#undef THREAD_CREATE
#undef THREAD_JOIN
#define MUTEX_INIT(m) mutex_init_mock(m)
#define MUTEX_DESTROY(m) mutex_destroy_mock(m)
#define COND_INIT(c) condition_init_mock(c)
#define COND_DESTROY(c) condition_destroy_mock(c)
#define THREAD_CREATE(t, f, a) thread_create_mock(t, f, a)
#define THREAD_JOIN(t, r) thread_join_mock(t, r)
#define malloc allocate_mock
#define calloc calloc_mock
#define free free_mock
#include "streaming/sync.c"
#include "streaming/sync_worker.c"
#undef malloc
#undef calloc
#undef free

static void *allocate_mock(size_t size)
{
    if (++allocation_calls == fail_allocation) {
        return NULL;
    }
    void *ptr = malloc(size);
    if (ptr != NULL) {
        ++allocations;
    }
    return ptr;
}

static void *calloc_mock(size_t count, size_t size)
{
    void *ptr = allocate_mock(count * size);
    if (ptr != NULL) {
        memset(ptr, 0, count * size);
    }
    return ptr;
}

static void free_mock(void *ptr)
{
    if (ptr == worker_state && worker_created && !worker_joined) {
        pthread_mutex_lock(&worker_state->request_lock);
        ++premature_worker_releases;
        worker_state->requests |= SYNC_WORKER_STOP;
        pthread_cond_signal(&worker_state->requests_pending);
        pthread_mutex_unlock(&worker_state->request_lock);
        if (thread_join_mock(worker_thread, NULL) != 0) {
            fprintf(stderr, "Failed to join pending test worker\n");
            _exit(1);
        }
    }
    if (ptr == worker_state) {
        worker_state = NULL;
    }
    if (ptr != NULL) {
        --allocations;
    }
    free(ptr);
}

static int mutex_init_mock(pthread_mutex_t *mutex)
{
    int status = pthread_mutex_init(mutex, NULL);
    if (status == 0) {
        ++mutexes;
    }
    return status;
}

static int mutex_destroy_mock(pthread_mutex_t *mutex)
{
    int status = pthread_mutex_destroy(mutex);
    if (status == 0) {
        --mutexes;
    }
    return status;
}

static int condition_init_mock(pthread_cond_t *cond)
{
    if (++condition_calls == fail_condition) {
        return EAGAIN;
    }
    int status = pthread_cond_init(cond, NULL);
    if (status == 0) {
        ++conditions;
    }
    return status;
}

int condition_destroy_mock(pthread_cond_t *cond)
{
    int status = pthread_cond_destroy(cond);
    if (status == 0) {
        --conditions;
    }
    return status;
}

static void *delayed_worker(void *arg)
{
    struct sync_worker *worker = arg;
    if (worker_delay) {
        pthread_mutex_lock(&worker->request_lock);
        while (!(worker->requests & SYNC_WORKER_STOP)) {
            pthread_cond_wait(&worker->requests_pending, &worker->request_lock);
        }
        bool released = premature_worker_releases != 0;
        pthread_mutex_unlock(&worker->request_lock);
        if (released) {
            return NULL;
        }
    }
    return worker_entry(worker_arg);
}

static int thread_create_mock(pthread_t *thread, void *(*entry)(void *),
                              void *arg)
{
    if (fail_stage == 3) {
        return EAGAIN;
    }
    worker_entry = entry;
    worker_arg = arg;
    worker_state = ((struct bladerf_sync *)arg)->worker;
    int status = pthread_create(thread, NULL, delayed_worker, worker_state);
    if (status == 0) {
        worker_thread = *thread;
        worker_created = true;
        worker_joined = false;
    }
    return status;
}

static int thread_join_mock(pthread_t thread, void **result)
{
    int status = pthread_join(thread, result);
    worker_joined = status == 0;
    return status;
}

int async_init_stream(struct bladerf_stream **stream, struct bladerf *dev,
                      bladerf_stream_cb cb, void ***buffers, size_t count,
                      bladerf_format format, size_t size, size_t transfers,
                      void *user_data)
{
    (void)dev;
    (void)cb;
    (void)count;
    (void)format;
    (void)size;
    (void)transfers;
    (void)user_data;
    *buffers = NULL;
    if (fail_stage == 1) {
        return BLADERF_ERR_IO;
    }
    *stream = calloc(1, sizeof(**stream));
    if (*stream == NULL) {
        return BLADERF_ERR_MEM;
    }
    ++streams;
    return 0;
}

int async_set_transfer_timeout(struct bladerf_stream *stream, unsigned int ms)
{
    stream->transfer_timeout = ms;
    if (fail_stage == 2) {
        return BLADERF_ERR_IO;
    }
    return 0;
}

void async_deinit_stream(struct bladerf_stream *stream)
{
    if (stream != NULL) {
        --streams;
        free(stream);
    }
}

int async_run_stream(struct bladerf_stream *stream, bladerf_channel_layout layout)
{
    (void)stream;
    (void)layout;
    return BLADERF_ERR_UNEXPECTED;
}

int async_submit_stream_buffer(struct bladerf_stream *stream, void *buffer,
                               size_t *length, unsigned int timeout,
                               bool nonblock, bool wait_for_start)
{
    (void)stream;
    (void)buffer;
    (void)length;
    (void)timeout;
    (void)nonblock;
    (void)wait_for_start;
    return 0;
}

const char *bladerf_strerror(int status)
{
    (void)status;
    return "injected failure";
}

static int firmware_version(struct bladerf *dev, struct bladerf_version *version)
{
    (void)dev;
    *version = (struct bladerf_version) { .major = 2, .minor = 6 };
    return 0;
}

static int run_case(unsigned int index, bladerf_channel_layout layout)
{
    const struct board_fns board = { .get_fw_version = firmware_version };
    struct bladerf dev = { .board = &board };
    struct bladerf_sync sync = { .initialized = false };
    const int expected[] = { 0, BLADERF_ERR_MEM, BLADERF_ERR_MEM,
        BLADERF_ERR_MEM, BLADERF_ERR_MEM, BLADERF_ERR_IO, BLADERF_ERR_IO,
        BLADERF_ERR_UNEXPECTED, BLADERF_ERR_UNEXPECTED,
        BLADERF_ERR_UNEXPECTED, BLADERF_ERR_UNEXPECTED, BLADERF_ERR_TIMEOUT };
    alarm(8);
    if (index <= 4) {
        fail_allocation = index;
    } else if (index <= 6) {
        fail_stage = index - 4;
    } else if (index <= 9) {
        fail_condition = index - 6;
    } else if (index == 10) {
        fail_stage = 3;
    } else {
        worker_delay = 1;
    }

    int status = sync_init(&sync, &dev, layout, BLADERF_FORMAT_SC16_Q11,
                           4, 2048, 8192, 2, 1000);
    if (status == 0) {
        sync_deinit(&sync);
    }
    if (worker_created && !worker_joined) {
        fprintf(stderr, "case %u: initializer returned with live worker\n", index);
        pthread_join(worker_thread, NULL);
        return 1;
    }
    if (status != expected[index] || allocations || streams || mutexes ||
        conditions || premature_worker_releases) {
        fprintf(stderr, "case %u: status=%d expected=%d allocations=%u "
                "streams=%u mutexes=%u conditions=%u "
                "premature_worker_releases=%u\n", index, status,
                expected[index], allocations, streams, mutexes, conditions,
                premature_worker_releases);
        return 1;
    }
    fail_allocation = fail_stage = fail_condition = worker_delay = 0;
    status = sync_init(&sync, &dev, layout, BLADERF_FORMAT_SC16_Q11,
                       4, 2048, 8192, 2, 1000);
    if (status == 0) {
        sync_deinit(&sync);
    }
    return status != 0 || allocations || streams || mutexes || conditions ||
           premature_worker_releases || (worker_created && !worker_joined);
}

int main(void)
{
    const struct rlimit limit = { 0, 0 };
    unsigned int failures = 0;
    setrlimit(RLIMIT_CORE, &limit);
    unsigned int cases = 0;
    for (unsigned int direction = 0; direction < 2; ++direction) {
        bladerf_channel_layout layout = BLADERF_RX_X1;
        if (direction == 1) {
            layout = BLADERF_TX_X1;
        }
        for (unsigned int index = 0; index < 12; ++index) {
            if (direction == 1 && index == 4) {
                continue;
            }
            ++cases;
            pid_t child = fork();
            if (child == 0) {
                _exit(run_case(index, layout));
            }
            int status = 0;
            if (child < 0 || waitpid(child, &status, 0) != child ||
                !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                fprintf(stderr, "FAIL: direction=%u init case=%u status=%d\n",
                        direction, index, status);
                ++failures;
            }
        }
    }
    printf("sync init: %u/%u cases passed\n", cases - failures, cases);
    return failures != 0;
}
