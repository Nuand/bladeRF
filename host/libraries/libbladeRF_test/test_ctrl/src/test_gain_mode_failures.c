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
#include <errno.h>
#include <stdio.h>

static uint8_t registers[1024];
static unsigned int operations, fail_operation;
static int operation_error;
static bool tx_calibration;
static int calibration_error;
static int retune_error;
static bool retune_mode;
static uint16_t retune_lock_register;
static bool calibration_status;
static bool calibration_poll, failed_poll;
static unsigned int reads_after_failed_poll, calibration_busy_polls;

const char *bladerf_strerror(int error)
{
    return "injected failure";
}

void log_write(bladerf_log_level level, const char *format, ...)
{
}

int __wrap_spi_read(struct spi_device *spi, uint16_t command, uint8_t *buffer,
                    unsigned int length)
{
    if (++operations == fail_operation) {
        return operation_error;
    }
    unsigned int address = command & 0x3ff;
    if (retune_error != 0 && address == retune_lock_register) {
        return retune_error;
    }
    if (calibration_poll && calibration_error == 0 &&
        address == REG_CALIBRATION_CTRL && calibration_busy_polls != 0) {
        --calibration_busy_polls;
        buffer[0] = TX_QUAD_CAL;
        return 0;
    }
    if (calibration_poll && calibration_error != 0 &&
        address == REG_CALIBRATION_CTRL) {
        if (failed_poll) {
            ++reads_after_failed_poll;
        }
        failed_poll = true;
        return calibration_error;
    }
    if (calibration_status && calibration_error != 0 &&
        (address == REG_QUAD_CAL_STATUS_TX1 ||
         address == REG_QUAD_CAL_STATUS_TX2)) {
        return calibration_error;
    }
    for (unsigned int i = 0; i < length; ++i) {
        buffer[i] = registers[address--];
    }
    return 0;
}

int __wrap_spi_write(struct spi_device *spi, uint16_t command,
                     const uint8_t *buffer, unsigned int length)
{
    if (++operations == fail_operation) {
        return operation_error;
    }
    unsigned int address = command & 0x3ff;
    if (tx_calibration && !calibration_status && !calibration_poll &&
        address == REG_CALIBRATION_CTRL &&
        calibration_error != 0) {
        return calibration_error;
    }
    for (unsigned int i = 0; i < length; ++i) {
        registers[address--] = buffer[i];
    }
    if (calibration_poll && (command & 0x3ff) == REG_CALIBRATION_CTRL) {
        failed_poll = false;
        calibration_busy_polls = 2;
    }
    if (tx_calibration && (command & 0x3ff) == REG_CALIBRATION_CTRL) {
        registers[REG_CALIBRATION_CTRL] = 0;
    }
    return 0;
}

uint32_t __real_clk_get_rate(struct ad9361_rf_phy *, struct refclk_scale *);

uint32_t __wrap_clk_get_rate(struct ad9361_rf_phy *phy,
                             struct refclk_scale *clock)
{
    if (retune_mode) {
        return __real_clk_get_rate(phy, clock);
    }
    if (tx_calibration) {
        return 56000000;
    }
    if (clock->source == RX_SAMPL_CLK) {
        return 30720000;
    }
    return 61440000;
}

