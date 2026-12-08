/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2026 Nuand LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include "board/bladerf2/rfic_fpga.c"

static uint64_t pending_status, final_status;
static unsigned int reads, writes;
static int read_error, write_error;
static bool read_error_once;

static int read_status(struct bladerf *dev, uint16_t address, uint64_t *value)
{
    (void)dev;
    (void)address;
    *value = final_status;
    if (reads++ == 0) {
        *value = pending_status;
    }
    if (read_error_once && reads > 1) {
        return 0;
    }
    return read_error;
}

static int write_command(struct bladerf *dev, uint16_t address, uint64_t value)
{
    (void)dev;
    (void)address;
    (void)value;
    ++writes;
    return write_error;
}

int main(void)
{
    const uint64_t success = 1ULL << BLADERF_RFIC_STATUS_WQSUCCESS_SHIFT;
    const uint64_t queued = 1ULL << BLADERF_RFIC_STATUS_WQLEN_SHIFT;
    const struct {
        const char *name;
        uint64_t first, last;
        int read_error, write_error, expected;
    } cases[] = {
        { "success", success, success, 0, 0, 0 },
        { "retired failure", 0, 0, 0, 0, BLADERF_ERR_UNEXPECTED },
        { "pending success", queued, success, 0, 0, 0 },
        { "pending failure", queued | success, 0, 0, 0,
          BLADERF_ERR_UNEXPECTED },
        { "queue timeout", queued, queued, 0, 0, BLADERF_ERR_TIMEOUT },
        { "read error", 0, 0, BLADERF_ERR_IO, 0, BLADERF_ERR_IO },
        { "write error", 0, 0, 0, BLADERF_ERR_IO, BLADERF_ERR_IO },
    };
    const struct backend_fns backend = {
        .rfic_command_read = read_status,
        .rfic_command_write = write_command,
    };
    struct bladerf dev = { .backend = &backend };
    unsigned int failures = 0;
    for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
        pending_status = cases[i].first;
        final_status = cases[i].last;
        read_error = cases[i].read_error;
        write_error = cases[i].write_error;
        reads = writes = 0;
        const int status = _rfic_cmd_write(&dev, BLADERF_CHANNEL_RX(0),
                                          BLADERF_RFIC_COMMAND_FREQUENCY,
                                          915000000);
        if (status != cases[i].expected || writes != 1 || reads > 30 ||
            (write_error != 0 && reads != 0)) {
            fprintf(stderr, "%s: got %d expected %d; writes=%u reads=%u\n",
                    cases[i].name, status, cases[i].expected, writes, reads);
            ++failures;
        }
    }
    read_error_once = true;
    read_error = BLADERF_ERR_TIMEOUT;
    write_error = 0;
    pending_status = final_status = success;
    reads = 0;
    const int status = _rfic_cmd_write(&dev, BLADERF_CHANNEL_INVALID,
                                      BLADERF_RFIC_COMMAND_INIT,
                                      BLADERF_RFIC_INIT_STATE_ON);
    if (status != 0 || reads != 2) {
        fprintf(stderr, "Transient initialization timeout: status=%d reads=%u\n",
                status, reads);
        ++failures;
    }
    return failures != 0;
}
