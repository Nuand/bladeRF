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
static bool armed;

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