int main(int argc, char **argv)
{
    struct ad9361_phy_platform_data pdata = { .rx2tx2 = false };
    struct spi_device spi = { .userdata = NULL };
    struct refclk_scale scales[NUM_AD9361_CLKS];
    struct ad9361_rf_phy phy = { .spi = &spi, .pdata = &pdata };
    AD9361_InitParam params = { .gc_rx1_mode = 0 };
    struct bladerf2_board_data data = {
        .phy = &phy, .rfic_init_params = &params,
    };
    struct bladerf dev = { .board_data = &data };
    const uint8_t modes[] = { RF_GAIN_MGC, RF_GAIN_FASTATTACK_AGC,
                             RF_GAIN_SLOWATTACK_AGC, RF_GAIN_HYBRID_AGC };
    const int errors[] = { 0, -EIO, -ENODEV };
    unsigned int cases = 0, failures = 0;
    pdata.gain_ctrl.dec_pow_measuremnt_duration = 16;
    pdata.gain_ctrl.f_agc_dec_pow_measuremnt_duration = 64;
    pdata.gain_ctrl.gain_update_interval_us = 1000;
    for (unsigned int i = 0; i < NUM_AD9361_CLKS; ++i) {
        scales[i].source = i;
        phy.ref_clk_scale[i] = &scales[i];
    }
    if (argc == 2 && strcmp(argv[1], "--retune-errors") == 0) {
        struct clk clocks[NUM_AD9361_CLKS];
        struct clk reference         = { .rate = 40000000 };
        const unsigned int parents[] = {
            EXT_REF_CLK, EXT_REF_CLK, EXT_REF_CLK, BB_REFCLK, BBPLL_CLK,
            ADC_CLK,     R2_CLK,      R1_CLK,      CLKRF_CLK, ADC_CLK,
            DAC_CLK,     T2_CLK,      T1_CLK,      CLKTF_CLK, RX_REFCLK,
            TX_REFCLK,   0,           0,           0,         0,
        };
        const uint32_t rates[] = {
            40000000,  40000000,  40000000,  1000000000, 250000000,
            125000000, 62500000,  31250000,  31250000,   250000000,
            125000000, 62500000,  31250000,  31250000,   450000000,
            460000000, 450000000, 460000000, 450000000,  460000000,
        };
        retune_mode   = true;
        phy.clk_refin = &reference;
        pdata.fdd     = true;
        pdata.rx2tx2  = true;
        for (unsigned int tx = 0; tx < 2; ++tx) {
            const unsigned int source = tx ? TX_RFPLL : RX_RFPLL;
            for (unsigned int error = 0; error < ARRAY_SIZE(errors); ++error) {
                memset(clocks, 0, sizeof(clocks));
                memset(scales, 0, sizeof(scales));
                for (unsigned int i = 0; i < NUM_AD9361_CLKS; ++i) {
                    clocks[i].rate          = rates[i];
                    phy.clks[i]             = &clocks[i];
                    scales[i].source        = i;
                    scales[i].parent_source = parents[i];
                    scales[i].phy           = &phy;
                    scales[i].spi           = &spi;
                    scales[i].mult = scales[i].div = 1;
                }
                phy.current_rx_lo_freq       = 450000000;
                phy.current_tx_lo_freq       = 460000000;
                phy.current_rx_use_tdd_table = false;
                phy.current_tx_use_tdd_table = false;
                memset(registers, 0, sizeof(registers));
                registers[REG_INTEGER_BB_FREQ_WORD]     = 25;
                registers[REG_BBPLL]                    = 2;
                registers[REG_RX_ENABLE_FILTER_CTRL]    = 0xdc;
                registers[REG_TX_ENABLE_FILTER_CTRL]    = 0xdc;
                registers[REG_RX_INTEGER_BYTE_0]        = 180;
                registers[REG_TX_INTEGER_BYTE_0]        = 184;
                registers[REG_RFPLL_DIVIDERS]           = 0x22;
                registers[REG_RX_CP_OVERRANGE_VCO_LOCK] = VCO_LOCK;
                registers[REG_TX_CP_OVERRANGE_VCO_LOCK] = VCO_LOCK;
                retune_lock_register = REG_RX_CP_OVERRANGE_VCO_LOCK;
                if (tx) {
                    retune_lock_register = REG_TX_CP_OVERRANGE_VCO_LOCK;
                }
                retune_error = errors[error];
                operations   = 0;
                int status;
                if (tx) {
                    status = ad9361_set_tx_lo_freq(&phy, 915000000);
                } else {
                    status = ad9361_set_rx_lo_freq(&phy, 915000000);
                }
                bool passed = status == errors[error];
                if (error != 0) {
                    passed &= clocks[source].rate == rates[source];
                }
                const unsigned int initial_operations = operations;
                retune_error                          = 0;
                operations                            = 0;
                int retry;
                if (tx) {
                    retry = ad9361_set_tx_lo_freq(&phy, 915000000);
                } else {
                    retry = ad9361_set_rx_lo_freq(&phy, 915000000);
                }
                const unsigned int retry_operations = operations;
                uint64_t actual                     = 0;
                int readback;
                if (tx) {
                    readback = ad9361_get_tx_lo_freq(&phy, &actual);
                } else {
                    readback = ad9361_get_rx_lo_freq(&phy, &actual);
                }
                passed &= retry == 0 && readback == 0 && actual >= 914999998 &&
                          actual <= 915000002;
                if (error != 0) {
                    passed &= retry_operations > 0;
                }
                ++cases;
                if (!passed) {
                    ++failures;
                }
                const char *result = passed ? "PASS" : "FAIL";
                printf("retune tx=%u error=%d status=%d ops=%u retry=%d "
                       "retry_ops=%u readback=%d actual=%llu %s\n",
                       tx, errors[error], status, initial_operations, retry,
                       retry_operations, readback, (unsigned long long)actual,
                       result);
            }
        }
        printf("retune errors: %u/%u failed\n", failures, cases);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--tracking-errors") == 0) {
        for (unsigned int layout = 0; layout < 3; ++layout) {
            pdata.rx2tx2                 = layout == 0;
            pdata.rx1tx1_mode_use_rx_num = layout == 2 ? 2 : 1;
            for (unsigned int tracking = 0; tracking < 8; ++tracking) {
                unsigned int operation_count = 1;
                for (unsigned int error = 0; error < ARRAY_SIZE(errors);
                     ++error) {
                    for (unsigned int operation = 1;
                         operation <= operation_count; ++operation) {
                        memset(registers, 0, sizeof(registers));
                        operations      = 0;
                        fail_operation  = operation;
                        operation_error = errors[error];
                        if (error == 0) {
                            fail_operation = 0;
                        }
                        const int status = ad9361_tracking_control(
                            &phy, tracking & 1, tracking & 2, tracking & 4);
                        if (error == 0) {
                            operation_count = operations;
                        }
                        bool passed = status == errors[error];
                        if (error == 0) {
                            const uint8_t dc = registers[REG_DC_OFFSET_CONFIG2];
                            const uint8_t quad =
                                registers[REG_CALIBRATION_CONFIG_1];
                            unsigned int expected = 0;
                            if (tracking & 4) {
                                if (pdata.rx2tx2) {
                                    expected = ENABLE_TRACKING_MODE_CH1 |
                                               ENABLE_TRACKING_MODE_CH2;
                                } else if (layout == 1) {
                                    expected = ENABLE_TRACKING_MODE_CH1;
                                } else {
                                    expected = ENABLE_TRACKING_MODE_CH2;
                                }
                            }
                            passed &=
                                !!(dc & ENABLE_BB_DC_OFFSET_TRACKING) ==
                                    !!(tracking & 1) &&
                                !!(dc & ENABLE_RF_OFFSET_TRACKING) ==
                                    !!(tracking & 2) &&
                                (quad & (ENABLE_TRACKING_MODE_CH1 |
                                         ENABLE_TRACKING_MODE_CH2)) == expected;
                        }
                        ++cases;
                        if (!passed) {
                            ++failures;
                            printf("tracking layout=%u flags=%u error=%d "
                                   "operation=%u status=%d FAIL\n",
                                   layout, tracking, errors[error], operation,
                                   status);
                        }
                        if (error == 0) {
                            break;
                        }
                    }
                }
            }
        }
        printf("tracking access: %u/%u failed\n", failures, cases);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--gain-errors") == 0) {
        const unsigned int attenuation_regs[] = {
            REG_TX1_ATTEN_1,
            REG_TX2_ATTEN_1,
        };
        ad9361_init_gain_tables(&phy);
        for (unsigned int layout = 0; layout < 4; ++layout) {
            pdata.rx2tx2                 = layout == 0 || layout == 3;
            pdata.rx1tx1_mode_use_rx_num = layout == 2 ? 2 : 1;
            pdata.rx1tx1_mode_use_tx_num = layout == 2 ? 2 : 1;
            for (unsigned int channel = 0; channel < 2; ++channel) {
                if (!pdata.rx2tx2 && channel != 0) {
                    continue;
                }
                for (unsigned int direction = 0; direction < 2; ++direction) {
                    for (unsigned int get = 0; get < 2; ++get) {
                        if (layout == 3 &&
                            (channel != 0 || direction != 1 || get)) {
                            continue;
                        }
                        unsigned int mode_count = 1;
                        if (get && !direction) {
                            mode_count = 4;
                        }
                        for (unsigned int mode = 0; mode < mode_count; ++mode) {
                            unsigned int operation_count = 1;
                            for (unsigned int error = 0;
                                 error < ARRAY_SIZE(errors); ++error) {
                                for (unsigned int operation = 1;
                                     operation <= operation_count;
                                     ++operation) {
                                    memset(registers, 0, sizeof(registers));
                                    registers[REG_RX_ENABLE_FILTER_CTRL] = 0xc0;
                                    registers[REG_AGC_CONFIG_1] =
                                        mode | mode << 2;
                                    registers[REG_FAST_ATTACK_STATE] =
                                        FAST_ATK_GAIN_LOCKED |
                                        FAST_ATK_GAIN_LOCKED << 4;
                                    registers[REG_GAIN_RX1] = 9;
                                    registers[REG_GAIN_RX2] = 9;
                                    const unsigned int physical =
                                        ad9361_1rx1tx_channel_map(
                                            &phy, direction, channel + 1) -
                                        1;
                                    registers[attenuation_regs[physical] - 1] =
                                        80;
                                    operations      = 0;
                                    fail_operation  = operation;
                                    operation_error = errors[error];
                                    if (error == 0) {
                                        fail_operation = 0;
                                    }
                                    uint32_t atten = 0;
                                    int32_t gain   = 0;
                                    int status;
                                    if (direction) {
                                        if (layout == 3) {
                                            status = ad9361_set_tx_atten(
                                                &phy, 20000, true, true, true);
                                        } else if (get) {
                                            status = ad9361_get_tx_attenuation(
                                                &phy, channel, &atten);
                                        } else {
                                            status = ad9361_set_tx_attenuation(
                                                &phy, channel, 20000);
                                        }
                                    } else if (get) {
                                        status = ad9361_get_rx_rf_gain(
                                            &phy, channel, &gain);
                                    } else {
                                        status = ad9361_set_rx_rf_gain(
                                            &phy, channel, 10);
                                    }
                                    if (error == 0) {
                                        operation_count = operations;
                                    }
                                    bool passed = status == errors[error];
                                    if (get && error == 0) {
                                        if (direction) {
                                            passed &= atten == 20000;
                                        } else {
                                            passed &= gain == 10;
                                        }
                                    }
                                    ++cases;
                                    if (!passed) {
                                        ++failures;
                                        printf(
                                            "gain layout=%u ch=%u tx=%u get=%u "
                                            "mode=%u error=%d operation=%u "
                                            "status=%d gain=%d atten=%u FAIL\n",
                                            layout, channel, direction, get,
                                            mode, errors[error], operation,
                                            status, gain, atten);
                                    }
                                    if (error == 0) {
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        printf("gain access: %u/%u failed\n", failures, cases);
        return failures != 0;
    }
    if (argc == 2 &&
        (strcmp(argv[1], "--tx-calibration-errors") == 0 ||
         strcmp(argv[1], "--tx-calibration-status") == 0 ||
         strcmp(argv[1], "--tx-calibration-poll") == 0)) {
        calibration_status = strcmp(argv[1], "--tx-calibration-status") == 0;
        calibration_poll = strcmp(argv[1], "--tx-calibration-poll") == 0;
        tx_calibration = true;
        phy.current_rx_bw_Hz = 56000000;
        phy.current_tx_bw_Hz = 56000000;
        for (unsigned int i = 0; i < ARRAY_SIZE(errors); ++i) {
            memset(registers, 0, sizeof(registers));
            registers[REG_QUAD_CAL_STATUS_TX1] = TX1_LO_CONV | TX1_SSB_CONV;
            registers[REG_QUAD_CAL_STATUS_TX2] = TX1_LO_CONV | TX1_SSB_CONV;
            phy.last_tx_quad_cal_phase = 31;
            if (calibration_status || calibration_poll) {
                phy.last_tx_quad_cal_phase = 0xff;
            }
            operations = 0;
            calibration_error = errors[i];
            failed_poll = false;
            reads_after_failed_poll = 0;
            const int result = ad9361_do_calib(&phy, TX_QUAD_CAL, -1);
            printf("TX calibration error=%d result=%d operations=%u\n",
                   errors[i], result, operations);
            if (calibration_poll && reads_after_failed_poll != 0) {
                ++failures;
                printf("continued polling after SPI failure: %u reads FAIL\n",
                       reads_after_failed_poll);
            }
            if (calibration_status && errors[i] != 0 &&
                phy.last_tx_quad_cal_phase != 0xff) {
                ++failures;
                printf("failed status read cached phase=%u FAIL\n",
                       phy.last_tx_quad_cal_phase);
            }
            if (errors[i] == 0 && result != 0) {
                ++failures;
            }
        }
        return failures != 0;
    }
    for (unsigned int layout = 0; layout < 3; ++layout) {
        pdata.rx2tx2 = layout == 0;
        pdata.rx1tx1_mode_use_rx_num = layout;
        if (layout == 0) {
            pdata.rx1tx1_mode_use_rx_num = 1;
        }
        for (unsigned int channel = 0; channel < 2; ++channel) {
            if (!pdata.rx2tx2 && channel != 0) {
                continue;
            }
            const unsigned int physical = ad9361_1rx1tx_channel_map(
                &phy, false, channel + 1) - 1;
            for (unsigned int mode = 0; mode < ARRAY_SIZE(modes); ++mode) {
                for (unsigned int host = 0; host < 2; ++host) {
                    bool valid;
                    const bladerf_gain_mode request =
                        gainmode_ad9361_to_bladerf(modes[mode], &valid);
                    unsigned int operation_count = 1;
                    for (unsigned int error = 0; error < ARRAY_SIZE(errors);
                         ++error) {
                        for (unsigned int operation = 1;
                             operation <= operation_count; ++operation) {
                            memset(registers, 0, sizeof(registers));
                            const uint8_t previous = modes[mode] == RF_GAIN_MGC;
                            phy.agc_mode[0] = phy.agc_mode[1] = previous;
                            registers[REG_AGC_CONFIG_1] = previous | previous << 2;
                            registers[REG_RX_ENABLE_FILTER_CTRL] = 0xc0;
                            operations = 0;
                            fail_operation = operation;
                            operation_error = errors[error];
                            if (error == 0) {
                                fail_operation = 0;
                            }
                            int status;
                            if (host) {
                                status = _rfic_host_set_gain_mode(&dev,
                                    BLADERF_CHANNEL_RX(channel), request);
                            } else {
                                status = ad9361_set_rx_gain_control_mode(
                                    &phy, channel, modes[mode]);
                            }
                            if (error == 0) {
                                operation_count = operations;
                            }
                            const uint8_t applied =
                                (registers[REG_AGC_CONFIG_1] >> (physical * 2)) & 3;
                            uint8_t reported = 0xff;
                            ad9361_get_rx_gain_control_mode(&phy, channel,
                                                            &reported);
                            bool passed =
                                (status != 0) == (error != 0) &&
                                (host || status == errors[error]) &&
                                reported == applied &&
                                phy.agc_mode[channel] == applied;
                            fail_operation = 0;
                            int retry_status;
                            if (host) {
                                retry_status = _rfic_host_set_gain_mode(&dev,
                                    BLADERF_CHANNEL_RX(channel), request);
                            } else {
                                retry_status = ad9361_set_rx_gain_control_mode(
                                    &phy, channel, modes[mode]);
                            }
                            ad9361_get_rx_gain_control_mode(&phy, channel,
                                                            &reported);
                            unsigned int duration = 0;
                            if (modes[mode] == RF_GAIN_FASTATTACK_AGC ||
                                previous == RF_GAIN_FASTATTACK_AGC) {
                                duration = 2;
                            }
                            passed &= retry_status == 0 &&
                                reported == modes[mode] &&
                                phy.agc_mode[channel] == modes[mode] &&
                                ((registers[REG_AGC_CONFIG_1] >>
                                  (physical * 2)) & 3) == modes[mode] &&
                                (registers[REG_RX_ENABLE_FILTER_CTRL] &
                                 RX_CHANNEL_ENABLE(physical + 1)) != 0 &&
                                (registers[REG_DEC_POWER_MEASURE_DURATION_0] &
                                 DEC_POWER_MEASUREMENT_DURATION(~0)) == duration;
                            ++cases;
                            if (!passed) {
                                ++failures;
                                printf("gain mode layout=%u ch=%u mode=%u host=%u "
                                       "error=%d operation=%u status=%d "
                                       "cached=%u applied=%u FAIL\n",
                                       layout, channel, modes[mode], host,
                                       errors[error], operation, status,
                                       reported, applied);
                            }
                            if (error == 0) {
                                break;
                            }
                        }
                    }
                }
            }
        }
    }
    printf("gain mode failures: %u/%u failed\n", failures, cases);
    return failures != 0;
}
