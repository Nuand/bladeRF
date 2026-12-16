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

#include "board/bladerf2/rfic_host.c"
#include "test_rx_crossover.h"

#include <stdlib.h>

const struct controller_fns rfic_fpga_control;
static uint32_t rx_port;

static int host_tuning(struct bladerf *dev, bladerf_tuning_mode *mode)
{
    *mode = BLADERF_TUNING_MODE_HOST;
    return 0;
}

int32_t ad9361_set_rx_rf_port_input(struct ad9361_rf_phy *phy, uint32_t port)
{
    rx_port = port;
    return 0;
}

int32_t ad9361_set_tx_rf_port_output(struct ad9361_rf_phy *phy, uint32_t port)
{
    return 0;
}

static int read_rffe(struct bladerf *dev, uint32_t *reg)
{
    *reg = 1u << RFFE_CONTROL_MIMO_RX_EN_0;
    return 0;
}

static int write_rffe(struct bladerf *dev, uint32_t reg)
{
    *(uint32_t *)dev->backend_data = reg;
    return 0;
}

static int check_route(struct bladerf *dev, bladerf_frequency frequency,
                       uint32_t expected_spdt, uint32_t expected_port)
{
    uint32_t spdt;
    int status = _rfic_host_select_band(dev, BLADERF_CHANNEL_RX(0), frequency);
    spdt = (*(uint32_t *)dev->backend_data >> RFFE_CONTROL_RX_SPDT_1) &
           RFFE_CONTROL_SPDT_MASK;
    if (status || spdt != expected_spdt || rx_port != expected_port) {
        fprintf(stderr, "RX at %" PRIu64 " Hz: status=%d SPDT=%u/%u RFIC=%u/%u\n",
                frequency, status, spdt, expected_spdt, rx_port, expected_port);
        return 1;
    }
    return 0;
}

int main(void)
{
    const struct board_fns board = { .get_tuning_mode = host_tuning };
    const struct backend_fns backend = {
        .rffe_control_read = read_rffe, .rffe_control_write = write_rffe,
    };
    struct bladerf2_board_data boards[2] = {
        { .tuning_modes_state = TUNING_MODES_LEGACY },
        { .tuning_modes_state = TUNING_MODES_LEGACY },
    };
    bladerf_tuning_mode mode;
    uint32_t regs[2] = { 0 };
    struct bladerf first = { .board_data = &boards[0], .backend = &backend,
                             .backend_data = &regs[0] };
    struct bladerf second = { .board_data = &boards[1], .backend = &backend,
                              .backend_data = &regs[1] };
    int failures = 0;

    if (setenv("BLADERF_DEFAULT_TUNING_MODE", "host", 1) ||
        setenv("BLADERF_MICRO2_RX_SWITCHOVER_FREQ", "2GHz", 1)) {
        return EXIT_FAILURE;
    }
    if (default_tuning_mode(&first, &mode) || mode != BLADERF_TUNING_MODE_HOST) {
        return EXIT_FAILURE;
    }
    failures += check_route(&first, 2000000000, RFFE_CONTROL_SPDT_LOWBAND,
                            AD936X_B_BALANCED);
    failures += check_route(&first, 2400000000ULL, RFFE_CONTROL_SPDT_HIGHBAND,
                            AD936X_A_BALANCED);
    if (unsetenv("BLADERF_MICRO2_RX_SWITCHOVER_FREQ")) {
        return EXIT_FAILURE;
    }
    if (default_tuning_mode(&second, &mode) || mode != BLADERF_TUNING_MODE_HOST) {
        return EXIT_FAILURE;
    }
    struct bladerf *devices[] = { &first, &second };
    const bladerf_frequency expected[] = { 2000000000ULL, 2538000000ULL };
    for (size_t i = 0; i < ARRAY_SIZE(devices); ++i) {
        struct bladerf *dev = devices[i];
        bladerf_frequency crossover = 0;
        dev->board = &board;
        MUTEX_INIT(&dev->lock);
        if (test_rx_crossover(dev, &crossover) || crossover != expected[i]) {
            fprintf(stderr, "RX crossover %" PRIu64 " expected %" PRIu64 "\n",
                    crossover, expected[i]);
            ++failures;
        }
        MUTEX_DESTROY(&dev->lock);
    }
    failures += check_route(&second, 2400000000ULL, RFFE_CONTROL_SPDT_LOWBAND,
                            AD936X_B_BALANCED);
    failures += check_route(&first, 2400000000ULL, RFFE_CONTROL_SPDT_HIGHBAND,
                            AD936X_A_BALANCED);
    struct bladerf_gain_cal_tbl *table =
        &second.gain_tbls[BLADERF_CHANNEL_RX(1)];
    failures += check_route(&second, 2538000000ULL, RFFE_CONTROL_SPDT_LOWBAND,
                            AD936X_B_BALANCED);
    failures += check_route(&second, 2538000001ULL, RFFE_CONTROL_SPDT_HIGHBAND,
                            AD936X_A_BALANCED);
    table->n_entries     = 2;
    table->version.major = 1;
    table->state         = BLADERF_GAIN_CAL_LOADED;
    table->enabled       = true;
    failures += check_route(&second, 2538000001ULL, RFFE_CONTROL_SPDT_LOWBAND,
                            AD936X_B_BALANCED);
    failures += check_route(&second, 3000000000ULL, RFFE_CONTROL_SPDT_LOWBAND,
                            AD936X_B_BALANCED);
    failures += check_route(&second, 3000000001ULL, RFFE_CONTROL_SPDT_HIGHBAND,
                            AD936X_A_BALANCED);
    first.gain_tbls[BLADERF_CHANNEL_RX(0)] = *table;
    failures += check_route(&first, 2400000000ULL, RFFE_CONTROL_SPDT_LOWBAND,
                            AD936X_B_BALANCED);
    first.gain_tbls[BLADERF_CHANNEL_RX(0)].enabled = false;
    failures += check_route(&first, 2400000000ULL, RFFE_CONTROL_SPDT_HIGHBAND,
                            AD936X_A_BALANCED);
    table->enabled = false;
    failures += check_route(&second, 2700000000ULL, RFFE_CONTROL_SPDT_HIGHBAND,
                            AD936X_A_BALANCED);
    table->enabled       = true;
    table->version.minor = 1;
    failures += check_route(&second, 2700000000ULL, RFFE_CONTROL_SPDT_HIGHBAND,
                            AD936X_A_BALANCED);
    return failures != 0;
}
