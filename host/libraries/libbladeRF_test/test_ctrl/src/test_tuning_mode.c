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

static uint8_t correction_registers[1024];
static uint32_t correction_port;
static unsigned int register_writes;
static int rate_error;
static int spi_read_error;
static int register_error;
static int bandwidth_error;
static bladerf_bandwidth rx_bandwidth;

static int set_bandwidth(struct bladerf *dev, bladerf_channel ch,
                         bladerf_bandwidth bandwidth, bladerf_bandwidth *actual)
{
    if (ch != BLADERF_CHANNEL_RX(0)) {
        return BLADERF_ERR_INVAL;
    }
    rx_bandwidth = bandwidth;
    return bandwidth_error;
}

static int write_register(struct bladerf *dev, uint16_t address, uint64_t value)
{
    ++register_writes;
    const int status = (address & 0x3ff) == 0x007 ? register_error : 0;
    if (status == 0 || status == BLADERF_ERR_TIMEOUT) {
        correction_registers[address & 0x3ff] =
            value >> AD936X_SPI_FIRST_BYTE_SHIFT;
    }
    return status;
}


int32_t ad9361_spi_read(struct spi_device *spi, uint32_t reg)
{
    return correction_registers[reg];
}

int32_t ad9361_spi_write(struct spi_device *spi, uint32_t reg, uint32_t value)
{
    correction_registers[reg] = value;
    return 0;
}

int32_t ad9361_get_rx_rf_port_input(struct ad9361_rf_phy *phy, uint32_t *mode)
{
    *mode = correction_port;
    return 0;
}

int32_t ad9361_get_tx_rf_port_output(struct ad9361_rf_phy *phy, uint32_t *mode)
{
    *mode = AD936X_TXA;
    return 0;
}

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

static bladerf_sample_rate raw_rate;
static bladerf_rfic_rxfir rx_filter;
static bladerf_rfic_txfir tx_filter;
static unsigned int rate_writes;
static bool apply_rate;
static uint32_t route_register;

static int read_route(struct bladerf *dev, uint32_t *value)
{
    *value = route_register;
    return 0;
}

static int write_route(struct bladerf *dev, uint32_t value)
{
    route_register = value;
    return 0;
}
static unsigned int enable_calls;
static int applied_gain;

static int enable_channel(struct bladerf *dev, bladerf_channel ch, bool enable)
{
    ++enable_calls;
    return enable ? 0 : BLADERF_ERR_INVAL;
}

static unsigned int frequency_writes;

static int set_frequency(struct bladerf *dev, bladerf_channel ch,
                         bladerf_frequency frequency)
{
    ++frequency_writes;
    return 0;
}

static int get_rate(struct bladerf *dev, bladerf_channel ch,
                    bladerf_sample_rate *rate)
{
    *rate = raw_rate;
    return rate_error;
}

static pthread_barrier_t rate_write_started;
static bool hold_rate_write;

static int set_rate(struct bladerf *dev, bladerf_channel ch,
                    bladerf_sample_rate rate)
{
    ++rate_writes;
    if (hold_rate_write) {
        pthread_barrier_wait(&rate_write_started);
        usleep(300000);
    }
    if (apply_rate) {
        raw_rate = rate;
        return 0;
    }
    return BLADERF_ERR_UNEXPECTED;
}

static int get_filters(struct bladerf *dev, bladerf_channel ch,
                       bladerf_rfic_rxfir *rx, bladerf_rfic_txfir *tx)
{
    if (rx != NULL) {
        *rx = rx_filter;
    }
    if (tx != NULL) {
        *tx = tx_filter;
    }
    return 0;
}

static int set_filters(struct bladerf *dev, bladerf_channel ch,
                       bladerf_rfic_rxfir rx, bladerf_rfic_txfir tx)
{
    return 0;
}

static int read_filters(struct bladerf *dev, uint16_t address, uint64_t *value)
{
    if (spi_read_error != 0) {
        return spi_read_error;
    }
    *value = (uint64_t)correction_registers[address & 0x3ff]
             << AD936X_SPI_FIRST_BYTE_SHIFT;
    return 0;
}

const struct controller_fns rfic_host_control = {
    .enable_module   = enable_channel,
    .get_init_state  = get_init_state,
    .deinitialize    = deinitialize,
    .get_sample_rate = get_rate,
    .set_sample_rate = set_rate,
    .set_bandwidth   = set_bandwidth,
    .set_frequency   = set_frequency,
    .get_filter      = get_filters,
    .set_filter      = set_filters,
};
const struct controller_fns rfic_fpga_control = {
    .is_present      = is_present,
    .enable_module   = enable_channel,
    .get_init_state  = get_init_state,
    .deinitialize    = deinitialize,
    .get_sample_rate = get_rate,
    .set_sample_rate = set_rate,
    .set_bandwidth   = set_bandwidth,
    .set_frequency   = set_frequency,
    .get_filter      = get_filters,
    .set_filter      = set_filters,
};

struct stream_probe {
    struct bladerf *dev;
    MUTEX lock;
    COND complete;
    bool done;
    int rx_status, tx_status;
};

static void *change_rate(void *argument)
{
    struct bladerf_sync *sync = argument;
    int status = bladerf_set_sample_rate(sync->dev, sync->stream_config.layout,
                                         20000000, NULL);
    return (void *)(intptr_t)status;
}

static void *set_fractional_limit(void *argument)
{
    struct bladerf_sync *sync = argument;
    struct bladerf_rational_rate rate = { 61440000, 1, 2 };
    int status = bladerf_set_rational_sample_rate(sync->dev,
                            sync->stream_config.layout, &rate, NULL);
    return (void *)(intptr_t)status;
}

static int rx_trigger;

static int read_rate_trigger(struct bladerf *dev, bladerf_channel ch,
                             bladerf_trigger_signal signal, uint8_t *value)
{
    if (ch != BLADERF_CHANNEL_RX(0) || signal != BLADERF_TRIGGER_J51_1) {
        return BLADERF_ERR_INVAL;
    }
    if (rx_trigger < 0) {
        return rx_trigger;
    }
    *value = (uint8_t)rx_trigger;
    return 0;
}

static int arm_rate_trigger(struct bladerf *dev, const struct bladerf_trigger *trigger,
                            bool arm, uint64_t reserved1, uint64_t reserved2)
{
    struct bladerf_sync *sync = &dev->rate_streams[trigger->channel & BLADERF_DIRECTION_MASK];
    MUTEX_LOCK(&sync->buf_mgmt.lock);
    sync->buf_mgmt.status[0] = SYNC_BUFFER_IN_FLIGHT;
    MUTEX_UNLOCK(&sync->buf_mgmt.lock);
    return 0;
}

