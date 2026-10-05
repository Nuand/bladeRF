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
#include "common.h"
#include "input.h"
#include "script.h"
#include "str_queue.h"

#define CHECK_STATUS(operation) do { \
    status = (operation); \
    if (status != 0) { \
        fprintf(stderr, "%s failed: %d\n", #operation, status); \
        goto out; \
    } \
} while (0)

int main(int argc, char **argv)
{
    struct cli_state *state;
    struct str_queue exec_list;
    int status = 0;
    int i;

    if (argc < 2) {
        fprintf(stderr, "Usage: %s <script|exec|stdin> [input]\n", argv[0]);
        return 2;
    }

    state = cli_state_create();
    if (state == NULL) {
        return 1;
    }
    str_queue_init(&exec_list);
    state->exec_list = &exec_list;

    if (strcmp(argv[1], "script") == 0 && argc == 3) {
        CHECK_STATUS(cli_open_script(&state->scripts, argv[2]));
    } else if (strcmp(argv[1], "exec") == 0 && argc > 2) {
        for (i = 2; i < argc; ++i) {
            CHECK_STATUS(str_queue_enq(&exec_list, argv[i]));
        }
    } else if (strcmp(argv[1], "stdin") != 0 || argc != 2) {
        status = 2;
        goto out;
    }

    CHECK_STATUS(cli_start_tasks(state));
    CHECK_STATUS(input_loop(state, strcmp(argv[1], "stdin") == 0));

out:
    cli_state_destroy(state);
    str_queue_deinit(&exec_list);
    return status;
}
