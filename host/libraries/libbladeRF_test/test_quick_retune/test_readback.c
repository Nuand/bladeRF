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

#include "ad9361_api.h"
#include "platform.h"
#undef ARRAY_SIZE
#include "devices_rfic_cmds.c"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static uint8_t registers[1024], profiles[8][16];
static unsigned int unexpected_writes, operations, fail_operation;
static int operation_error;
static bool programming;
static uint16_t failed_register;
static int read_error;

int __wrap_spi_read(struct spi_device *spi, uint16_t command, uint8_t *buffer,
             unsigned int length)
{
    (void)spi;
    if (++operations == fail_operation) {
        return operation_error;
    }
    unsigned int address = command & 0x3ff;
    if (read_error != 0 && address == failed_register) {
        return read_error;
    }
    for (unsigned int i = 0; i < length; ++i) {
        if (address == REG_RX_FAST_LOCK_PROGRAM_READ ||
            address == REG_TX_FAST_LOCK_PROGRAM_READ) {
            const uint8_t selection = registers[address - 2];
            buffer[i] = profiles[(selection >> 4) & 7][selection & 15];
        } else {
            buffer[i] = registers[address];
        }
        --address;
    }
    return 0;
}

int __wrap_spi_write(struct spi_device *spi, uint16_t command, const uint8_t *buffer,
              unsigned int length)
{
    (void)spi;
    if (++operations == fail_operation) {
        return operation_error;
    }
    const unsigned int address = command & 0x3ff;
    if (programming &&
        ((length == 2 && (address == REG_RX_FAST_LOCK_PROGRAM_DATA ||
                          address == REG_TX_FAST_LOCK_PROGRAM_DATA)) ||
         (length == 4 && (address == REG_RX_FAST_LOCK_PROGRAM_CTRL ||
                          address == REG_TX_FAST_LOCK_PROGRAM_CTRL)))) {
        const uint8_t selection = buffer[length - 1];
        profiles[(selection >> 4) & 7][selection & 15] = buffer[length - 2];
        return 0;
    }
    if (length != 1 || (!programming && address != REG_RX_FAST_LOCK_PROGRAM_ADDR &&
                        address != REG_TX_FAST_LOCK_PROGRAM_ADDR)) {
        ++unexpected_writes;
        return -EIO;
    }
    registers[address] = buffer[0];
    return 0;
}