static int fire_rate_trigger(struct bladerf *dev, const struct bladerf_trigger *trigger)
{
    struct bladerf_sync *sync = &dev->rate_streams[trigger->channel & BLADERF_DIRECTION_MASK];
    MUTEX_LOCK(&sync->buf_mgmt.lock);
    sync->buf_mgmt.status[0] = BLADERF_CHANNEL_IS_TX(trigger->channel) ?
                               SYNC_BUFFER_EMPTY : SYNC_BUFFER_FULL;
    COND_SIGNAL(&sync->buf_mgmt.buf_ready);
    MUTEX_UNLOCK(&sync->buf_mgmt.lock);
    return 0;
}

static void *stream_until_trigger(void *argument)
{
    struct bladerf_sync *sync = argument;
    int16_t sample[2] = { 0 };
    int status;
    if (sync->stream_config.layout == BLADERF_RX_X1) {
        status = bladerf_sync_rx(sync->dev, sample, 1, NULL, 200);
    } else {
        status = bladerf_sync_tx(sync->dev, sample, 1, NULL, 200);
    }
    return (void *)(intptr_t)status;
}

enum armed_rate_case {
    SAME_RATE,
    SAME_SHARED_RATE,
    DIFFERENT_RATE,
    WAITING_RX_MASTER,
    WAITING_RX_SLAVE,
    TRIGGER_READ_ERROR,
    RETUNE_SELECTED,
    RETUNE_APPLIED,
    CALIBRATE_SELECTED,
    CALIBRATE_APPLIED,
    REPAIR_FIR,
    REAPPLY_OVERSAMPLE,
    RESTORE_ROUTE,
    CONCURRENT_RATE,
    CHANGE_FEATURE,
    REENABLE_CHANNEL,
    NO_GAIN_TABLE,
    RETRY_ENABLE,
    CONCURRENT_GAIN
};

static void *enable_rx_calibration(void *arg)
{
    struct bladerf_sync *sync = arg;
    return (void *)(intptr_t)bladerf_enable_gain_calibration(
        sync->dev, BLADERF_CHANNEL_RX(0), true);
}

static bool rate_while_armed(struct bladerf_sync *sync, bool rational,
                             enum armed_rate_case test_case)
{
    struct bladerf *dev = sync->dev;
    struct bladerf_trigger trigger = { .channel = sync->stream_config.layout,
                                       .role = BLADERF_TRIGGER_ROLE_MASTER };
    bladerf_channel rate_channel = trigger.channel;
    if (test_case == SAME_SHARED_RATE) {
        rate_channel = BLADERF_CHANNEL_IS_TX(trigger.channel) ?
                       BLADERF_CHANNEL_RX(1) : BLADERF_CHANNEL_TX(1);
    }
    THREAD stream;
    void *stream_result;
    struct bladerf2_board_data *data = dev->board_data;
    data->sample_rate_pending = false;
    raw_rate = 10000000;
    if (test_case == REPAIR_FIR) {
        raw_rate = 1920000;
    } else if (test_case == REAPPLY_OVERSAMPLE) {
        raw_rate = 61440000;
    }
    bladerf_sample_rate requested = raw_rate;
    const bool calibrate = test_case == CALIBRATE_SELECTED ||
                           test_case == CALIBRATE_APPLIED;
    const bool applied = test_case == RETUNE_APPLIED ||
                         test_case == CALIBRATE_APPLIED;
    const bool retune = test_case == RETUNE_SELECTED || applied || calibrate;
    rx_trigger = 0;
    if (retune) {
        frequency_writes = 0;
        dev->feature = BLADERF_FEATURE_OVERSAMPLE;
        rx_trigger = BLADERF_TRIGGER_REG_MASTER | BLADERF_TRIGGER_REG_ARM |
                     BLADERF_TRIGGER_REG_LINE;
        if (applied) {
            correction_registers[AD936X_REG_RX_ENABLE_FILTER_CTRL] = 0xd4;
            correction_registers[AD936X_REG_TX_ENABLE_FILTER_CTRL] = 0xc0;
        }
    } else if (test_case == WAITING_RX_MASTER || test_case == WAITING_RX_SLAVE) {
        requested = 5000000;
        rx_trigger = BLADERF_TRIGGER_REG_ARM | BLADERF_TRIGGER_REG_LINE;
        if (test_case == WAITING_RX_MASTER) {
            rx_trigger |= BLADERF_TRIGGER_REG_MASTER;
        } else {
            trigger.role = BLADERF_TRIGGER_ROLE_SLAVE;
        }
    } else if (test_case == TRIGGER_READ_ERROR) {
        requested = 5000000;
        rx_trigger = BLADERF_ERR_IO;
    } else if (test_case == DIFFERENT_RATE) {
        ++requested;
    } else if (test_case == REAPPLY_OVERSAMPLE) {
        requested *= 2;
        dev->feature = BLADERF_FEATURE_OVERSAMPLE;
        correction_registers[AD936X_REG_RX_ENABLE_FILTER_CTRL] = 0xd4;
        correction_registers[AD936X_REG_TX_ENABLE_FILTER_CTRL] = 0xc0;
    } else if (test_case == RESTORE_ROUTE) {
        data->pending_tx_spdt = 1u << RFFE_CONTROL_TX_SPDT_1;
    }
    bladerf_sample_rate actual = 0;
    int status;

