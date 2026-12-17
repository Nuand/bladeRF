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

#include "board/bladerf2/common.h"

static int fir_enable_status;
static uint32_t rffe_register, retuned_route;
static int test_tx_fir_config(struct ad9361_rf_phy *phy, AD9361_TXFIRConfig config)
{
    return 0;
}

static int test_rx_fir_config(struct ad9361_rf_phy *phy, AD9361_RXFIRConfig config)
{
    return 0;
}

static int test_fir_enable(struct ad9361_rf_phy *phy, uint8_t enable)
{
    rffe_register |= retuned_route;
    return fir_enable_status;
}


#define ad9361_set_tx_fir_config test_tx_fir_config
#define ad9361_set_rx_fir_config test_rx_fir_config
#define ad9361_set_tx_fir_en_dis test_fir_enable
#define ad9361_set_rx_fir_en_dis test_fir_enable
#include "board/bladerf2/rfic_host.c"
#undef ad9361_set_tx_fir_config
#undef ad9361_set_rx_fir_config
#undef ad9361_set_tx_fir_en_dis
#undef ad9361_set_rx_fir_en_dis
#include <errno.h>
#include <stdio.h>

static uint8_t registers[1024];
static unsigned int operations, fail_operation;
static int operation_error;
static bool tx_calibration;
static int calibration_error;
static int retune_error;
static int bandwidth_error;
static uint16_t bandwidth_register;
static unsigned int bandwidth_read_count, bandwidth_read_occurrence;
static unsigned int bandwidth_write_count, bandwidth_write_occurrence;
static bool bandwidth_recovery;
static uint64_t spi_trace;
static bool retune_mode;
static uint16_t retune_lock_register;
static bool calibration_status;
static bool calibration_poll, failed_poll;
static unsigned int reads_after_failed_poll, calibration_busy_polls;

static uint16_t backend_command;
static uint64_t backend_data;

static unsigned int rffe_writes;
static unsigned int fail_rffe_write = 1;
static unsigned int restore_errors;

static int tx_range(struct bladerf *dev, bladerf_channel ch,
                    const struct bladerf_range **range)
{
    *range = &bladerf2_tx_frequency_range;
    return 0;
}

static int select_band(struct bladerf *dev, bladerf_channel ch,
                       bladerf_frequency frequency)
{
    return 0;
}

static int read_rffe(struct bladerf *dev, uint32_t *value)
{
    *value = rffe_register;
    return 0;
}

static int write_rffe(struct bladerf *dev, uint32_t value)
{
    rffe_register = value;
    if (++rffe_writes == fail_rffe_write) {
        rffe_register ^= (1u << RFFE_CONTROL_ENABLE);
        return BLADERF_ERR_TIMEOUT;
    }
    return 0;
}

int __real_spi_read(struct spi_device *, uint16_t, uint8_t *, unsigned int);
int __real_spi_write(struct spi_device *, uint16_t, const uint8_t *, unsigned int);

static int spi_backend_read(struct bladerf *dev, uint16_t command, uint64_t *data)
{
    ++operations;
    backend_command = command;
    if (operation_error == 0) {
        *data = backend_data;
    }
    return operation_error;
}

static int spi_backend_write(struct bladerf *dev, uint16_t command, uint64_t data)
{
    ++operations;
    backend_command = command;
    backend_data = data;
    return operation_error;
}

const char *bladerf_strerror(int error)
{
    return "injected failure";
}

void log_write(bladerf_log_level level, const char *format, ...)
{
    if (level == BLADERF_LOG_LEVEL_ERROR && strstr(format, "TX SPDT restoration") != NULL) {
        ++restore_errors;
    }
}

int __wrap_spi_read(struct spi_device *spi, uint16_t command, uint8_t *buffer,
                    unsigned int length)
{
    spi_trace = (spi_trace ^ command) * 1099511628211ULL;
    if (++operations == fail_operation) {
        return operation_error;
    }
    unsigned int address = command & 0x3ff;
    if (bandwidth_error != 0 && bandwidth_read_occurrence != 0 &&
        address == bandwidth_register &&
        ++bandwidth_read_count == bandwidth_read_occurrence) {
        return bandwidth_error;
    }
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
        spi_trace = (spi_trace ^ buffer[i]) * 1099511628211ULL;
    }
    return 0;
}

