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

#include "board/bladerf2/bladerf2.c"

static unsigned int controller_calls;

static bool is_present(struct bladerf *dev)
{
    (void)dev;
    ++controller_calls;
    return true;
}

static int get_init_state(struct bladerf *dev, bladerf_rfic_init_state *state)
{
    (void)dev;
    ++controller_calls;
    *state = BLADERF_RFIC_INIT_STATE_ON;
    return 0;
}

static int deinitialize(struct bladerf *dev)
{
    (void)dev;
    ++controller_calls;
    return 0;
}

const struct controller_fns rfic_host_control = {
    .get_init_state = get_init_state,
    .deinitialize = deinitialize,
};
const struct controller_fns rfic_fpga_control = {
    .is_present = is_present,
    .get_init_state = get_init_state,
    .deinitialize = deinitialize,
};

int main(int argc, char **argv)
{
    const struct board_fns board = { .set_tuning_mode = bladerf2_set_tuning_mode };
    struct bladerf2_board_data data = {
        .state = STATE_INITIALIZED,
        .capabilities = BLADERF_CAP_FPGA_TUNING,
        .module_format = { -1, -1 },
    };
    struct bladerf dev = { .board = &board, .board_data = &data };
    unsigned int failures = 0;
    if (argc == 2 && strcmp(argv[1], "--loopbacks") == 0) {
        for (int mode = BLADERF_TUNING_MODE_HOST;
             mode <= BLADERF_TUNING_MODE_FPGA; ++mode) {
            data.tuning_mode = mode;
            const struct bladerf_loopback_modes *modes = NULL;
            const int count = bladerf2_get_loopback_modes(&dev, &modes);
            bool bist = false, none = false, firmware = false;
            for (int i = 0; i < count; ++i) {
                bist |= modes[i].mode == BLADERF_LB_RFIC_BIST;
                none |= modes[i].mode == BLADERF_LB_NONE;
                firmware |= modes[i].mode == BLADERF_LB_FIRMWARE;
            }
            if (!none || !firmware || bist != (mode == BLADERF_TUNING_MODE_HOST) ||
                count != bladerf2_get_loopback_modes(&dev, NULL)) {
                fprintf(stderr, "mode=%d: incompatible loopback list\n", mode);
                ++failures;
            }
        }
        return failures != 0;
    }
    MUTEX_INIT(&dev.lock);
    for (int active = -1; active < 2; ++active) {
        for (int mode = BLADERF_TUNING_MODE_HOST;
             mode <= BLADERF_TUNING_MODE_FPGA; ++mode) {
            data.tuning_mode = BLADERF_TUNING_MODE_HOST;
            data.rfic = &rfic_host_control;
            data.module_format[BLADERF_RX] = -1;
            data.module_format[BLADERF_TX] = -1;
            if (active >= 0) {
                data.module_format[active] = BLADERF_FORMAT_SC16_Q11_META;
            }
            controller_calls = 0;
            const int status = bladerf_set_tuning_mode(&dev, mode);
            int expected = 0;
            if (active >= 0) {
                expected = BLADERF_ERR_INVAL;
            }
            if (status != expected ||
                (active >= 0 && (controller_calls != 0 ||
                                data.tuning_mode != BLADERF_TUNING_MODE_HOST ||
                                data.rfic != &rfic_host_control))) {
                fprintf(stderr, "active=%d mode=%d: got %d expected %d, "
                        "controller calls=%u\n", active, mode, status,
                        expected, controller_calls);
                ++failures;
            }
        }
    }
    MUTEX_DESTROY(&dev.lock);
    return failures != 0;
}