    sync->state = SYNC_STATE_WAIT_FOR_BUFFER;
    if (bladerf_trigger_arm(dev, &trigger, true, 0, 0) != 0 ||
        THREAD_CREATE(&stream, stream_until_trigger, sync) != 0) {
        return false;
    }
    bool active = false;
    for (unsigned int attempt = 0; attempt < 100 && !active; ++attempt) {
        MUTEX_LOCK(sync->admission);
        active = sync->active_calls != 0;
        MUTEX_UNLOCK(sync->admission);
        if (!active) {
            usleep(1000);
        }
    }
    if (active && test_case == SAME_RATE && !rational) {
        int16_t sample[2] = { 0 };
        if (BLADERF_CHANNEL_IS_TX(trigger.channel)) {
            status = bladerf_sync_tx(dev, sample, 1, NULL, 30);
        } else {
            status = bladerf_sync_rx(dev, sample, 1, NULL, 30);
        }
        active = status == BLADERF_ERR_TIMEOUT;
    }
    rate_writes = 0;
    struct bladerf_gain_cal_entry entry = { .freq      = 915000000,
                                            .gain_corr = 1 };
    if (calibrate || test_case == CONCURRENT_GAIN) {
        dev->feature      = BLADERF_FEATURE_OVERSAMPLE;
        dev->gain_tbls[0] = (struct bladerf_gain_cal_tbl){
            .state         = BLADERF_GAIN_CAL_LOADED,
            .entries       = &entry,
            .n_entries     = 1,
            .start_freq    = entry.freq,
            .stop_freq     = entry.freq,
            .version.major = 1,
        };
        frequency_writes = 0;
    }
    if (test_case == CONCURRENT_RATE || test_case == CHANGE_FEATURE ||
        test_case == CONCURRENT_GAIN) {
        const bool change_feature = test_case == CHANGE_FEATURE;
        unsigned int count = 2;
        void *(*set)(void *) = change_rate;
        if (change_feature) {
            dev->feature = BLADERF_FEATURE_OVERSAMPLE;
            set = set_fractional_limit;
            count = 1;
        } else if (test_case == CONCURRENT_GAIN) {
            set              = enable_rx_calibration;
            count            = 1;
        }
        THREAD setters[2];
        void *result;
        unsigned int started = 0;
        bool waiting = false;
        apply_rate = true;
        while (started < count &&
               THREAD_CREATE(&setters[started], set, sync) == 0) {
            ++started;
        }
        for (unsigned int i = 0; i < 100 && !waiting; ++i) {
            MUTEX_LOCK(sync->admission);
            waiting = sync->rate_controls == count;
            MUTEX_UNLOCK(sync->admission);
            if (!waiting) {
                usleep(1000);
            }
        }
        bool passed = active && waiting;
        if (change_feature) {
            passed &= bladerf_enable_feature(dev, BLADERF_FEATURE_OVERSAMPLE, false) == 0;
        }
        if (test_case == CONCURRENT_GAIN) {
            passed &= bladerf_set_gain(dev, trigger.channel, 23) == 0 &&
                      applied_gain == 23;
        }
        passed &= bladerf_trigger_fire(dev, &trigger) == 0;
        for (unsigned int i = 0; i < started; ++i) {
            THREAD_JOIN(setters[i], &result);
            passed &= (intptr_t)result == (change_feature ? BLADERF_ERR_RANGE : 0);
        }
        THREAD_JOIN(stream, &stream_result);
        apply_rate = false;
        if (test_case == CONCURRENT_GAIN) {
            passed &= dev->gain_tbls[0].gain_target == 23 &&
                      applied_gain == 22 && frequency_writes == 1;
            dev->gain_tbls[0] = (struct bladerf_gain_cal_tbl){
                .state = BLADERF_GAIN_CAL_UNINITIALIZED,
            };
            dev->feature      = BLADERF_FEATURE_DEFAULT;
            return passed && (intptr_t)stream_result == 0;
        }
        if (change_feature) {
            return passed && (intptr_t)stream_result == 0 && rate_writes == 0;
        }
        return passed && (intptr_t)stream_result == 0 &&
               rate_writes == 1 && raw_rate == 20000000;
    }
    if (test_case >= REENABLE_CHANNEL) {
        dev->feature                = BLADERF_FEATURE_OVERSAMPLE;
        const bladerf_direction dir = trigger.channel & BLADERF_DIRECTION_MASK;
        route_register = (1u << _get_rffe_control_bit_for_ch(trigger.channel)) |
                         (1u << _get_rffe_control_bit_for_dir(dir));
        data->backend_pending[dir] = test_case == RETRY_ENABLE;
        enable_calls               = 0;
        if (test_case == NO_GAIN_TABLE) {
            status =
                bladerf_enable_gain_calibration(dev, trigger.channel, true);
        } else {
            status = bladerf_enable_module(dev, trigger.channel, true);
        }
        int fired = bladerf_trigger_fire(dev, &trigger);
        THREAD_JOIN(stream, &stream_result);
        data->backend_pending[dir] = false;
        dev->feature               = BLADERF_FEATURE_DEFAULT;
        route_register             = 0;
        const int expect_stream =
            test_case == RETRY_ENABLE ? BLADERF_ERR_TIMEOUT : 0;
        fprintf(
            stderr,
            "oversample control=%d dir=%d status=%d stream=%ld controller=%u\n",
            test_case, trigger.channel, status, (long)(intptr_t)stream_result,
            enable_calls);
        return active && status == 0 && fired == 0 && rate_writes == 0 &&
               (intptr_t)stream_result == expect_stream &&
               enable_calls == (test_case != NO_GAIN_TABLE);
    }
    apply_rate = rx_trigger != 0;
    if (calibrate) {
        dev->gain_tbls[0].gain_target = 23;
        status = bladerf_enable_gain_calibration(dev, rate_channel, true);
    } else if (retune) {
        status = bladerf_set_frequency(dev, rate_channel, 1100000000);
    } else if (rational) {
        struct bladerf_rational_rate rate = { requested - 1, 3, 2 };
        struct bladerf_rational_rate result = { .integer = 0 };
        status = bladerf_set_rational_sample_rate(dev, rate_channel, &rate, &result);
        if (status == 0 && result.num == 0 && result.den == 1) {
            actual = result.integer;
        }
    } else {
        status = bladerf_set_sample_rate(dev, rate_channel, requested, &actual);
    }
    apply_rate = false;
    int fired;
    if (test_case == WAITING_RX_SLAVE) {
        fired = fire_rate_trigger(dev, &trigger);
    } else {
        fired = bladerf_trigger_fire(dev, &trigger);
    }
    THREAD_JOIN(stream, &stream_result);
    bool valid = status == 0 && actual == requested && rate_writes == 0 &&
                 (intptr_t)stream_result == 0;
    if (retune) {
        valid = status == 0 && frequency_writes == 1 &&
                rate_writes == applied && (intptr_t)stream_result == 0;
        if (calibrate) {
            valid &= dev->gain_tbls[0].enabled && applied_gain == 22;
            dev->gain_tbls[0] = (struct bladerf_gain_cal_tbl){
                .state = BLADERF_GAIN_CAL_UNINITIALIZED,
            };
        }
    } else if (test_case == TRIGGER_READ_ERROR) {
        valid = status == BLADERF_ERR_IO && rate_writes == 0 &&
                (intptr_t)stream_result == 0;
    } else if (test_case == WAITING_RX_MASTER || test_case == WAITING_RX_SLAVE) {
        valid = status == 0 && actual == requested && rate_writes == 1 &&
                (intptr_t)stream_result == 0;
    } else if (test_case == RESTORE_ROUTE) {
        valid = status == 0 && rate_writes == 0 && data->pending_tx_spdt == 0 &&
                route_register == (1u << RFFE_CONTROL_TX_SPDT_1) &&
                (intptr_t)stream_result == BLADERF_ERR_TIMEOUT;
        route_register = 0;
    } else if (test_case != SAME_RATE && test_case != SAME_SHARED_RATE) {
        valid = status == BLADERF_ERR_UNEXPECTED && rate_writes == 1 &&
                (intptr_t)stream_result == BLADERF_ERR_TIMEOUT;
    }
    dev->feature = BLADERF_FEATURE_DEFAULT;
    correction_registers[AD936X_REG_RX_ENABLE_FILTER_CTRL] = 0xff;
    correction_registers[AD936X_REG_TX_ENABLE_FILTER_CTRL] = 0xff;
    if (!active || fired != 0 || !valid) {
        fprintf(stderr, "armed dir=%d rational=%d case=%d active=%d "
                "set=%d actual=%u writes=%u stream=%ld fired=%d\n",
                trigger.channel, rational, test_case, active, status, actual,
                rate_writes, (long)(intptr_t)stream_result, fired);
        return false;
    }
    return true;
}