int main(void)
{
    struct ad9361_rf_phy phy;
    struct ad9361_phy_platform_data pdata;
    struct spi_device spi;
    struct clk clocks[NUM_AD9361_CLKS];
    struct refclk_scale scales[NUM_AD9361_CLKS];
    memset(&phy, 0, sizeof(phy));
    memset(&pdata, 0, sizeof(pdata));
    memset(&spi, 0, sizeof(spi));
    memset(clocks, 0, sizeof(clocks));
    memset(scales, 0, sizeof(scales));
    phy.pdata = &pdata;
    phy.spi = &spi;
    for (unsigned int i = 0; i < NUM_AD9361_CLKS; ++i) {
        phy.clks[i] = &clocks[i];
        phy.ref_clk_scale[i] = &scales[i];
        scales[i].phy = &phy;
        scales[i].spi = &spi;
        scales[i].source = i;
    }
    clocks[RX_REFCLK].rate = clocks[TX_REFCLK].rate = 40000000;
    registers[REG_RX_INTEGER_BYTE_0] = 120;
    registers[REG_TX_INTEGER_BYTE_0] = 120;
    registers[REG_RFPLL_DIVIDERS] = 0x11;
    for (unsigned int i = 0; i < 8; ++i) {
        profiles[i][0] = 140 + i;
        profiles[i][12] = 1;
    }
    const int selections[] = { -1, 0, 3, 7 };
    unsigned int cases = 0, failures = 0;
    for (unsigned int tx = 0; tx < 2; ++tx) {
        int32_t (*get)(struct ad9361_rf_phy *, uint64_t *) =
            ad9361_get_rx_lo_freq;
        uint16_t setup = REG_RX_FAST_LOCK_SETUP;
        if (tx) {
            get = ad9361_get_tx_lo_freq;
            setup = REG_TX_FAST_LOCK_SETUP;
        }
        for (unsigned int cached = 0; cached < 2; ++cached) {
            for (unsigned int i = 0; i < 4; ++i) {
                const int profile = selections[i];
                phy.fastlock.current_profile[tx] = cached;
                registers[setup] = 0;
                uint64_t expected = 1200000000;
                if (profile >= 0) {
                    registers[setup] = (profile << 5) | 1;
                    expected = (1400000000ULL + profile * 10000000ULL);
                }
                struct rfic_state state;
                memset(&state, 0, sizeof(state));
                state.phy = &phy;
                state.frequency_invalid[tx] = profile >= 0;
                const bladerf_channel channel = (bladerf_channel)tx;
                uint64_t frequency = 0;
                ++cases;
                if (!_rfic_cmd_rd_frequency(&state, channel, &frequency) ||
                    frequency != expected) {
                    ++failures;
                }
                frequency = 0;
                const int status = get(&phy, &frequency);
                ++cases;
                if (status != 0 || frequency != expected) {
                    ++failures;
                    printf("tx=%u cached=%u profile=%d status=%d frequency=%llu "
                           "expected=%llu\n", tx, cached, profile, status,
                           (unsigned long long)frequency,
                           (unsigned long long)expected);
                }
            }
        }
        for (unsigned int i = 0; i < 2; ++i) {
            failed_register = setup;
            read_error = -EIO;
            if (i != 0) {
                read_error = -ENODEV;
            }
            uint64_t frequency = 123;
            const int status = get(&phy, &frequency);
            ++cases;
            if (status != read_error || frequency != 123) {
                ++failures;
            }
            struct rfic_state state;
            memset(&state, 0, sizeof(state));
            state.phy = &phy;
            state.frequency_invalid[tx] = true;
            frequency = 123;
            ++cases;
            if (_rfic_cmd_rd_frequency(&state, (bladerf_channel)tx,
                                        &frequency) || frequency != 123) {
                ++failures;
            }
        }
        read_error = 0;
    }
    for (unsigned int tx = 0; tx < 2; ++tx) {
        int32_t (*get)(struct ad9361_rf_phy *, uint64_t *) =
            ad9361_get_rx_lo_freq;
        uint16_t setup = REG_RX_FAST_LOCK_SETUP;
        uint16_t integer = REG_RX_INTEGER_BYTE_0;
        if (tx) {
            get = ad9361_get_tx_lo_freq;
            setup = REG_TX_FAST_LOCK_SETUP;
            integer = REG_TX_INTEGER_BYTE_0;
        }
        registers[integer] = 300 & 0xff;
        registers[integer + 1] = 1;
        registers[REG_RFPLL_DIVIDERS] = 0;
        profiles[3][0] = 300 & 0xff;
        profiles[3][1] = 1;
        profiles[3][12] = 0;
        for (unsigned int fastlock = 0; fastlock < 2; ++fastlock) {
            registers[setup] = 0;
            if (fastlock != 0) {
                registers[setup] = (3 << 5) | 1;
            }
            uint64_t frequency = 0;
            ++cases;
            if (get(&phy, &frequency) != 0 || frequency != 6000000000ULL) {
                ++failures;
            }
            struct rfic_state state;
            memset(&state, 0, sizeof(state));
            state.phy = &phy;
            state.frequency_invalid[tx] = fastlock != 0;
            frequency = 0;
            ++cases;
            if (!_rfic_cmd_rd_frequency(&state, (bladerf_channel)tx,
                                         &frequency) ||
                frequency != 6000000000ULL) {
                ++failures;
            }
        }
        registers[integer] = 120;
        registers[integer + 1] = 0;
    }
    registers[REG_RFPLL_DIVIDERS] = 0x11;
    profiles[3][0] = 143;
    profiles[3][1] = 0;
    profiles[3][12] = 1;
    for (unsigned int tx = 0; tx < 2; ++tx) {
        int32_t (*get)(struct ad9361_rf_phy *, uint64_t *) =
            ad9361_get_rx_lo_freq;
        uint16_t setup = REG_RX_FAST_LOCK_SETUP;
        if (tx) {
            get = ad9361_get_tx_lo_freq;
            setup = REG_TX_FAST_LOCK_SETUP;
        }
        for (unsigned int fastlock = 0; fastlock < 2; ++fastlock) {
            registers[setup] = 0;
            if (fastlock != 0) {
                registers[setup] = (3 << 5) | 1;
            }
            operations = fail_operation = 0;
            uint64_t frequency = 0;
            if (get(&phy, &frequency) != 0) {
                return 1;
            }
            const unsigned int count = operations;
            for (unsigned int removed = 0; removed < 2; ++removed) {
                operation_error = -EIO;
                if (removed != 0) {
                    operation_error = -ENODEV;
                }
                for (unsigned int step = 1; step <= count; ++step) {
                    fail_operation = step;
                    operations = 0;
                    frequency = 123;
                    const int status = get(&phy, &frequency);
                    ++cases;
                    if (status != operation_error || frequency != 123 ||
                        operations != step) {
                        ++failures;
                        printf("io tx=%u fastlock=%u step=%u/%u status=%d "
                               "operations=%u\n", tx, fastlock, step, count,
                               status, operations);
                    }
                    struct rfic_state state;
                    memset(&state, 0, sizeof(state));
                    state.phy = &phy;
                    state.frequency_invalid[tx] = fastlock != 0;
                    operations = 0;
                    frequency = 123;
                    ++cases;
                    if (_rfic_cmd_rd_frequency(&state, (bladerf_channel)tx,
                                                &frequency) ||
                        frequency != 123 || operations != step) {
                        ++failures;
                    }
                }
                fail_operation = 0;
            }
        }
    }
    programming = true;
    for (unsigned int tx = 0; tx < 2; ++tx) {
        const uint16_t setup = tx ? REG_TX_FAST_LOCK_SETUP : REG_RX_FAST_LOCK_SETUP;
        const uint16_t offset = setup - REG_RX_FAST_LOCK_SETUP;
        const uint8_t ready = tx ? TX_SYNTH_READY_MASK : RX_SYNTH_READY_MASK;
        struct clk *pll = phy.clks[tx ? TX_RFPLL : RX_RFPLL];
        for (unsigned int step = 0; step <= 14; ++step) {
            registers[setup] = (3 << 5) | 1;
            registers[REG_RX_PFD_CONFIG + offset] = BYPASS_LD_SYNTH;
            registers[REG_ENSM_CONFIG_2] = ready;
            phy.fastlock.current_profile[tx] = 0;
            pll->rate = 528000000;
            operations = 0;
            fail_operation = step;
            operation_error = -EIO;
            int status = ad9361_fastlock_exit_foreign(&phy, tx);
            int expected = step ? -EIO : 0;
            bool failed = status != expected ||
                          (step == 2 && (operations != 2 ||
                                         phy.fastlock.current_profile[tx] != 4));
            fail_operation = 0;
            ++cases;
            if (failed || (step && ad9361_fastlock_exit_foreign(&phy, tx)) ||
                registers[setup] || phy.fastlock.current_profile[tx] ||
                (!step && pll->rate == 528000000) ||
                (registers[REG_RX_FORCE_ALC + offset] & FORCE_ALC_ENABLE) ||
                (registers[REG_RX_FORCE_VCO_TUNE_1 + offset] & FORCE_VCO_TUNE) ||
                (registers[REG_RX_PFD_CONFIG + offset] & BYPASS_LD_SYNTH) ||
                (registers[REG_ENSM_CONFIG_2] & ready)) {
                printf("exit tx=%u step=%u status=%d rate=%u\n",
                       tx, step, status, pll->rate);
                ++failures;
            }
        }

        registers[setup] = (3 << 5) | 1;
        phy.fastlock.current_profile[tx] = 0;
        for (unsigned int i = 0; i < sizeof(profiles[3]); ++i) {
            profiles[3][i] = 32 * tx + i + 1;
        }
        ++cases;
        if (ad9361_fastlock_store(&phy, tx, 4) != 0 ||
            memcmp(profiles[3], profiles[4], sizeof(profiles[3])) ||
            registers[setup] != ((3 << 5) | 1)) {
            printf("copy active profile tx=%u failed\n", tx);
            ++failures;
        }

        failed_register = REG_RX_FAST_LOCK_PROGRAM_READ + offset;
        read_error = -EIO;
        ++cases;
        if (ad9361_fastlock_store(&phy, tx, 5) != -EIO ||
            phy.fastlock.entry[tx][5].flags) {
            printf("copy profile read error tx=%u failed\n", tx);
            ++failures;
        }
        read_error = 0;
    }
    if (unexpected_writes != 0) {
        ++failures;
    }
    printf("Quick-tune readback: %u/%u passed; unexpected writes=%u\n",
           cases - failures, cases, unexpected_writes);
    return failures != 0;
}
