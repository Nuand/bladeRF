/*
 * This file is part of the bladeRF project
 *
 * Copyright (C) 2013 Nuand LLC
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
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "cmd.h"
#include "cmd/rxtx.h"
#include "input.h"
#include "script.h"
#include "thread.h"

/* There's currently only ever 1 active cli_state */
static struct cli_state *cli_state;

static inline void ctrlc_handler_common(int signal)
{
    bool waiting = false;
    if (signal == SIGINT || signal == SIGTERM) {
        if (cli_state) {
            /* Unblock any rx/tx "wait" commands */
            waiting = rxtx_release_wait(cli_state->rx);
            waiting |= rxtx_release_wait(cli_state->tx);
        }

        if (!waiting) {
            /* Let interactive support know we got a ctrl-C if we weren't just
             * waiting on an rx/tx wait command */
            input_ctrlc();
        }
    }
}

#if BLADERF_OS_WINDOWS
static void ctrlc_handler(int signal)
{
    ctrlc_handler_common(signal);
}

static void init_signal_handling()
{
    void *sigint_prev, *sigterm_prev;

    sigint_prev  = signal(SIGINT, ctrlc_handler);
    sigterm_prev = signal(SIGTERM, ctrlc_handler);

    if (sigint_prev == SIG_ERR || sigterm_prev == SIG_ERR) {
        fprintf(stderr, "Warning: Failed to initialize Ctrl-C "
                        "handlers for rx/tx wait cmd.");
    }
}

#else
static void ctrlc_handler(int signal, siginfo_t *info, void *unused)
{
    ctrlc_handler_common(signal);
}

static void init_signal_handling()
{
    struct sigaction sigact;

    sigemptyset(&sigact.sa_mask);
    sigact.sa_sigaction = ctrlc_handler;
    sigact.sa_flags     = SA_SIGINFO;

    sigaction(SIGINT, &sigact, NULL);
    sigaction(SIGTERM, &sigact, NULL);
}
#endif

struct cli_state *cli_state_create()
{
    cli_state = malloc(sizeof(*cli_state));

    if (cli_state) {
        cli_state->dev            = NULL;
        cli_state->last_lib_error = 0;
        cli_state->scripts        = NULL;
        cli_state->sample_format  = BLADERF_FORMAT_SC16_Q11;

        cli_state->dev_info.fpga_size = BLADERF_FPGA_UNKNOWN;
        cli_state->dev_info.is_bladerf_x40_x115 = false;
        cli_state->dev_info.is_bladerf_micro    = false;

        MUTEX_INIT(&cli_state->dev_lock);

        cli_state->rx = rxtx_data_alloc(BLADERF_RX);
        if (!cli_state->rx) {
            goto cli_state_create_fail;
        }

        cli_state->tx = rxtx_data_alloc(BLADERF_TX);
        if (!cli_state->tx) {
            goto cli_state_create_fail;
        }
    }

    init_signal_handling();

    return cli_state;

cli_state_create_fail:
    cli_state_destroy(cli_state);
    return NULL;
}

int cli_start_tasks(struct cli_state *s)
{
    int status;

    status = rxtx_startup(cli_state, BLADERF_RX);
    if (status != 0) {
        cli_err(s, "Error", "Failed to start RX task.\n");
        return CLI_RET_UNKNOWN;
    }

    status = rxtx_startup(cli_state, BLADERF_TX);
    if (status != 0) {
        cli_err(s, "Error", "Failed to start TX task.\n");
        return CLI_RET_UNKNOWN;
    }

    return 0;
}

void cli_state_destroy(struct cli_state *s)
{
    if (s) {
        cli_close_all_scripts(&s->scripts);

        if (s->rx) {
            rxtx_shutdown(s, s->rx);
            rxtx_data_free(s->rx);
            s->rx = NULL;
        }

        if (s->tx) {
            rxtx_shutdown(s, s->tx);
            rxtx_data_free(s->tx);
            s->tx = NULL;
        }

        if (s->dev) {
            bladerf_close(s->dev);
        }

        free(s);
    }
}

int cli_update_dev_info(struct cli_state *s)
{
    bladerf_fpga_size size = BLADERF_FPGA_UNKNOWN;
    int status;

    status = bladerf_get_fpga_size(s->dev, &size);
    if (status != 0) {
        size = BLADERF_FPGA_UNKNOWN;
    }

    s->dev_info.fpga_size = size;

    s->dev_info.is_bladerf_x40_x115 =
        (size == BLADERF_FPGA_40KLE || size == BLADERF_FPGA_115KLE);

    s->dev_info.is_bladerf_micro =
        (size == BLADERF_FPGA_A4 || size == BLADERF_FPGA_A5 ||
         size == BLADERF_FPGA_A9);

    return status;
}

bool cli_device_is_opened(struct cli_state *s)
{
    return s->dev != NULL;
}