static void *probe_streams(void *argument)
{
    struct stream_probe *probe = argument;
    int16_t samples[2] = { 0 };
    probe->rx_status = bladerf2_sync_rx(probe->dev, samples, 0, NULL, 1000);
    probe->tx_status = bladerf2_sync_tx(probe->dev, samples, 0, NULL, 1000);
    MUTEX_LOCK(&probe->lock);
    probe->done = true;
    COND_SIGNAL(&probe->complete);
    MUTEX_UNLOCK(&probe->lock);
    return NULL;
}

static void *change_tuning_mode(void *argument)
{
    struct bladerf *dev = argument;
    for (unsigned int i = 0; i < 1000; ++i) {
        const int status = bladerf_set_tuning_mode(
            dev, BLADERF_TUNING_MODE_HOST + (i & 1));
        if (status != 0) {
            return (void *)(intptr_t)status;
        }
    }
    return NULL;
}

static int get_calibration_frequency(struct bladerf *dev,
                                     bladerf_channel ch,
                                     bladerf_frequency *frequency)
{
    *frequency = 915000000;
    return 0;
}

static int get_calibration_gain_mode(struct bladerf *dev,
                                     bladerf_channel ch,
                                     bladerf_gain_mode *mode)
{
    *mode = BLADERF_GAIN_MGC;
    return 0;
}

static int apply_calibration_gain(struct bladerf *dev,
                                  bladerf_channel ch,
                                  int gain)
{
    applied_gain = gain;
    return 0;
}

static int unavailable_frequency(struct bladerf *dev,
                                 bladerf_channel ch,
                                 bladerf_frequency *frequency)
{
    return BLADERF_ERR_FPGA_OP;
}