int __wrap_spi_write(struct spi_device *spi, uint16_t command,
                     const uint8_t *buffer, unsigned int length)
{
    spi_trace = (spi_trace ^ command) * 1099511628211ULL;
    if (++operations == fail_operation) {
        return operation_error;
    }
    unsigned int address = command & 0x3ff;
    if (bandwidth_error != 0 && bandwidth_read_occurrence == 0 &&
        address == bandwidth_register &&
        (!bandwidth_recovery || address != REG_CALIBRATION_CTRL ||
         (buffer[0] & TX_QUAD_CAL) != 0) &&
        (bandwidth_write_occurrence == 0 ||
         ++bandwidth_write_count == bandwidth_write_occurrence)) {
        return bandwidth_error;
    }
    if (tx_calibration && !calibration_status && !calibration_poll &&
        address == REG_CALIBRATION_CTRL &&
        calibration_error != 0) {
        return calibration_error;
    }
    for (unsigned int i = 0; i < length; ++i) {
        registers[address--] = buffer[i];
        spi_trace = (spi_trace ^ buffer[i]) * 1099511628211ULL;
    }
    if (bandwidth_recovery && (command & 0x3ff) == REG_ENSM_CONFIG_1) {
        if (buffer[0] & FORCE_TX_ON) {
            registers[REG_STATE] = ENSM_STATE_FDD;
        } else if (buffer[0] & FORCE_RX_ON) {
            registers[REG_STATE] = ENSM_STATE_RX;
        } else if (buffer[0] & (FORCE_ALERT_STATE | TO_ALERT)) {
            registers[REG_STATE] = ENSM_STATE_ALERT;
        }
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
    const struct backend_fns switches = {
        .rffe_control_read = read_rffe,
        .rffe_control_write = write_rffe,
    };
    {
        const uint32_t routes = (1u << RFFE_CONTROL_TX_SPDT_1) |
                                (2u << RFFE_CONTROL_TX_SPDT_2);
        dev.backend = &switches;
        rffe_register = routes;
        int status = _rfic_host_set_filter(&dev, BLADERF_CHANNEL_RX(0),
                                           BLADERF_RFIC_RXFIR_DEC2,
                                           BLADERF_RFIC_TXFIR_INT2);
        if (status != BLADERF_ERR_TIMEOUT || rffe_writes != 2 ||
            rffe_register != (routes | (1u << RFFE_CONTROL_ENABLE))) {
            fprintf(stderr, "Failed to restore TX routing after lost acknowledgment\n");
            return 1;
        }
        for (unsigned int i = 0; i < 9; ++i) {
            bool tx = (i & 1) != 0;
            bool fail_fir = (i & 2) != 0;
            bool fail_restore = (i & 4) != 0;
            fir_enable_status = fail_fir ? -EIO : 0;
            fail_rffe_write = fail_restore ? 2 : 0;
            int expected = fail_restore ? BLADERF_ERR_TIMEOUT : 0;
            if (fail_fir) {
                expected = errno_ad9361_to_bladerf(fir_enable_status);
            }
            rffe_writes = restore_errors = 0;
            rffe_register = routes;
            if (i == 8) {
                retuned_route = (RFFE_CONTROL_SPDT_HIGHBAND << RFFE_CONTROL_TX_SPDT_1) |
                                (RFFE_CONTROL_SPDT_HIGHBAND << RFFE_CONTROL_TX_SPDT_2) |
                                (1u << RFFE_CONTROL_ENABLE);
            }
            data.txfir = BLADERF_RFIC_TXFIR_BYPASS;
            data.rxfir = BLADERF_RFIC_RXFIR_BYPASS;
            bladerf_channel ch = tx ? BLADERF_CHANNEL_TX(0) : BLADERF_CHANNEL_RX(0);
            status = _rfic_host_set_filter(&dev, ch, BLADERF_RFIC_RXFIR_DEC2,
                                           BLADERF_RFIC_TXFIR_INT2);
            if (retuned_route && rffe_register != retuned_route) {
                fprintf(stderr, "TX retune overwritten during FIR calibration\n");
                return 1;
            }
            unsigned int expected_writes = retuned_route ? 1 : 2;
            if (status != expected || rffe_writes != expected_writes ||
                restore_errors != (unsigned int)(fail_fir && fail_restore) ||
                (data.txfir == BLADERF_RFIC_TXFIR_INT2) != (tx && !fail_fir) ||
                (data.rxfir == BLADERF_RFIC_RXFIR_DEC2) != (!tx && !fail_fir)) {
                fprintf(stderr, "FIR restoration case %u failed: status %d expected %d\n",
                        i, status, expected);
                return 1;
            }
        }
        dev.backend = NULL;
    }
    pdata.gain_ctrl.dec_pow_measuremnt_duration = 16;
    pdata.gain_ctrl.f_agc_dec_pow_measuremnt_duration = 64;
    pdata.gain_ctrl.gain_update_interval_us = 1000;
    for (unsigned int i = 0; i < NUM_AD9361_CLKS; ++i) {
        scales[i].source = i;
        phy.ref_clk_scale[i] = &scales[i];
    }
    if (argc == 2 && strcmp(argv[1], "--spi-disconnect") == 0) {
        const struct backend_fns backend = {
            .ad9361_spi_read = spi_backend_read,
            .ad9361_spi_write = spi_backend_write,
        };
        const unsigned int lengths[] = {1, 4, 8};
        const uint64_t words[] = {
            0x1200000000000000ULL, 0x1234567800000000ULL,
            0x123456789abcdef0ULL,
        };
        const uint8_t bytes[] = {0x12, 0x34, 0x56, 0x78,
                                 0x9a, 0xbc, 0xde, 0xf0};
        const int io_errors[] = {
            0, BLADERF_ERR_IO, BLADERF_ERR_TIMEOUT, BLADERF_ERR_NODEV,
        };
        dev.backend = &backend;
        spi.userdata = &dev;
        for (unsigned int write = 0; write < 2; ++write) {
            for (unsigned int length = 0; length < ARRAY_SIZE(lengths);
                 ++length) {
                for (unsigned int error = 0; error < ARRAY_SIZE(io_errors);
                     ++error) {
                    uint8_t actual[8], expected[8];
                    memset(actual, 0xa5, sizeof(actual));
                    memcpy(expected, actual, sizeof(expected));
                    if (io_errors[error] == 0) {
                        memcpy(expected, bytes, lengths[length]);
                    }
                    dev.invalidated = false;
                    operation_error = io_errors[error];
                    operations = 0;
                    backend_data = words[2];
                    uint16_t command =
                        AD_ADDR(0x123) | AD_CNT(lengths[length]);
                    int status;
                    if (write) {
                        command |= AD_WRITE;
                        status = __real_spi_write(&spi, command, bytes,
                                                  lengths[length]);
                    } else {
                        status = __real_spi_read(&spi, command, actual,
                                                 lengths[length]);
                    }
                    const int expected_status =
                        io_errors[error] == 0 ? 0 : -EIO;
                    bool passed = status == expected_status &&
                        operations == 1 && backend_command == command &&
                        dev.invalidated ==
                            (io_errors[error] == BLADERF_ERR_NODEV);
                    if (write) {
                        passed &= backend_data == words[length];
                    } else {
                        passed &=
                            memcmp(actual, expected, sizeof(actual)) == 0;
                    }
                    ++cases;
                    if (!passed) {
                        ++failures;
                        printf("SPI write=%u len=%u backend=%d status=%d "
                               "invalidated=%u FAIL\n", write, lengths[length],
                               io_errors[error], status, dev.invalidated);
                    }
                }
            }
        }
        printf("SPI disappearance: %u/%u failed\n", failures, cases);
        return failures != 0;
    }
    if (argc == 2 &&
        (strcmp(argv[1], "--retune-errors") == 0 ||
         strcmp(argv[1], "--bandwidth-errors") == 0 ||
         strcmp(argv[1], "--bandwidth-calibration-errors") == 0 ||
         strcmp(argv[1], "--bandwidth-recovery-errors") == 0 ||
         strcmp(argv[1], "--bandwidth-state-errors") == 0 ||
         strcmp(argv[1], "--sample-clock-errors") == 0 ||
         strcmp(argv[1], "--sample-clock-recovery") == 0)) {
        const bool sample_recovery =
            strcmp(argv[1], "--sample-clock-recovery") == 0;
        const bool sample_clock =
            strcmp(argv[1], "--sample-clock-errors") == 0 || sample_recovery;
        const bool bandwidth_state =
            strcmp(argv[1], "--bandwidth-state-errors") == 0;
        bandwidth_recovery =
            strcmp(argv[1], "--bandwidth-recovery-errors") == 0 || bandwidth_state;
        const bool calibration =
            strcmp(argv[1], "--bandwidth-calibration-errors") == 0;
        const bool bandwidth =
            strcmp(argv[1], "--bandwidth-errors") == 0 || calibration ||
            bandwidth_recovery;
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
                if (sample_clock) {
                    const struct {
                        unsigned int source;
                        uint32_t rate;
                        uint16_t address;
                        unsigned int read, write;
                    } targets[] = {
                        {BBPLL_CLK, 800000000, REG_CH_1_OVERFLOW, 1, 0},
                        {BBPLL_CLK, 1000000000, REG_CH_1_OVERFLOW, 1, 0},
                        {ADC_CLK, 125000000, REG_BBPLL, 0, 0},
                        {R2_CLK, 250000000, REG_RX_ENABLE_FILTER_CTRL, 0, 0},
                        {R1_CLK, 125000000, REG_RX_ENABLE_FILTER_CTRL, 0, 0},
                        {CLKRF_CLK, 62500000, REG_RX_ENABLE_FILTER_CTRL, 0, 0},
                        {RX_SAMPL_CLK, 15625000, REG_RX_ENABLE_FILTER_CTRL, 0, 0},
                        {DAC_CLK, 125000000, REG_BBPLL, 0, 0},
                        {T2_CLK, 250000000, REG_TX_ENABLE_FILTER_CTRL, 0, 0},
                        {T1_CLK, 125000000, REG_TX_ENABLE_FILTER_CTRL, 0, 0},
                        {CLKTF_CLK, 62500000, REG_TX_ENABLE_FILTER_CTRL, 0, 0},
                        {TX_SAMPL_CLK, 15625000, REG_TX_ENABLE_FILTER_CTRL, 0, 0},
                        {BBPLL_CLK, 800000000, REG_CP_CURRENT, 0, 1},
                        {BBPLL_CLK, 800000000, REG_LOOP_FILTER_3, 0, 1},
                        {BBPLL_CLK, 800000000, REG_VCO_CTRL, 0, 1},
                        {BBPLL_CLK, 800000000, REG_SDM_CTRL, 0, 1},
                        {BBPLL_CLK, 800000000, REG_INTEGER_BB_FREQ_WORD, 0, 1},
                        {BBPLL_CLK, 800000000, REG_FRACT_BB_FREQ_WORD_3, 0, 1},
                        {BBPLL_CLK, 800000000, REG_FRACT_BB_FREQ_WORD_2, 0, 1},
                        {BBPLL_CLK, 800000000, REG_FRACT_BB_FREQ_WORD_1, 0, 1},
                        {BBPLL_CLK, 800000000, REG_SDM_CTRL_1, 0, 1},
                        {BBPLL_CLK, 800000000, REG_SDM_CTRL_1, 0, 2},
                        {BBPLL_CLK, 800000000, REG_VCO_PROGRAM_1, 0, 1},
                        {BBPLL_CLK, 800000000, REG_VCO_PROGRAM_2, 0, 1},
                        {BBPLL_CLK, 800000000, REG_VCO_PROGRAM_2, 0, 2},
                    };
                    tx_calibration = true;
                    phy.bbpll_initialized = sample_recovery;
                    phy.bypass_rx_fir = phy.bypass_tx_fir = true;
                    phy.rx_fir_dec = phy.tx_fir_int = 1;
                    phy.current_rx_bw_Hz = phy.current_tx_bw_Hz = 18000000;
                    pdata.port_ctrl.pp_conf[2] = LVDS_MODE;
                    pdata.auxadc_ctrl.auxadc_clock_rate = 40000000;
                    pdata.auxadc_ctrl.auxadc_decimation = 256;
                    pdata.auxadc_ctrl.temp_sensor_decimation = 256;
                    registers[REG_CH_1_OVERFLOW] = BBPLL_LOCK;
                    registers[REG_STATE] = ENSM_STATE_FDD;
                    registers[REG_RX_BBF_R2346] = 1;
                    registers[REG_RX_BBF_C3_MSB] = 8;
                    registers[REG_QUAD_CAL_STATUS_TX1] = TX1_LO_CONV | TX1_SSB_CONV;
                    registers[REG_QUAD_CAL_STATUS_TX2] = TX1_LO_CONV | TX1_SSB_CONV;
                    const struct ad9361_rf_phy initial = phy;
                    struct clk initial_clocks[NUM_AD9361_CLKS];
                    struct refclk_scale initial_scales[NUM_AD9361_CLKS];
                    uint8_t initial_registers[1024];
                    memcpy(initial_clocks, clocks, sizeof(clocks));
                    memcpy(initial_scales, scales, sizeof(scales));
                    memcpy(initial_registers, registers, sizeof(registers));
                    for (unsigned int target = 0; target <= ARRAY_SIZE(targets);
                         ++target) {
                        if (tx != 0 && target != 0) {
                            continue;
                        }
                        phy = initial;
                        memcpy(clocks, initial_clocks, sizeof(clocks));
                        memcpy(scales, initial_scales, sizeof(scales));
                        memcpy(registers, initial_registers, sizeof(registers));
                        unsigned int source = BBPLL_CLK;
                        uint32_t rate = 20000000;
                        bandwidth_register = REG_CH_1_OVERFLOW;
                        bandwidth_read_occurrence = 1;
                        bandwidth_write_occurrence = 0;
                        if (target != 0) {
                            source = targets[target - 1].source;
                            rate = targets[target - 1].rate;
                            bandwidth_register = targets[target - 1].address;
                            bandwidth_read_occurrence = targets[target - 1].read;
                            bandwidth_write_occurrence = targets[target - 1].write;
                        }
                        if (sample_recovery && target != 0 &&
                            (source != BBPLL_CLK || rate == rates[source])) {
                            continue;
                        }
                        bandwidth_read_count = bandwidth_write_count = 0;
                        bandwidth_error = errors[error];
                        operations = 0;
                        int status;
                        if (target != 0) {
                            status = clk_set_rate(&phy, &scales[source], rate);
                        } else if (tx) {
                            status = ad9361_set_tx_sampling_freq(&phy, rate);
                        } else {
                            status = ad9361_set_rx_sampling_freq(&phy, rate);
                        }
                        bool passed = status == errors[error];
                        if (error != 0) {
                            passed &= clocks[source].rate == rates[source];
                            if (source == BBPLL_CLK) {
                                passed &= !phy.bbpll_initialized;
                            }
                        }
                        const unsigned int initial_operations = operations;
                        bandwidth_error = 0;
                        operations = 0;
                        uint32_t retry_rate = rate;
                        if (sample_recovery) {
                            retry_rate = rates[source];
                            if (target == 0) {
                                retry_rate = rates[RX_SAMPL_CLK];
                            }
                        }
                        int retry;
                        if (target != 0) {
                            retry = clk_set_rate(&phy, &scales[source], retry_rate);
                        } else if (tx) {
                            retry = ad9361_set_tx_sampling_freq(&phy, retry_rate);
                        } else {
                            retry = ad9361_set_rx_sampling_freq(&phy, retry_rate);
                        }
                        const unsigned int retry_operations = operations;
                        passed &= retry == 0;
                        if (target == 0) {
                            unsigned int sample_source = RX_SAMPL_CLK;
                            if (tx) {
                                sample_source = TX_SAMPL_CLK;
                            }
                            passed &= __real_clk_get_rate(
                                &phy, &scales[sample_source]) == retry_rate;
                        } else if (sample_recovery) {
                            passed &= __real_clk_get_rate(
                                &phy, &scales[source]) == retry_rate;
                        }
                        if (error != 0) {
                            passed &= retry_operations > 0;
                        }
                        ++cases;
                        if (!passed) {
                            ++failures;
                        }
                        printf("sample clock tx=%u target=%u error=%d status=%d "
                               "ops=%u retry=%d retry_ops=%u %s\n", tx, target,
                               errors[error], status, initial_operations, retry,
                               retry_operations, passed ? "PASS" : "FAIL");
                    }
                    continue;
                }
                if (bandwidth) {
                    if (error != 0) {
                        continue;
                    }
                    int32_t (*set_bandwidth)(struct ad9361_rf_phy *, uint32_t) =
                        ad9361_set_rx_rf_bandwidth;
                    if (tx) {
                        set_bandwidth = ad9361_set_tx_rf_bandwidth;
                    }
                    struct bandwidth_fault {
                        uint16_t address;
                        unsigned int read_occurrence;
                        unsigned int write_occurrence;
                    };
                    const struct bandwidth_fault write_targets[] = {
                        {REG_RX_BBF_TUNE_DIVIDE, 0, 0}, {REG_RX_BBF_TUNE_CONFIG, 0, 0},
                        {REG_RX_BBBW_MHZ, 0, 0}, {REG_RX_BBBW_KHZ, 0, 0},
                        {REG_RX_MIX_LO_CM, 0, 0}, {REG_RX_MIX_GM_CONFIG, 0, 0},
                        {REG_RX1_TUNE_CTRL, 0, 0}, {REG_RX2_TUNE_CTRL, 0, 0},
                        {REG_TX_BBF_TUNE_DIVIDER, 0, 0}, {REG_TX_BBF_TUNE_MODE, 0, 0},
                        {REG_TX_TUNE_CTRL, 0, 0},
                    };
                    const struct bandwidth_fault calibration_targets[] = {
                        {REG_RX_TIA_CONFIG, 0, 0}, {REG_TIA1_C_LSB, 0, 0},
                        {REG_TIA1_C_MSB, 0, 0}, {REG_TIA2_C_LSB, 0, 0},
                        {REG_TIA2_C_MSB, 0, 0},
                        {REG_RX_BBF_C3_MSB, 1, 0}, {REG_RX_BBF_C3_LSB, 1, 0},
                        {REG_RX_BBF_R2346, 1, 0},
                        {REG_RX_BBF_C3_MSB, 2, 0}, {REG_RX_BBF_C3_LSB, 2, 0},
                        {REG_RX_BBF_R2346, 2, 0},
                    };
                    const struct bandwidth_fault tx_targets[] = {
                        {REG_KEXP_2, 0, 0}, {REG_QUAD_CAL_COUNT, 0, 0},
                        {REG_KEXP_1, 0, 0}, {REG_MAG_FTEST_THRESH, 0, 0},
                        {REG_MAG_FTEST_THRESH_2, 0, 0},
                        {REG_TX_QUAD_FULL_LMT_GAIN, 0, 0},
                        {REG_QUAD_SETTLE_COUNT, 0, 0},
                        {REG_TX_QUAD_LPF_GAIN, 0, 0},
                        {REG_QUAD_CAL_NCO_FREQ_PHASE_OFFSET, 0, 0},
                        {REG_QUAD_CAL_CTRL, 0, 0},
                        {REG_CALIBRATION_CTRL, 0, 0},
                        {REG_PARALLEL_PORT_CONF_2, 0, 0},
                        {REG_PARALLEL_PORT_CONF_2, 1, 0},
                        {REG_INVERT_BITS, 0, 0}, {REG_INVERT_BITS, 1, 0},
                        {REG_RX_BBF_TUNE_DIVIDE, 0, 3},
                        {REG_CALIBRATION_CONFIG_2, 0, 1},
                        {REG_CALIBRATION_CONFIG_2, 0, 0},
                        {REG_CALIBRATION_CONFIG_2, 0, 2},
                    };
                    struct bandwidth_fault recovery_targets[
                        ARRAY_SIZE(write_targets) +
                        ARRAY_SIZE(calibration_targets) + ARRAY_SIZE(tx_targets)];
                    memcpy(recovery_targets, write_targets, sizeof(write_targets));
                    memcpy(recovery_targets + ARRAY_SIZE(write_targets),
                           calibration_targets, sizeof(calibration_targets));
                    memcpy(recovery_targets + ARRAY_SIZE(write_targets) +
                               ARRAY_SIZE(calibration_targets),
                           tx_targets, sizeof(tx_targets));
                    const struct bandwidth_fault *targets = write_targets;
                    unsigned int target_count = ARRAY_SIZE(write_targets);
                    if (calibration) {
                        targets = calibration_targets;
                        target_count = ARRAY_SIZE(calibration_targets);
                    }
                    if (bandwidth_recovery) {
                        targets = recovery_targets;
                        target_count = ARRAY_SIZE(recovery_targets);
                    }
                    tx_calibration                     = true;
                    phy.current_rx_bw_Hz               = 16000000;
                    phy.current_tx_bw_Hz               = 18000000;
                    phy.last_tx_quad_cal_phase         = 0xff;
                    registers[REG_STATE]               = ENSM_STATE_FDD;
                    registers[REG_ENSM_CONFIG_1]       = FORCE_TX_ON;
                    registers[REG_RX_BBF_R2346]        = 1;
                    registers[REG_RX_BBF_C3_MSB]       = 8;
                    registers[REG_QUAD_CAL_STATUS_TX1] = TX1_LO_CONV | TX1_SSB_CONV;
                    registers[REG_QUAD_CAL_STATUS_TX2] = TX1_LO_CONV | TX1_SSB_CONV;
                    bandwidth_error                    = 0;
                    if (bandwidth_recovery) {
                        pdata.rx1rx2_phase_inversion_en = true;
                        phy.bbdc_track_en = true;
                        phy.rfdc_track_en = true;
                        phy.quad_track_en = true;
                        registers[REG_PARALLEL_PORT_CONF_2] = INVERT_RX2;
                        registers[REG_INVERT_BITS] =
                            INVERT_RX1_RF_DC_CGIN_WORD | INVERT_RX2_RF_DC_CGIN_WORD;
                    }
                    if (ad9361_set_rx_rf_bandwidth(&phy, 18000000) != 0) {
                        printf("initial bandwidth setup FAIL\n");
                        return 1;
                    }
                    const struct ad9361_rf_phy initial = phy;
                    struct clk initial_clocks[NUM_AD9361_CLKS];
                    struct refclk_scale initial_scales[NUM_AD9361_CLKS];
                    uint8_t initial_registers[1024], expected[1024];
                    memcpy(initial_clocks, clocks, sizeof(clocks));
                    memcpy(initial_scales, scales, sizeof(scales));
                    memcpy(initial_registers, registers, sizeof(registers));
                    const unsigned int requested =
                        bandwidth_recovery ? 2000000 : 15625000;
                    if (bandwidth_state) {
                        const struct bandwidth_fault state_targets[] = {
                            {REG_STATE, 1, 0},
                            {REG_ENSM_CONFIG_1, 1, 0},
                            {REG_ENSM_CONFIG_1, 2, 0},
                            {REG_ENSM_CONFIG_1, 0, 4},
                            {REG_ENSM_CONFIG_1, 0, 5},
                        };
                        for (unsigned int pin = 0; pin < 2; ++pin) {
                            phy = initial;
                            memcpy(clocks, initial_clocks, sizeof(clocks));
                            memcpy(scales, initial_scales, sizeof(scales));
                            memcpy(registers, initial_registers, sizeof(registers));
                            const uint8_t control = initial_registers[REG_ENSM_CONFIG_1] |
                                (pin ? ENABLE_ENSM_PIN_CTRL : 0);
                            registers[REG_ENSM_CONFIG_1] = control;
                            spi_trace = 14695981039346656037ULL;
                            const int healthy = set_bandwidth(&phy, requested);
                            memcpy(expected, registers, sizeof(registers));
                            ++cases;
                            failures += healthy != 0 ||
                                registers[REG_ENSM_CONFIG_1] != control ||
                                registers[REG_STATE] != ENSM_STATE_FDD;
                            printf("BW state healthy tx=%u pin=%u trace=%llu\n",
                                   tx, pin, (unsigned long long)spi_trace);
                            for (unsigned int target = 0; target < 4 + pin; ++target) {
                                for (unsigned int fault = 1;
                                     fault < ARRAY_SIZE(errors); ++fault) {
                                    phy = initial;
                                    memcpy(clocks, initial_clocks, sizeof(clocks));
                                    memcpy(scales, initial_scales, sizeof(scales));
                                    memcpy(registers, initial_registers, sizeof(registers));
                                    registers[REG_ENSM_CONFIG_1] = control;
                                    bandwidth_read_count = bandwidth_write_count = 0;
                                    bandwidth_register = state_targets[target].address;
                                    bandwidth_read_occurrence =
                                        state_targets[target].read_occurrence;
                                    bandwidth_write_occurrence =
                                        state_targets[target].write_occurrence;
                                    bandwidth_error = errors[fault];
                                    const int status = set_bandwidth(&phy, requested);
                                    bool passed = status == errors[fault] &&
                                        phy.current_rx_bw_Hz == 18000000 &&
                                        phy.current_tx_bw_Hz == 18000000;
                                    const uint8_t retry_state = registers[REG_STATE];
                                    const uint8_t retry_control =
                                        registers[REG_ENSM_CONFIG_1];
                                    passed &= (retry_control & ~(FORCE_TX_ON |
                                        FORCE_RX_ON | TO_ALERT | FORCE_ALERT_STATE |
                                        ENABLE_ENSM_PIN_CTRL)) == 0;
                                    bandwidth_error = 0;
                                    operations = 0;
                                    const int retry = set_bandwidth(&phy, requested);
                                    uint32_t actual = phy.current_rx_bw_Hz;
                                    if (tx) {
                                        actual = phy.current_tx_bw_Hz;
                                    }
                                    passed &= retry == 0 && actual == requested &&
                                        operations > 0 &&
                                        registers[REG_STATE] == retry_state &&
                                        (registers[REG_ENSM_CONFIG_1] &
                                         ENABLE_ENSM_PIN_CTRL) ==
                                            (retry_control & ENABLE_ENSM_PIN_CTRL);
                                    for (unsigned int reg = 0x200; reg < 0x228; ++reg) {
                                        passed &= registers[reg] == expected[reg];
                                    }
                                    ++cases;
                                    failures += !passed;
                                    if (!passed) {
                                        printf("BW state tx=%u pin=%u target=%u "
                                               "error=%d status=%d retry=%d FAIL\n",
                                               tx, pin, target, errors[fault], status, retry);
                                    }
                                }
                            }
                        }
                        continue;
                    }
                    spi_trace = 14695981039346656037ULL;
                    const int healthy = set_bandwidth(&phy, requested);
                    if (bandwidth_recovery) {
                        printf("BW healthy tx=%u ops=%u trace=%llu state=%u\n",
                               tx, operations, (unsigned long long)spi_trace,
                               registers[REG_STATE]);
                    }
                    memcpy(expected, registers, sizeof(registers));
                    uint32_t actual = phy.current_rx_bw_Hz;
                    if (tx) {
                        actual = phy.current_tx_bw_Hz;
                    }
                    operations         = 0;
                    const int repeated = set_bandwidth(&phy, requested);
                    ++cases;
                    failures += healthy != 0 || actual != requested || repeated != 0 ||
                                operations != 0;
                    for (unsigned int target = 0; target < target_count; ++target) {
                        for (unsigned int fault = 1; fault < ARRAY_SIZE(errors); ++fault) {
                            phy = initial;
                            memcpy(clocks, initial_clocks, sizeof(clocks));
                            memcpy(scales, initial_scales, sizeof(scales));
                            memcpy(registers, initial_registers, sizeof(registers));
                            bandwidth_read_count = 0;
                            bandwidth_write_count = 0;
                            bandwidth_write_occurrence =
                                targets[target].write_occurrence;
                            bandwidth_read_occurrence =
                                targets[target].read_occurrence;
                            bandwidth_error    = errors[fault];
                            bandwidth_register = targets[target].address;
                            const int status   = set_bandwidth(&phy, requested);
                            bool passed        = status == errors[fault] &&
                                          phy.current_rx_bw_Hz == 18000000 &&
                                          phy.current_tx_bw_Hz == 18000000;
                            passed &= (registers[REG_RX1_TUNE_CTRL] & RX1_PD_TUNE) != 0 &&
                                      (registers[REG_RX2_TUNE_CTRL] & RX2_PD_TUNE) != 0 &&
                                      (registers[REG_TX_TUNE_CTRL] & PD_TUNE) != 0;
                            if (bandwidth_recovery) {
                                passed &= registers[REG_STATE] == ENSM_STATE_FDD;
                                passed &= registers[REG_ENSM_CONFIG_1] ==
                                          initial_registers[REG_ENSM_CONFIG_1];
                            }
                            bandwidth_error = 0;
                            operations      = 0;
                            if (bandwidth_recovery &&
                                (bandwidth_register == REG_QUAD_SETTLE_COUNT ||
                                 bandwidth_register == REG_CALIBRATION_CONFIG_2)) {
                                passed &= set_bandwidth(&phy, 18000000) == 0 &&
                                          (operations > 0 || bandwidth_write_occurrence == 1) &&
                                          registers[REG_RX_BBBW_MHZ] == 9 &&
                                          registers[REG_DC_OFFSET_CONFIG2] ==
                                              initial_registers[REG_DC_OFFSET_CONFIG2] &&
                                          registers[REG_CALIBRATION_CONFIG_1] ==
                                              initial_registers[REG_CALIBRATION_CONFIG_1];
                                operations = 0;
                            }
                            const int retry = set_bandwidth(&phy, requested);
                            actual          = phy.current_rx_bw_Hz;
                            if (tx) {
                                actual = phy.current_tx_bw_Hz;
                            }
                            passed &= retry == 0 && operations > 0 &&
                                      actual == requested;
                            for (unsigned int reg = 0; reg < target_count; ++reg) {
                                passed &= registers[targets[reg].address] ==
                                          expected[targets[reg].address];
                            }
                            if (calibration || bandwidth_recovery) {
                                for (unsigned int reg = 0x200; reg < 0x228; ++reg) {
                                    passed &=
                                        registers[reg] == expected[reg];
                                }
                            }
                            if (bandwidth_recovery) {
                                for (unsigned int reg = 0; reg < 5; ++reg) {
                                    const unsigned int address =
                                        calibration_targets[reg].address;
                                    passed &= registers[address] == expected[address];
                                }
                                passed &= registers[REG_STATE] == ENSM_STATE_FDD;
                                passed &= registers[REG_PARALLEL_PORT_CONF_2] ==
                                          expected[REG_PARALLEL_PORT_CONF_2];
                                passed &= registers[REG_INVERT_BITS] ==
                                          expected[REG_INVERT_BITS];
                                passed &= registers[REG_CALIBRATION_CONFIG_2] ==
                                          expected[REG_CALIBRATION_CONFIG_2];
                            }
                            ++cases;
                            if (!passed) {
                                ++failures;
                                printf("bandwidth tx=%u target=0x%x error=%d "
                                       "status=%d retry=%d retry_ops=%u FAIL\n",
                                       tx, targets[target].address, errors[fault], status, retry,
                                       operations);
                            }
                        }
                    }
                    continue;
                }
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
        if (!sample_clock && !bandwidth) {
            const struct board_fns board = { .get_frequency_range = tx_range };
            const struct controller_fns host = { .select_band = select_band };
            const uint32_t routes = (RFFE_CONTROL_SPDT_LOWBAND << RFFE_CONTROL_TX_SPDT_1) |
                                    (RFFE_CONTROL_SPDT_LOWBAND << RFFE_CONTROL_TX_SPDT_2);
            dev.board = &board;
            dev.backend = &switches;
            data.rfic = &host;
            phy.auto_cal_en = true;
            phy.last_tx_quad_cal_freq = 2400000000ULL;
            phy.cal_threshold_freq = 100000000;
            fail_rffe_write = 0;
            rffe_register = routes;
            for (unsigned int i = 0; i < 2; ++i) {
                rffe_writes = 0;
                int status = _rfic_host_set_frequency(&dev, BLADERF_CHANNEL_TX(0),
                                                      1920000000);
                unsigned int expected = i ? 0 : 2;
                if (status || rffe_writes != expected || rffe_register != routes) {
                    fprintf(stderr, "TX LO request %u status=%d route writes=%u expected=%u\n",
                            i, status, rffe_writes, expected);
                    return 1;
                }
            }
        }
        const char *test_name = "retune";
        if (bandwidth) {
            test_name = "bandwidth";
        }
        if (sample_clock) {
            test_name = "sample clock";
        }
        printf("%s errors: %u/%u failed\n", test_name, failures, cases);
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