bool cli_device_is_streaming(struct cli_state *s)
{
    return cli_device_is_opened(s) &&
           (rxtx_task_running(s->rx) || rxtx_task_running(s->tx));
}

static void cli_err_base(struct cli_state *s,
                         bool add_newlines,
                         const char *pfx,
                         const char *format,
                         va_list arg_list)
{
    char lbuf[81];
    char *err;
    int ret;

    memset(lbuf, 0, sizeof(lbuf));

    /* If we're in a script, we can provide line number info */
    if (!s->exec_from_cmdline && cli_script_loaded(s->scripts)) {
        ret = snprintf(lbuf, sizeof(lbuf), " (%s:%d)",
                       cli_script_file_name(s->scripts),
                       cli_script_line(s->scripts));

        if (ret < 0) {
            lbuf[0] = '\0';
        } else if (((size_t)ret) >= sizeof(lbuf)) {
            lbuf[sizeof(lbuf) - 1] = '\0';
        }
    }

    /* +7 --> 2 newlines, 4 chars padding, NUL terminator */
    err = calloc(strlen(lbuf) + strlen(pfx) + strlen(format) + 7, 1);
    if (err) {
        if (add_newlines) {
            strcat(err, "\n");
        }

        strcat(err, "  ");
        strcat(err, pfx);
        strcat(err, lbuf);
        strcat(err, ": ");
        strcat(err, format);

        if (add_newlines) {
            strcat(err, "\n");
        }

        /* Try to ensure all stdout output has been written */
        fflush(stdout);

        vfprintf(stderr, err, arg_list);
        free(err);
    } else {
        /* Just do the best we can if a memory allocation error occurs */
        fprintf(stderr, "\nYikes! Multiple errors occurred!\n");
    }
}

void cli_err(struct cli_state *s, const char *pfx, const char *format, ...)
{
    va_list arg_list;

    va_start(arg_list, format);
    cli_err_base(s, true, pfx, format, arg_list);
    va_end(arg_list);
}

void cli_err_nnl(struct cli_state *s, const char *pfx, const char *format, ...)
{
    va_list arg_list;

    va_start(arg_list, format);
    cli_err_base(s, false, pfx, format, arg_list);
    va_end(arg_list);
}

const char *cli_strerror(int error, int lib_error)
{
    switch (error) {
        case CLI_RET_MEM:
            return "A fatal memory allocation error has occurred";

        case CLI_RET_UNKNOWN:
            return "A fatal unknown error has occurred";

        case CLI_RET_MAX_ARGC:
            return "Number of arguments exceeds allowed maximum";

        case CLI_RET_LIBBLADERF:
            return bladerf_strerror(lib_error);

        case CLI_RET_NODEV:
            return "No devices are currently opened";

        case CLI_RET_NARGS:
            return "Invalid number of arguments provided";

        case CLI_RET_NOFPGA:
            return "Command requires FPGA to be loaded";

        case CLI_RET_STATE:
            return "Operation invalid in current state";

        case CLI_RET_FILEOP:
            return "File operation failed";

        case CLI_RET_BUSY:
            return "Could not complete operation - device is currently busy";

        case CLI_RET_NOFILE:
            return "File not found";

        case CLI_RET_PERMISSION:
            return "Insufficient permissions for the requested operation";

        case CLI_RET_INVPARAM:
            return "Invalid parameter provided";

        /* Other commands shall print out helpful info from within their
         * implementation */
        default:
            return NULL;
    }
}


void cli_error_init(struct cli_error *e)
{
    MUTEX_INIT(&e->lock);
    e->type  = ETYPE_CLI;
    e->value = 0;
}

void set_last_error(struct cli_error *e, enum error_type type, int error)
{
    MUTEX_LOCK(&e->lock);
    e->type  = type;
    e->value = error;
    MUTEX_UNLOCK(&e->lock);
}

void get_last_error(struct cli_error *e, enum error_type *type, int *error)
{
    MUTEX_LOCK(&e->lock);
    *type  = e->type;
    *error = e->value;
    MUTEX_UNLOCK(&e->lock);
}

int expand_and_open(const char *filename, const char *mode, FILE **file)
{
    int status;
    char *expanded_filename;

    *file             = NULL;
    expanded_filename = input_expand_path(filename);
    if (expanded_filename == NULL) {
        return CLI_RET_UNKNOWN; /* Shouldn't really ever happen */
    }

    *file = fopen(expanded_filename, mode);
    if (*file == NULL) {
        switch (errno) {
            case ENOENT:
                status = CLI_RET_NOFILE;
                break;

            case EACCES:
                status = CLI_RET_PERMISSION;
                break;

            default:
                status = CLI_RET_FILEOP;
        }
    } else {
        status = 0;
    }

    free(expanded_filename);
    return status;
}