int main(int argc, char **argv)
{
    const struct board_fns board = {
        .name                     = "bladerf2",
        .sync_tx                  = bladerf2_sync_tx,
        .sync_rx                  = bladerf2_sync_rx,
        .enable_module            = bladerf2_enable_module,
        .get_gain_mode            = get_calibration_gain_mode,
        .set_gain                 = apply_calibration_gain,
        .get_frequency            = get_calibration_frequency,
        .set_frequency            = bladerf2_set_frequency,
        .read_trigger             = read_rate_trigger,
        .trigger_arm              = arm_rate_trigger,
        .trigger_fire             = fire_rate_trigger,
        .set_tuning_mode          = bladerf2_set_tuning_mode,
        .get_loopback_modes       = bladerf2_get_loopback_modes,
        .get_correction           = bladerf2_get_correction,
        .set_correction           = bladerf2_set_correction,
        .set_sample_rate          = bladerf2_set_sample_rate,
        .set_rational_sample_rate = bladerf2_set_rational_sample_rate,
        .get_sample_rate          = bladerf2_get_sample_rate,
        .get_sample_rate_range    = bladerf2_get_sample_rate_range,
        .get_quick_tune           = bladerf2_get_quick_tune,
    };
    const struct backend_fns backend = {
        .ad9361_spi_read = read_filters, .ad9361_spi_write = write_register,
        .rffe_control_read = read_route, .rffe_control_write = write_route,
    };
    struct bladerf2_board_data data = {
        .state = STATE_INITIALIZED,
        .tuning_modes_state = TUNING_MODES_LEGACY,
        .capabilities = BLADERF_CAP_FPGA_TUNING,
        .module_format = { -1, -1 },
    };
    struct bladerf dev = {
        .board = &board, .board_data = &data, .backend = &backend,
    };
    uint8_t *rx_control =
        &correction_registers[AD936X_REG_RX_ENABLE_FILTER_CTRL];
    uint8_t *tx_control =
        &correction_registers[AD936X_REG_TX_ENABLE_FILTER_CTRL];
    unsigned int failures = 0;
    MUTEX_INIT(&dev.lock);
    if (argc == 2 && strcmp(argv[1], "--fir-rate-readback") == 0) {
        data.rfic = &rfic_host_control;
        raw_rate  = 25000000;
        /* AD9361 nominal 25 MS/s clock chain with RX DEC4 and TX INT4. */
        *rx_control = 0xe7;
        *tx_control = 0xe3;
        for (int applied = 0; applied <= 1; ++applied) {
            if (applied) {
                raw_rate = 48000000;
                if (bladerf2_configure_oversample(&dev) != 0) {
                    return EXIT_FAILURE;
                }
                *rx_control &= 0x7f;
                *tx_control &= 0xbf;
            }
            for (int feature = 0; feature <= 1; ++feature) {
                dev.feature = feature ? BLADERF_FEATURE_OVERSAMPLE
                                      : BLADERF_FEATURE_DEFAULT;
                for (int ch = 0; ch < 4; ++ch) {
                    bladerf_sample_rate rate = 0;
                    const int status = bladerf_get_sample_rate(&dev, ch, &rate);
                    if (status != 0 || rate != raw_rate * (1 + applied)) {
                        fprintf(stderr,
                                "FIR rate ch=%d applied=%d feature=%d "
                                "status=%d rate=%u\n",
                                ch, applied, feature, status, rate);
                        ++failures;
                    }
                }
            }
        }
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--spi-read-errors") == 0) {
        const int errors[] = {
            BLADERF_ERR_TIMEOUT,
            BLADERF_ERR_NODEV,
            BLADERF_ERR_FPGA_OP,
        };
        struct bladerf_quick_tune profile = {
            .port = NIOS_PKT_RETUNE2_PORT_IS_RX_MASK,
        };
        bladerf_sample_rate rate;
        data.rfic                  = &rfic_host_control;
        data.quick_tune_rx_profile = 1;
        for (size_t i = 0; i < ARRAY_SIZE(errors); ++i) {
            spi_read_error = errors[i];
            const int sample =
                bladerf_get_sample_rate(&dev, BLADERF_CHANNEL_RX(0), &rate);
            const int refresh = bladerf_update_quick_tune(
                &dev, BLADERF_CHANNEL_RX(0), &profile);
            if (sample != spi_read_error || refresh != spi_read_error) {
                fprintf(stderr,
                        "SPI read error %d: sample rate %d, "
                        "quick-tune update %d\n",
                        spi_read_error, sample, refresh);
                ++failures;
            }
        }
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--tx-gain-without-frequency") == 0) {
        struct board_fns fastlock     = board;
        fastlock.get_frequency        = unavailable_frequency;
        fastlock.get_gain_range       = bladerf2_get_gain_range;
        fastlock.get_gain_stage_range = bladerf2_get_gain_stage_range;
        dev.board                     = &fastlock;

        for (unsigned int lane = 0; lane < 2; ++lane) {
            bladerf_channel tx                = BLADERF_CHANNEL_TX(lane);
            bladerf_channel rx                = BLADERF_CHANNEL_RX(lane);
            const struct bladerf_range *range = NULL;
            float offset                      = 0;
            failures += bladerf_get_gain_range(&dev, tx, &range) != 0 ||
                        range != &bladerf2_tx_gain_ranges[0].gain;
            failures +=
                bladerf_get_gain_stage_range(&dev, tx, "dsa", &range) != 0 ||
                range != &bladerf2_tx_gain_ranges[1].gain;
            failures += bladerf_get_gain_stage_range(
                            &dev, tx, "unknown", &range) != BLADERF_ERR_INVAL;
            failures += get_gain_offset(&dev, tx, &offset) != 0 ||
                        offset != bladerf2_tx_gain_ranges[0].offset;
            failures +=
                bladerf_get_gain_range(&dev, rx, &range) != BLADERF_ERR_FPGA_OP;
            failures +=
                get_gain_offset(&dev, rx, &offset) != BLADERF_ERR_FPGA_OP;
        }
        MUTEX_DESTROY(&dev.lock);
        printf("Gain lookup failures with unavailable frequency: %u\n",
               failures);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--oversample-bandwidth") == 0) {
        data.rfic = &rfic_host_control;
        rx_bandwidth = 18000000;
        if (bladerf2_configure_oversample(&dev) != 0 ||
            rx_bandwidth != 56000000 || correction_registers[0x003] != 0xd4) {
            fprintf(stderr, "Oversample RX bandwidth %u, filter 0x%02x\n",
                    rx_bandwidth, correction_registers[0x003]);
            return EXIT_FAILURE;
        }
        register_writes = 0;
        bandwidth_error = BLADERF_ERR_IO;
        if (bladerf2_configure_oversample(&dev) != bandwidth_error ||
            register_writes != 0) {
            fprintf(stderr, "Calibration failure did not stop profile writes\n");
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
    if (argc == 2 && strcmp(argv[1], "--oversample-timing") == 0) {
        const bladerf_fpga_size sizes[] = {
            BLADERF_FPGA_A4, BLADERF_FPGA_A5, BLADERF_FPGA_A9,
        };
        const bladerf_sample_rate rates[] = {38400000, 50000000, 61440000};
        unsigned int cases = 0;
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_INIT(&data.sync_admission[dir]);
        }
        for (unsigned int mode = 0; mode < 2; ++mode) {
            data.rfic = &rfic_host_control;
            if (mode != 0) {
                data.rfic = &rfic_fpga_control;
            }
            for (size_t size = 0; size < ARRAY_SIZE(sizes); ++size) {
                data.fpga_size = sizes[size];
                const bladerf_channel ch = BLADERF_CHANNEL_RX(0);
                const bladerf_sample_rate exits[] = {100000000, 30720000};
                apply_rate = true;
                for (size_t i = 0; i < ARRAY_SIZE(exits); ++i) {
                    correction_registers[0x007] = 5;
                    dev.feature = BLADERF_FEATURE_OVERSAMPLE;
                    if (exits[i] == 100000000 && data.fpga_size != BLADERF_FPGA_A5) {
                        register_error = BLADERF_ERR_TIMEOUT;
                        ++cases;
                        if (bladerf2_set_sample_rate(&dev, ch, 122880000, NULL) !=
                                register_error || correction_registers[0x007] == 5) {
                            fprintf(stderr, "Missing late TX delay timeout\n");
                            ++failures;
                        }
                        register_error = 0;
                    }
                    int status = bladerf2_set_sample_rate(&dev, ch, 122880000, NULL);
                    if (exits[i] == 30720000) {
                        dev.feature = BLADERF_FEATURE_DEFAULT;
                    }
                    if (status == 0) {
                        register_error = BLADERF_ERR_IO;
                        int expected_status = register_error;
                        if (data.fpga_size == BLADERF_FPGA_A5) {
                            expected_status = 0;
                        }
                        status = bladerf2_set_sample_rate(&dev, ch, exits[i], NULL);
                        ++cases;
                        if (status != expected_status) {
                            fprintf(stderr, "Unexpected delay restore status %d "
                                    "for size=%u rate=%u\n", status,
                                    data.fpga_size, exits[i]);
                            ++failures;
                        }
                        register_error = 0;
                        if (dev.feature == BLADERF_FEATURE_DEFAULT) {
                            *rx_control = 0xff;
                        }
                        status = bladerf2_set_sample_rate(&dev, ch, exits[i], NULL);
                    }
                    ++cases;
                    if (status != 0 || correction_registers[0x007] != 5) {
                        fprintf(stderr, "TX delay after maximum: mode=%u size=%u "
                                "rate=%u status=%d actual=%u expected=5\n", mode,
                                data.fpga_size, exits[i], status,
                                correction_registers[0x007]);
                        ++failures;
                    }
                }
                apply_rate = false;
                for (size_t rate = 0; rate < ARRAY_SIZE(rates); ++rate) {
                    raw_rate = rates[rate];
                    correction_registers[0x007] = 5;
                    uint8_t expected = 5;
                    if (data.fpga_size == BLADERF_FPGA_A4 &&
                        raw_rate == 61440000) {
                        expected = 8;
                    } else if (data.fpga_size == BLADERF_FPGA_A9 &&
                               raw_rate == 61440000) {
                        expected = 11;
                    }
                    const int status = bladerf2_configure_oversample(&dev);
                    ++cases;
                    if (status != 0 || correction_registers[0x007] != expected) {
                        fprintf(stderr, "TX delay: mode=%u size=%u rate=%u "
                                "status=%d actual=%u expected=%u\n", mode,
                                data.fpga_size, raw_rate, status,
                                correction_registers[0x007], expected);
                        ++failures;
                    }
                    correction_registers[0x007] = 5;
                    register_error = BLADERF_ERR_IO;
                    int expected_status = 0;
                    if (data.fpga_size == BLADERF_FPGA_A4 || expected != 5) {
                        expected_status = register_error;
                    }
                    ++cases;
                    if (bladerf2_configure_oversample(&dev) != expected_status ||
                        correction_registers[0x007] != 5) {
                        fprintf(stderr, "TX delay write recovery: mode=%u "
                                "size=%u rate=%u\n", mode, data.fpga_size,
                                raw_rate);
                        ++failures;
                    }
                    register_error = 0;
                }
            }
            for (size_t size = 0; size < ARRAY_SIZE(sizes); ++size) {
                if (sizes[size] == BLADERF_FPGA_A5) {
                    continue;
                }
                data.fpga_size = sizes[size];
                rate_error = BLADERF_ERR_NODEV;
                register_writes = 0;
                ++cases;
                if (bladerf2_configure_oversample(&dev) != rate_error ||
                    register_writes != 0) {
                    fprintf(stderr, "Detached clock read did not fail before "
                            "writes: mode=%u size=%u\n", mode, data.fpga_size);
                    ++failures;
                }
                rate_error = 0;
            }
            dev.feature = BLADERF_FEATURE_OVERSAMPLE;
            const bladerf_sample_rate normal_rates[] = {2000000, 30720000};
            for (int ch = 0; ch < 4; ++ch) {
                for (size_t i = 0; i < ARRAY_SIZE(normal_rates); ++i) {
                    raw_rate = normal_rates[i];
                    *rx_control = 0xff;
                    *tx_control = 0xff;
                    rate_writes = frequency_writes = register_writes = 0;
                    const int status =
                        bladerf2_set_frequency(&dev, ch, 915000000);
                    ++cases;
                    if (status != 0 || frequency_writes != 1 ||
                        rate_writes != 0 || register_writes != 0) {
                        fprintf(stderr, "Retune before oversample apply: "
                                "mode=%u ch=%d rate=%u status=%d writes=%u\n",
                                mode, ch, raw_rate, status, rate_writes);
                        ++failures;
                    }
                }
            }
        }
        printf("Oversample TX timing: %u cases, %u failures\n", cases, failures);
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_DESTROY(&data.sync_admission[dir]);
        }
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--loopbacks") == 0) {
        for (int mode = BLADERF_TUNING_MODE_HOST;
             mode <= BLADERF_TUNING_MODE_FPGA; ++mode) {
            data.tuning_mode = mode;
            const struct bladerf_loopback_modes *modes = NULL;
            const int count = bladerf_get_loopback_modes(&dev, &modes);
            bool bist = false, none = false, firmware = false;
            for (int i = 0; i < count; ++i) {
                bist |= modes[i].mode == BLADERF_LB_RFIC_BIST;
                none |= modes[i].mode == BLADERF_LB_NONE;
                firmware |= modes[i].mode == BLADERF_LB_FIRMWARE;
            }
            if (!none || !firmware || bist != (mode == BLADERF_TUNING_MODE_HOST) ||
                count != bladerf_get_loopback_modes(&dev, NULL)) {
                fprintf(stderr, "mode=%d: incompatible loopback list\n", mode);
                ++failures;
            }
        }
        pthread_t writer;
        void *result = NULL;
        if (pthread_create(&writer, NULL, change_tuning_mode, &dev) != 0) {
            return EXIT_FAILURE;
        }
        for (unsigned int i = 0; i < 1000; ++i) {
            const struct bladerf_loopback_modes *modes = NULL;
            const int count = bladerf_get_loopback_modes(&dev, &modes);
            failures += count < 2 || count > 3 || modes == NULL;
            failures += !bladerf_is_loopback_mode_supported(&dev, BLADERF_LB_NONE);
        }
        failures += pthread_join(writer, &result) != 0;
        failures += result != NULL;
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--rx-dc-fields") == 0) {
        struct ad9361_rf_phy phy;
        const uint32_t ports[] = {
            AD936X_A_BALANCED, AD936X_B_BALANCED, AD936X_C_BALANCED,
        };
        const int16_t values[] = {
            -4088, -2040, -520, -8, 0, 8, 504, 512, 1016, 2040, 4088,
        };
        memset(&phy, 0, sizeof(phy));
        data.phy = &phy;
        data.rfic = &rfic_host_control;
        for (size_t port = 0; port < ARRAY_SIZE(ports); ++port) {
            correction_port = ports[port];
            for (int target = 0; target < 4; ++target) {
                for (size_t value = 0; value < ARRAY_SIZE(values); ++value) {
                    int16_t before[4], after[4];
                    memset(correction_registers, 0x45,
                           sizeof(correction_registers));
                    for (int field = 0; field < 4; ++field) {
                        failures += bladerf_get_correction(&dev,
                            BLADERF_CHANNEL_RX(field / 2), field % 2,
                            &before[field]) != 0;
                    }
                    failures += bladerf_set_correction(&dev,
                        BLADERF_CHANNEL_RX(target / 2), target % 2,
                        values[value]) != 0;
                    for (int field = 0; field < 4; ++field) {
                        int16_t expected = before[field];
                        if (field == target) {
                            expected = values[value];
                        }
                        const int status = bladerf_get_correction(&dev,
                            BLADERF_CHANNEL_RX(field / 2), field % 2,
                            &after[field]);
                        if (status != 0 || after[field] != expected) {
                            fprintf(stderr, "port=%u target=%d value=%d "
                                    "field=%d expected=%d actual=%d\n",
                                    ports[port], target, values[value], field,
                                    expected, after[field]);
                            ++failures;
                        }
                    }
                }
            }
        }
        MUTEX_DESTROY(&dev.lock);
        printf("RX DC fields: 132 updates, %u failures\n", failures);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--sample-rate-limits") == 0) {
        const unsigned int limits[] = {61440000, 122880000};
        data.rfic = &rfic_host_control;
        *rx_control                 = 0xff;
        *tx_control                 = 0xff;
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_INIT(&data.sync_admission[dir]);
        }
        for (size_t i = 0; i < ARRAY_SIZE(limits); ++i) {
            unsigned int max = limits[i];
            dev.feature = i == 0 ? BLADERF_FEATURE_DEFAULT : BLADERF_FEATURE_OVERSAMPLE;
            for (int ch = 0; ch < 4; ++ch) {
                struct bladerf_rational_rate rate = {max - 1, 3, 2};
                rate_writes = 0;
                int integer = bladerf_set_sample_rate(&dev, ch, max + 1, NULL);
                int rational = bladerf_set_rational_sample_rate(&dev, ch, &rate, NULL);
                if (integer != BLADERF_ERR_RANGE || rational != BLADERF_ERR_RANGE ||
                    rate_writes != 0) {
                    fprintf(stderr, "max=%u ch=%d integer=%d rational=%d writes=%u\n",
                            max, ch, integer, rational, rate_writes);
                    ++failures;
                }
            }
        }
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_DESTROY(&data.sync_admission[dir]);
        }
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--rational-ranges") == 0) {
        const struct {
            struct bladerf_rational_rate rate;
            int status;
        } cases[] = {
            {{1920000, 0, 1}, 0},
            {{1920000, 1, 2}, 0},
            {{1, 3839998, 2}, 0},
            {{1919999, UINT64_MAX, UINT64_MAX}, 0},
            {{UINT64_C(0x100000000) + 1920000, 0, 1}, BLADERF_ERR_RANGE},
            {{UINT64_MAX, 1920001, 1}, BLADERF_ERR_RANGE},
            {{1920000, UINT64_MAX, 1}, BLADERF_ERR_RANGE},
            {{UINT32_MAX, 1, 1}, BLADERF_ERR_RANGE},
            {{1920000, 0, 0}, BLADERF_ERR_INVAL},
        };
        raw_rate = 1920000;
        *rx_control = 0xff;
        *tx_control = 0xff;
        rx_filter = BLADERF_RFIC_RXFIR_DEC4;
        tx_filter = BLADERF_RFIC_TXFIR_INT4;
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_INIT(&data.sync_admission[dir]);
        }
        for (int mode = BLADERF_TUNING_MODE_HOST;
             mode <= BLADERF_TUNING_MODE_FPGA; ++mode) {
            data.rfic = &rfic_host_control;
            if (mode == BLADERF_TUNING_MODE_FPGA) {
                data.rfic = &rfic_fpga_control;
            }
            for (int ch = 0; ch < 4; ++ch) {
                for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
                    struct bladerf_rational_rate rate = cases[i].rate;
                    struct bladerf_rational_rate actual = {
                        .integer = 123, .num = 456, .den = 789,
                    };
                    rate_writes = 0;
                    const int result = bladerf_set_rational_sample_rate(
                        &dev, ch, &rate, &actual);
                    bool valid = result == cases[i].status &&
                                 actual.integer == 123 && actual.num == 456 &&
                                 actual.den == 789;
                    if (cases[i].status == 0) {
                        valid = result == 0 && actual.integer == 1920000 &&
                                actual.num == 0 && actual.den == 1;
                    }
                    if (!valid || rate_writes != 0) {
                        fprintf(stderr, "mode=%d ch=%d rational case=%zu "
                                "status=%d writes=%u\n", mode, ch, i,
                                result, rate_writes);
                        ++failures;
                    }
                }
            }
        }
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_DESTROY(&data.sync_admission[dir]);
        }
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--rate-idempotent") == 0) {
        const struct {
            bladerf_sample_rate initial, requested, readback;
        } retries[] = {
            {10000000, 20000000, 20000000},
            {10000000, 12288000, 10000000},
            {48000000, 1000000, 48000000},
        };
        const struct {
            bladerf_sample_rate raw, requested;
            uint8_t filters;
            bladerf_feature feature;
            bool low_filters, no_op;
        } cases[] = {
            {1920000, 1920000, 0xff, BLADERF_FEATURE_DEFAULT, true, true},
            {11520000, 11520000, 0xff, BLADERF_FEATURE_DEFAULT, false, true},
            {61440000, 61440000, 0xff, BLADERF_FEATURE_DEFAULT, false, true},
            {1920000, 2000000, 0xff, BLADERF_FEATURE_DEFAULT, true, false},
            {1920000, 1920000, 0xff, BLADERF_FEATURE_DEFAULT, false, false},
            {30720000, 61440000, 0, BLADERF_FEATURE_DEFAULT, false, false},
            {61440000, 122880000, 0, BLADERF_FEATURE_OVERSAMPLE, false, false},
        };
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_INIT(&data.sync_admission[dir]);
        }
        for (int mode = BLADERF_TUNING_MODE_HOST;
             mode <= BLADERF_TUNING_MODE_FPGA; ++mode) {
            data.rfic = &rfic_host_control;
            if (mode == BLADERF_TUNING_MODE_FPGA) {
                data.rfic = &rfic_fpga_control;
            }
            for (int ch = 0; ch < 4; ++ch) {
                dev.feature = BLADERF_FEATURE_DEFAULT;
                *rx_control = 0xff;
                *tx_control = 0xff;
                for (size_t i = 0; i < ARRAY_SIZE(retries); ++i) {
                    raw_rate = retries[i].initial;
                    rate_writes = 0;
                    const int failed = bladerf_set_sample_rate(
                        &dev, ch, retries[i].requested, NULL);
                    raw_rate = retries[i].readback;
                    apply_rate = true;
                    const int retry = bladerf_set_sample_rate(
                        &dev, ch, raw_rate, NULL);
                    apply_rate = false;
                    if (failed != BLADERF_ERR_UNEXPECTED || retry || rate_writes != 2) {
                        fprintf(stderr, "mode=%d ch=%d rate=%u retry=%u "
                                "error=%d retry_status=%d writes=%u\n",
                                mode, ch, retries[i].requested, retries[i].readback,
                                failed, retry, rate_writes);
                        ++failures;
                    }
                }
                for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
                    raw_rate = cases[i].raw;
                    *rx_control = cases[i].filters ? 0xff : 0xd4;
                    *tx_control = cases[i].filters ? 0xff : 0xc0;
                    dev.feature = cases[i].feature;
                    rx_filter = BLADERF_RFIC_RXFIR_DEFAULT;
                    tx_filter = BLADERF_RFIC_TXFIR_DEFAULT;
                    if (cases[i].low_filters) {
                        rx_filter = BLADERF_RFIC_RXFIR_DEC4;
                        tx_filter = BLADERF_RFIC_TXFIR_INT4;
                    }
                    rate_writes = 0;
                    bladerf_sample_rate actual = 0;
                    const int result = bladerf_set_sample_rate(
                        &dev, ch, cases[i].requested, &actual);
                    bool valid = result == BLADERF_ERR_UNEXPECTED &&
                                 rate_writes == 1;
                    if (cases[i].no_op) {
                        valid = result == 0 && rate_writes == 0 &&
                                actual == cases[i].requested;
                    }
                    if (!valid) {
                        fprintf(stderr, "mode=%d ch=%d case=%zu status=%d "
                                "actual=%u writes=%u\n", mode, ch, i,
                                result, actual, rate_writes);
                        ++failures;
                    }
                }
            }
        }
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_DESTROY(&data.sync_admission[dir]);
        }
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    const bool armed_controls =
        argc == 2 && strcmp(argv[1], "--armed-controls") == 0;
    const bool armed_rate =
        armed_controls ||
        (argc == 2 && strcmp(argv[1], "--armed-stable-rate") == 0);
    if (armed_rate || (argc == 2 && strcmp(argv[1], "--rate-admission-deadline") == 0)) {
        const unsigned int timeouts[] = { 40, 500, 0 };
        struct sync_worker worker     = { .state = SYNC_WORKER_STATE_RUNNING };
        int16_t samples[2]            = { 0 };
        data.rfic                     = &rfic_host_control;
        dev.rate_streams              = data.sync;
        raw_rate                      = 10000000;
        *rx_control                   = 0xff;
        *tx_control                   = 0xff;
        hold_rate_write               = !armed_rate;
        alarm(10);
        pthread_barrier_init(&rate_write_started, NULL, 2);
        MUTEX_INIT(&worker.state_lock);
        for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
            data.sync[dir].admission = &data.sync_admission[dir];
            MUTEX_INIT(data.sync[dir].admission);
            COND_INIT(&data.sync[dir].drained);
        }
        for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
            struct bladerf_sync *sync = &data.sync[dir];
            sync_buffer_status buffer;
            int16_t storage[4]                     = { 0 };
            void *buffers[]                        = { storage };
            sync->dev                              = &dev;
            sync->initialized                      = true;
            sync->stream_config.layout             = dir;
            sync->stream_config.bytes_per_sample   = sizeof(samples);
            sync->stream_config.samples_per_buffer = 2;
            sync->buf_mgmt.buffers                 = buffers;
            sync->buf_mgmt.num_buffers             = ARRAY_SIZE(buffers);
            sync->meta.samples_per_ts              = 1;
            sync->buf_mgmt.status                  = &buffer;
            sync->worker                           = &worker;
            MUTEX_INIT(&sync->lock);
            MUTEX_INIT(&sync->buf_mgmt.lock);
            COND_INIT(&sync->buf_mgmt.buf_ready);
            if (armed_controls) {
                failures += !rate_while_armed(sync, false, REENABLE_CHANNEL);
                failures += !rate_while_armed(sync, false, NO_GAIN_TABLE);
                failures += !rate_while_armed(sync, false, RETRY_ENABLE);
                if (dir == BLADERF_RX) {
                    failures += !rate_while_armed(sync, false, RETUNE_SELECTED);
                    failures += !rate_while_armed(sync, false, RETUNE_APPLIED);
                    failures += !rate_while_armed(sync, false, CALIBRATE_SELECTED);
                    failures += !rate_while_armed(sync, false, CALIBRATE_APPLIED);
                    failures += !rate_while_armed(sync, false, CONCURRENT_GAIN);
                }
            } else if (armed_rate) {
                for (int rational = 0; rational <= 1; ++rational) {
                    failures += !rate_while_armed(sync, rational, SAME_RATE);
                    failures += !rate_while_armed(sync, rational, SAME_SHARED_RATE);
                    failures += !rate_while_armed(sync, rational, DIFFERENT_RATE);
                    if (dir == BLADERF_RX) {
                        failures += !rate_while_armed(sync, rational, WAITING_RX_MASTER);
                        failures += !rate_while_armed(sync, rational, WAITING_RX_SLAVE);
                        failures += !rate_while_armed(sync, rational, TRIGGER_READ_ERROR);
                    }
                }
                failures += !rate_while_armed(sync, false, REPAIR_FIR);
                failures += !rate_while_armed(sync, false, REAPPLY_OVERSAMPLE);
                failures += !rate_while_armed(sync, false, RESTORE_ROUTE);
                failures += !rate_while_armed(sync, false, CONCURRENT_RATE);
                failures += !rate_while_armed(sync, true, CHANGE_FEATURE);
            }
            for (size_t i = 0; !armed_rate && i < ARRAY_SIZE(timeouts); ++i) {
                struct timespec start, end;
                THREAD setter;
                void *result;
                const unsigned int timeout = timeouts[i];
                buffer                     = SYNC_BUFFER_IN_FLIGHT;
                sync->state                = SYNC_STATE_WAIT_FOR_BUFFER;
                if (timeout != 500) {
                    sync->state = SYNC_STATE_BUFFER_READY;
                }
                if (THREAD_CREATE(&setter, change_rate, sync) != 0) {
                    return EXIT_FAILURE;
                }
                pthread_barrier_wait(&rate_write_started);
                clock_gettime(CLOCK_MONOTONIC, &start);
                int status;
                if (dir == BLADERF_RX) {
                    status = bladerf_sync_rx(&dev, samples, 1, NULL, timeout);
                } else {
                    status = bladerf_sync_tx(&dev, samples, 1, NULL, timeout);
                }
                clock_gettime(CLOCK_MONOTONIC, &end);
                THREAD_JOIN(setter, &result);
                int64_t elapsed = (end.tv_sec - start.tv_sec) * INT64_C(1000) +
                                  (end.tv_nsec - start.tv_nsec) / 1000000;
                bool valid = status == BLADERF_ERR_TIMEOUT &&
                             elapsed >= timeout - 2 && elapsed < timeout + 150;
                if (timeout == 0) {
                    valid = status == 0 && elapsed >= 150;
                }
                printf("dir=%d timeout=%u status=%d elapsed=%" PRId64 " ms\n",
                       dir, timeout, status, elapsed);
                failures +=
                    !valid || (intptr_t)result != BLADERF_ERR_UNEXPECTED;
            }
            COND_DESTROY(&sync->buf_mgmt.buf_ready);
            MUTEX_DESTROY(&sync->buf_mgmt.lock);
            MUTEX_DESTROY(&sync->lock);
        }
        for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
            COND_DESTROY(&data.sync[dir].drained);
            MUTEX_DESTROY(data.sync[dir].admission);
        }
        MUTEX_DESTROY(&worker.state_lock);
        pthread_barrier_destroy(&rate_write_started);
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--stream-admission") == 0) {
        struct stream_probe probe = { .dev = &dev };
        THREAD thread;
        int wait_status = 0;
        for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
            data.sync[dir].initialized         = true;
            data.sync[dir].meta.samples_per_ts = 1;
            MUTEX_INIT(&data.sync[dir].lock);
        }
