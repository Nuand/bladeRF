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

#include "input.h"
#include "rxtx.h"
#include "rxtx_impl.h"

int main(void)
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
