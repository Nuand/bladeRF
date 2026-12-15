/*
 * This file is part of the bladeRF project
 *
 * Copyright (C) 2026 Nuand LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "input.h"
#include "rxtx.h"
#include "rxtx_impl.h"

#ifdef TEST_TRIGGER_TIMEOUT
#include "board/board.h"
#include "printset.h"
static bool armed;
static MUTEX probe_lock   = PTHREAD_MUTEX_INITIALIZER;
static COND probe_changed = PTHREAD_COND_INITIALIZER;
static bool rate_started, rate_busy, overlap;
static int reads, stream_error, reads_before_rate;
static bool admission_test, setter_issued;
static unsigned int call_timeout;

static size_t channel_count(struct bladerf *dev, bladerf_direction dir)
{
    return 1;
}

static bladerf_dev_speed device_speed(struct bladerf *dev)
{
    return BLADERF_DEVICE_SPEED_SUPER;
}

static int sample_rate_range(struct bladerf *dev,
                             bladerf_channel ch,
                             const struct bladerf_range **out)
{
    static const struct bladerf_range range = {
        .min = 1000000, .max = 60000000, .step = 1, .scale = 1
    };
    *out = &range;
    return 0;
}

static int delayed_rate(struct bladerf *dev,
                        bladerf_channel ch,
                        struct bladerf_rational_rate *rate,
                        struct bladerf_rational_rate *actual)
{
    MUTEX_LOCK(&probe_lock);
    rate_started = rate_busy = true;
    COND_BROADCAST(&probe_changed);
    MUTEX_UNLOCK(&probe_lock);
    usleep(1250000);
    MUTEX_LOCK(&probe_lock);
    rate_busy = false;
    COND_BROADCAST(&probe_changed);
    MUTEX_UNLOCK(&probe_lock);
    *actual = *rate;
    return 0;
}

static void *issue_rate_change(void *arg)
{
    char *cmd[] = { "set", "samplerate", "rx", "10M" };
    MUTEX_LOCK(&probe_lock);
    setter_issued = true;
    COND_BROADCAST(&probe_changed);
    MUTEX_UNLOCK(&probe_lock);
    return (void *)(intptr_t)set_samplerate(arg, 4, cmd);
}

static void *receive_until_rate(void *arg)
{
    struct cli_state *s = arg;
    int16_t samples[2];
    for (unsigned i = 0; i < 16; ++i) {
        int status = rxtx_sync(s, s->rx, samples, 1, 1000);
        if (status != 0) {
            return (void *)(intptr_t)status;
        }
    }
    return NULL;
}

static int configure(struct bladerf *dev,
                     bladerf_channel_layout layout,
                     bladerf_format format,
                     unsigned int buffers,
                     unsigned int samples,
                     unsigned int transfers,
                     unsigned int timeout)
{
    return 0;
}

static int receive(struct bladerf *dev,
                   void *samples,
                   unsigned int count,
                   struct bladerf_metadata *metadata,
                   unsigned int timeout)
{
    int status = 0;
    MUTEX_LOCK(&probe_lock);
    ++reads;
    if (admission_test) {
        reads_before_rate += !rate_started;
        COND_BROADCAST(&probe_changed);
        while (!setter_issued) {
            COND_WAIT(&probe_changed, &probe_lock);
        }
        MUTEX_UNLOCK(&probe_lock);
        usleep(10000);
        memset(samples, 0, count * 4);
        return 0;
    }
    if (reads == 2) {
        call_timeout = timeout;
        overlap      = rate_busy;
        while (rate_busy && status == 0) {
            status = COND_TIMED_WAIT(&probe_changed, &probe_lock, timeout);
        }
        if (status == THREAD_TIMEOUT) {
            status = BLADERF_ERR_TIMEOUT;
        } else if (status == 0) {
            status = stream_error;
        }
    }
    COND_BROADCAST(&probe_changed);
    MUTEX_UNLOCK(&probe_lock);
    memset(samples, 0, count * 4);
    return status;
}

int __wrap_bladerf_trigger_init(struct bladerf *dev,
                                bladerf_channel ch,
                                bladerf_trigger_signal signal,
                                struct bladerf_trigger *trigger)
{
    trigger->channel = ch;
    trigger->signal  = signal;
    return 0;
}

int __wrap_bladerf_trigger_state(struct bladerf *dev,
                                 const struct bladerf_trigger *trigger,
                                 bool *is_armed,
                                 bool *fired,
                                 bool *requested,
                                 uint64_t *reserved1,
                                 uint64_t *reserved2)
{
    *is_armed  = armed;
    *fired     = false;
    *requested = false;
    return 0;
}
#endif

int main(int argc, char **args)
{
    struct cli_state state = { 0 };
    struct cli_state *input_state;
    struct rxtx_data *rxtx;
    struct str_queue exec_list;
    char *argv[] = { "rx", "wait" };
    int status;

    rxtx = rxtx_data_alloc(BLADERF_RX);
    if (rxtx == NULL) {
        return 1;
    }

#ifdef TEST_TRIGGER_TIMEOUT
    if (argc == 2 && (strcmp(args[1], "--rate-transfers") == 0 ||
                      strcmp(args[1], "--rate-admission") == 0)) {
        const struct board_fns board = {
            .get_channel_count        = channel_count,
            .device_speed             = device_speed,
            .get_sample_rate_range    = sample_rate_range,
            .sync_config              = configure,
            .set_rational_sample_rate = delayed_rate,
            .sync_rx                  = receive,
        };
        struct bladerf dev = { .board = &board };
        const struct {
            bool trigger, explicit_timeout, overlap;
            unsigned timeout;
            int error, expected;
        } cases[] = {
            { false, false, false, 1000, 0, 0 },
            { false, true, true, 250, 0, BLADERF_ERR_TIMEOUT },
            { true, false, true, 10000, 0, 0 },
            { false, false, false, 1000, BLADERF_ERR_IO, BLADERF_ERR_IO },
        };
        alarm(12);
        MUTEX_INIT(&dev.lock);
        MUTEX_INIT(&state.dev_lock);
        state.dev                       = &dev;
        state.rx                        = rxtx;
        state.dev_info.is_bladerf_micro = true;
        struct rx_params *params        = rxtx->params;
        params->n_samples = 2 * rxtx->data_mgmt.samples_per_buffer;
        memset(rxtx->channel_enable, 0, sizeof(rxtx->channel_enable));
        if (rxtx_set_file_path(rxtx, "/dev/null") != 0 ||
            rxtx_startup(&state, BLADERF_RX) != 0) {
            return EXIT_FAILURE;
        }
        unsigned failures = 0;
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            THREAD setter;
            void *rate_result;
            enum error_type type;
            int error;
            reads        = 0;
            rate_started = overlap             = false;
            stream_error                       = cases[i].error;
            armed                              = cases[i].trigger;
            rxtx->data_mgmt.timeout_configured = cases[i].explicit_timeout;
            rxtx->data_mgmt.timeout_ms         = cases[i].timeout;
            if (rxtx_cmd_start_check(&state, rxtx, "rx") != 0) {
                return EXIT_FAILURE;
            }
            MUTEX_LOCK(&rxtx->file_mgmt.file_lock);
            rxtx->file_mgmt.file = tmpfile();
            rxtx_submit_request(rxtx, RXTX_TASK_REQ_START);
            MUTEX_LOCK(&probe_lock);
            while (reads == 0) {
                COND_WAIT(&probe_changed, &probe_lock);
            }
            if (THREAD_CREATE(&setter, issue_rate_change, &state) != 0) {
                return EXIT_FAILURE;
            }
            while (!rate_started) {
                COND_WAIT(&probe_changed, &probe_lock);
            }
            MUTEX_UNLOCK(&probe_lock);
            MUTEX_UNLOCK(&rxtx->file_mgmt.file_lock);
            THREAD_JOIN(setter, &rate_result);
            if (rxtx_wait_for_state(rxtx, RXTX_STATE_IDLE, 2000) != 0) {
                return EXIT_FAILURE;
            }
            get_last_error(&rxtx->last_error, &type, &error);
            printf("case=%zu reads=%d timeout=%u overlap=%d error=%d\n", i,
                   reads, call_timeout, overlap, error);
            failures += rate_result != NULL || reads != 2 ||
                        call_timeout != cases[i].timeout ||
                        overlap != cases[i].overlap ||
                        error != cases[i].expected;
        }
        if (strcmp(args[1], "--rate-admission") == 0) {
            admission_test = true;
            armed = rate_started = setter_issued = false;
            reads = 0;
            rxtx->data_mgmt.timeout_configured = false;
            THREAD reader;
            void *read_result;
            if (rxtx_cmd_start_check(&state, rxtx, "rx") != 0 ||
                THREAD_CREATE(&reader, receive_until_rate, &state) != 0) {
                return EXIT_FAILURE;
            }
            MUTEX_LOCK(&probe_lock);
            while (reads == 0) {
                COND_WAIT(&probe_changed, &probe_lock);
            }
            MUTEX_UNLOCK(&probe_lock);
            THREAD setter;
            void *rate_result;
            if (THREAD_CREATE(&setter, issue_rate_change, &state) != 0) {
                return EXIT_FAILURE;
            }
            THREAD_JOIN(setter, &rate_result);
            THREAD_JOIN(reader, &read_result);
            printf("queued rate: completed %d reads before setter, expected one\n",
                   reads_before_rate);
            failures += read_result != NULL || rate_result != NULL ||
                        reads_before_rate != 1 || reads != 16;
        }
        state.dev = NULL;
        rxtx_shutdown(&state, rxtx);
        MUTEX_DESTROY(&state.dev_lock);
        MUTEX_DESTROY(&dev.lock);
        status = failures != 0;
        goto out;
    }
    if (argc == 2 && strcmp(args[1], "--trigger-timeout") == 0) {
        const unsigned int expected[] = { 1000, 10000, 1000, 257, 257 };
        char setting[]                = "timeout=257";
        char *value;
        status = 1;
        rxtx_set_state(rxtx, RXTX_STATE_IDLE);
        if (rxtx_set_file_path(rxtx, "fixture") != 0) {
            goto out;
        }
        memset(rxtx->channel_enable, 0, sizeof(rxtx->channel_enable));
        for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
            armed = i % 2 != 0;
            if (i == 3 && rxtx_handle_config_param(&state, rxtx, "rx", setting,
                                                   &value) != 1) {
                goto out;
            }
            if (rxtx_cmd_start_check(&state, rxtx, "rx") != 0 ||
                rxtx->data_mgmt.timeout_ms != expected[i]) {
                fprintf(stderr, "case %zu: timeout %u, expected %u\n", i,
                        rxtx->data_mgmt.timeout_ms, expected[i]);
                goto out;
            }
        }
        status = 0;
        goto out;
    }
#endif

#ifndef _WIN32
    if (argc == 2 && strcmp(args[1], "--idle-requests") == 0) {
        unsigned char requests = 0;
        status = 1;
        alarm(3);
        rxtx_submit_request(rxtx, RXTX_TASK_REQ_START);
        rxtx_task_exec_idle(rxtx, &requests);
        if (rxtx_get_state(rxtx) != RXTX_STATE_START ||
            (rxtx_get_requests(rxtx, 0) & RXTX_TASK_REQ_START)) {
            goto out;
        }
        rxtx_submit_request(rxtx, RXTX_TASK_REQ_START | RXTX_TASK_REQ_SHUTDOWN);
        rxtx_task_exec_idle(rxtx, &requests);
        alarm(0);
        status = rxtx_get_state(rxtx) != RXTX_STATE_SHUTDOWN;
        goto out;
    }
#endif

    set_last_error(&rxtx->last_error, ETYPE_BLADERF,
                   BLADERF_ERR_TIMEOUT);
    status = rxtx_handle_wait(&state, rxtx, 2, argv);
    if (status != CLI_RET_LIBBLADERF) {
        fprintf(stderr, "wait returned %d instead of %d\n", status,
                CLI_RET_LIBBLADERF);
        status = 1;
        goto out;
    }

    if (state.last_lib_error != BLADERF_ERR_TIMEOUT) {
        fprintf(stderr, "wait did not preserve the libbladeRF error\n");
        status = 1;
        goto out;
    }

    input_state = cli_state_create();
    if (input_state == NULL) {
        status = 1;
        goto out;
    }

    str_queue_init(&exec_list);
    status = str_queue_enq(&exec_list, "invalid-command");
    if (status != 0) {
        status = 1;
        goto input_out;
    }

    input_state->exec_list = &exec_list;
    status = input_loop(input_state, false);
    if (status != CLI_RET_NOCMD) {
        fprintf(stderr, "input returned %d instead of %d\n", status,
                CLI_RET_NOCMD);
        status = 1;
        goto input_out;
    }

    status = 0;

input_out:
    str_queue_deinit(&exec_list);
    cli_state_destroy(input_state);
out:
    rxtx_data_free(rxtx);
    return status;
}