#ifdef BLADERF_TEST_STREAM_ADMISSION
        for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
            data.sync[dir].admission = &data.sync_admission[dir];
            MUTEX_INIT(data.sync[dir].admission);
            COND_INIT(&data.sync[dir].drained);
        }
#endif
        MUTEX_INIT(&probe.lock);
        COND_INIT(&probe.complete);
        MUTEX_LOCK(&dev.lock);
        const int status = THREAD_CREATE(&thread, probe_streams, &probe);
        if (status == THREAD_SUCCESS) {
            MUTEX_LOCK(&probe.lock);
            while (!probe.done && wait_status == 0) {
                wait_status = COND_TIMED_WAIT(&probe.complete, &probe.lock, 1000);
            }
            failures += !probe.done;
            MUTEX_UNLOCK(&probe.lock);
        } else {
            ++failures;
        }
        MUTEX_UNLOCK(&dev.lock);
        if (status == THREAD_SUCCESS) {
            THREAD_JOIN(thread, NULL);
            failures += probe.rx_status != 0 || probe.tx_status != 0;
        }
        pthread_cond_destroy(&probe.complete);
        MUTEX_DESTROY(&probe.lock);
        MUTEX_DESTROY(&data.sync[BLADERF_RX].lock);
        MUTEX_DESTROY(&data.sync[BLADERF_TX].lock);
#ifdef BLADERF_TEST_STREAM_ADMISSION
        for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
            COND_DESTROY(&data.sync[dir].drained);
            MUTEX_DESTROY(data.sync[dir].admission);
        }
#endif
        MUTEX_DESTROY(&dev.lock);
        if (failures != 0) {
            fprintf(stderr, "Sync data paths blocked by RF control: wait=%d "
                    "RX=%d TX=%d\n", wait_status, probe.rx_status, probe.tx_status);
        }
        return failures != 0;
    }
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
            if (active >= 0 && mode != BLADERF_TUNING_MODE_HOST) {
                expected = BLADERF_ERR_INVAL;
            }
            if (status != expected ||
                (active >= 0 && (controller_calls != (expected == 0) ||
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
