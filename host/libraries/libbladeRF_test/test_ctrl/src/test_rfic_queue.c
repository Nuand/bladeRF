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
#include "board/bladerf2/rfic_host.c"
#include "backend/usb/nios_access.c"

static uint64_t pending_status, final_status;
static unsigned int reads, writes;
static int read_error, write_error;
static bool read_error_once;
static uint32_t rffe_control;
static bool delayed_rate_read, rx_started, enable_retry;
static bool frontend_retry, frontend_error_applied;
static int frontend_error;
static unsigned int frontend_fail_at;
static unsigned int queued_samples, rate_reads;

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
    bool fail = frontend_retry && frontend_error != 0 &&
                (frontend_fail_at == 0 || writes == frontend_fail_at);
    if (fail && !frontend_error_applied) {
        return frontend_error;
    }
    if (delayed_rate_read) {
        rffe_control =
            1u << _get_rffe_control_bit_for_ch(BLADERF_CHANNEL_RX(0));
        rffe_control |= 1u << _get_rffe_control_bit_for_dir(BLADERF_RX);
    }
    if (enable_retry && (address & 0xff) == BLADERF_RFIC_COMMAND_ENABLE) {
        const bladerf_channel ch = (address >> 8) & 0xf;
        const uint32_t bit = 1u << _get_rffe_control_bit_for_ch(ch);
        if (value != 0) {
            rffe_control |= bit;
        } else {
            rffe_control &= ~bit;
        }
        const uint32_t dir_bit =
            1u << _get_rffe_control_bit_for_dir(BLADERF_RX);
        if (does_rffe_dir_have_enabled_ch(rffe_control, BLADERF_RX)) {
            rffe_control |= dir_bit;
        } else {
            rffe_control &= ~dir_bit;
        }
    }
    if (fail) {
        return frontend_error;
    }
    return write_error;
}

struct transport_state {
    uint8_t request[NIOS_PKT_LEN];
    unsigned int writes, reads, mismatch;
    bool persistent, success;
    int write_error, read_error;
};

static int bulk_transfer(void *driver, uint8_t endpoint, void *buffer,
                         uint32_t length, uint32_t timeout_ms)
{
    struct transport_state *state = driver;
    uint8_t *packet = buffer;
    if (length != NIOS_PKT_LEN || timeout_ms == 0) {
        return BLADERF_ERR_INVAL;
    }
    if (endpoint == PERIPHERAL_EP_OUT) {
        ++state->writes;
        memcpy(state->request, buffer, length);
        return state->write_error;
    }
    if (endpoint != PERIPHERAL_EP_IN) {
        return BLADERF_ERR_INVAL;
    }
    ++state->reads;
    uint8_t target;
    uint16_t address;
    bool write;
    nios_pkt_16x64_unpack(state->request, &target, &write, &address, NULL);
    const bool mismatch = state->mismatch != 0 &&
        (state->reads == 1 || state->persistent);
    if (mismatch) {
        switch (state->mismatch) {
            case 1: address ^= 1; break;
            case 2: target ^= 1; break;
            case 3: write = !write; break;
        }
    }
    uint64_t data = 0x22;
    if (mismatch) {
        data = 0x11;
    }
    nios_pkt_16x64_resp_pack(packet, target, write, address, data, state->success);
    if (mismatch && state->mismatch == 4) {
        packet[NIOS_PKT_16x64_IDX_MAGIC] ^= 1;
    }
    return state->read_error;
}

struct delayed_replies {
    uint8_t queue[8][NIOS_PKT_LEN];
    unsigned int sent, received, register_reads;
    bool timeout, drop;
};

static int delayed_transfer(void *driver, uint8_t endpoint, void *buffer,
                            uint32_t length, uint32_t timeout_ms)
{
    struct delayed_replies *state = driver;
    if (length != NIOS_PKT_LEN || timeout_ms == 0) {
        return BLADERF_ERR_INVAL;
    }
    if (endpoint == PERIPHERAL_EP_OUT && state->sent < ARRAY_SIZE(state->queue)) {
        uint8_t target, address;
        bool write;
        nios_pkt_8x32_unpack(buffer, &target, &write, &address, NULL);
        uint32_t data = 0;
        if (target != NIOS_PKT_8x32_TARGET_VERSION) {
            data = ++state->register_reads;
        }
        nios_pkt_8x32_resp_pack(state->queue[state->sent++], target, write,
                                address, data, true);
        return 0;
    }
    if (endpoint != PERIPHERAL_EP_IN || state->received == state->sent) {
        return BLADERF_ERR_IO;
    }
    if (state->timeout) {
        state->timeout = false;
        if (state->drop) {
            ++state->received;
        }
        return BLADERF_ERR_TIMEOUT;
    }
    memcpy(buffer, state->queue[state->received++], length);
    return 0;
}

static unsigned int backend_changes, primes, sync_deinits, unexpected_callbacks;
static unsigned int backend_fail_at;
static bool backend_error_applied;
static int backend_error, rffe_error;

static int read_rffe(struct bladerf *dev, uint32_t *value)
{
    *value = rffe_control;
    return rffe_error;
}

static int write_rffe(struct bladerf *dev, uint32_t value)
{
    if (frontend_retry && frontend_error != 0 && !frontend_error_applied) {
        return frontend_error;
    }
    rffe_control = value;
    return frontend_error;
}

static unsigned int frequency_reads, frequency_writes;

static int read_frequency(struct bladerf *dev, bladerf_channel ch,
                          bladerf_frequency *frequency)
{
    ++frequency_reads;
    *frequency = 915000000;
    return 0;
}

static int write_frequency(struct bladerf *dev, bladerf_channel ch,
                           bladerf_frequency frequency)
{
    ++frequency_writes;
    return 0;
}

static int enable_backend(struct bladerf *dev, bladerf_direction dir, bool enable)
{
    ++backend_changes;
    const bool fail = enable_retry && backend_changes == backend_fail_at;
    if ((!fail || backend_error_applied) &&
        (delayed_rate_read || enable_retry) && dir == BLADERF_RX) {
        rx_started = enable;
    }
    if (fail) {
        return backend_error;
    }
    return 0;
}

int sync_deinit(struct bladerf_sync *sync)
{
    sync->initialized = false;
    ++sync_deinits;
    return 0;
}

int sync_prime_stream(struct bladerf_sync *sync, unsigned int timeout_ms)
{
    ++primes;
    return 0;
}

int set_ad9361_port_by_freq(struct ad9361_rf_phy *phy, bladerf_channel ch,
                            bool enable, bladerf_frequency frequency,
                            bladerf_frequency rx_switchover_hz)
{
    if (enable_retry) {
        return 0;
    }
    ++unexpected_callbacks;
    return BLADERF_ERR_UNEXPECTED;
}

static int read_sample_rate(struct bladerf *dev, bladerf_channel channel,
                             bladerf_sample_rate *rate)
{
    ++rate_reads;
    *rate = 11520000;
    if (rx_started) {
        queued_samples += *rate / 50;
    }
    return 0;
}

static size_t channel_count(struct bladerf *dev, bladerf_direction dir)
{
    return 2;
}

static uint8_t input_select;

static int read_input_select(struct bladerf *dev, uint16_t cmd, uint64_t *data)
{
    if (cmd != 0x004) {
        return BLADERF_ERR_INVAL;
    }
    *data = (uint64_t)input_select << 56;
    return 0;
}

static int write_input_select(struct bladerf *dev, uint16_t cmd, uint64_t data)
{
    if (cmd != 0x8004) {
        return BLADERF_ERR_INVAL;
    }
    input_select = data >> 56;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--rx-x2-disable-retry") == 0) {
        const struct backend_fns backend = {
            .rffe_control_read = read_rffe, .enable_module = enable_backend,
            .rfic_command_read = read_status, .rfic_command_write = write_command,
        };
        const struct board_fns board = { .get_sample_rate = read_sample_rate,
                                         .get_channel_count = channel_count };
        unsigned int failures = 0;
        enable_retry = frontend_retry = true;
        pending_status = final_status = 1ULL << BLADERF_RFIC_STATUS_WQSUCCESS_SHIFT;
        for (unsigned int lane = 0; lane < 2; ++lane) {
            for (unsigned int command = 0; command <= 2; ++command) {
                for (unsigned int applied = 0; applied <= (command != 0); ++applied) {
                    struct bladerf2_board_data bd = { .state = STATE_UNINITIALIZED };
                    struct bladerf dev = { .board_data = &bd, .board = &board,
                                           .backend = &backend };
                    const bladerf_channel ch = BLADERF_CHANNEL_RX(lane);
                    bd.sync[BLADERF_RX].initialized = true;
                    bd.sync[BLADERF_RX].stream_config.layout = BLADERF_RX_X2;
                    bd.module_format[BLADERF_RX] = BLADERF_FORMAT_SC16_Q11;
                    rffe_control = 0;
                    frontend_error = 0;
                    int start = _rfic_fpga_enable_module(&dev, ch, true);
                    if (start != 0 || !rx_started ||
                        !_rffe_ch_enabled(rffe_control, BLADERF_CHANNEL_RX(0)) ||
                        !_rffe_ch_enabled(rffe_control, BLADERF_CHANNEL_RX(1))) {
                        return 1;
                    }
                    frontend_fail_at = command;
                    frontend_error_applied = applied;
                    if (command != 0) {
                        frontend_error = BLADERF_ERR_IO;
                    }
                    writes = backend_changes = primes = sync_deinits = 0;
                    int first = _rfic_fpga_enable_module(&dev, ch, false);
                    unsigned int disabled = 2;
                    if (command != 0) {
                        disabled = command - 1 + applied;
                    }
                    bool passed = first == frontend_error &&
                        _rffe_ch_enabled(rffe_control, BLADERF_CHANNEL_RX(0)) == (disabled < 1) &&
                        _rffe_ch_enabled(rffe_control, BLADERF_CHANNEL_RX(1)) == (disabled < 2);
                    frontend_error = 0;
                    int retry = _rfic_fpga_enable_module(&dev, ch, false);
                    const unsigned int completed_writes = writes;
                    const unsigned int completed_teardowns = sync_deinits;
                    int repeat = _rfic_fpga_enable_module(&dev, ch, false);
                    passed &= retry == 0 && repeat == 0 && rffe_control == 0 &&
                              !rx_started && !bd.sync[BLADERF_RX].initialized &&
                              bd.module_format[BLADERF_RX] == (bladerf_format)-1 &&
                              !bd.backend_pending[BLADERF_RX] && backend_changes == 1 &&
                              primes == 0 && writes == completed_writes &&
                              sync_deinits == completed_teardowns;
                    printf("lane=%u command=%u applied=%u first=%d retry=%d "
                           "RFFE=0x%x streaming=%d passed=%d\n", lane, command,
                           applied, first, retry, rffe_control, rx_started, passed);
                    failures += !passed;
                }
            }
        }
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--calibrated-rx-route") == 0) {
        const struct backend_fns backend = {
            .rffe_control_read  = read_rffe,
            .rffe_control_write = write_rffe,
            .ad9361_spi_read    = read_input_select,
            .ad9361_spi_write   = write_input_select,
        };
        struct bladerf2_board_data data = { .state = STATE_UNINITIALIZED };
        struct bladerf dev = { .backend = &backend, .board_data = &data };
        struct bladerf_gain_cal_tbl *table =
            &dev.gain_tbls[BLADERF_CHANNEL_RX(1)];
        table->version.major     = 1;
        table->n_entries         = 2;
        table->state             = BLADERF_GAIN_CAL_LOADED;
        table->enabled           = true;
        const uint32_t enabled   = 1u << RFFE_CONTROL_MIMO_RX_EN_1;
        const uint32_t tx_switch = RFFE_CONTROL_SPDT_HIGHBAND
                                   << RFFE_CONTROL_TX_SPDT_1;
        rffe_control = enabled | tx_switch |
                       (RFFE_CONTROL_SPDT_HIGHBAND << RFFE_CONTROL_RX_SPDT_2);
        input_select = 0x43;
        if (_rfic_fpga_select_band(&dev, BLADERF_CHANNEL_RX(0),
                                   2700000000ULL) ||
            input_select != 0x4c ||
            rffe_control !=
                (enabled | tx_switch |
                 (RFFE_CONTROL_SPDT_LOWBAND << RFFE_CONTROL_RX_SPDT_2))) {
            fprintf(stderr, "FPGA high-band route was not corrected for RX2\n");
            return 1;
        }
        input_select = 0x03;
        if (_rfic_fpga_select_band(&dev, BLADERF_CHANNEL_TX(0),
                                   3100000000ULL) ||
            input_select != 0x0c) {
            fprintf(stderr, "TX selection lost the calibrated RX input\n");
            return 1;
        }
        table->enabled = false;
        data.quick_tune_rx_profile = 1;
        data.quick_tune_tx_profile = 1;
        rffe_control = enabled | tx_switch |
                       (1u << RFFE_CONTROL_MIMO_TX_EN_0) |
                       (RFFE_CONTROL_SPDT_HIGHBAND << RFFE_CONTROL_RX_SPDT_2);
        input_select = 0x0c;
        if (_rfic_fpga_select_band(&dev, BLADERF_CHANNEL_TX(0), 3500000000ULL) ||
            input_select != 0x03) {
            fprintf(stderr, "TX selection lost the recalled RX input\n");
            return 1;
        }
        input_select = 0x43;
        if (_rfic_fpga_select_band(&dev, BLADERF_CHANNEL_RX(1), 2700000000ULL) ||
            input_select != 0x03) {
            fprintf(stderr, "RX selection lost the recalled TX output\n");
            return 1;
        }
        return 0;
    }

    if (argc == 2 && (strcmp(argv[1], "--rx-enable-retry") == 0 ||
                      strcmp(argv[1], "--rx-x2-live") == 0 ||
                      strcmp(argv[1], "--rx-enable-frontend-retry") == 0 ||
                      strcmp(argv[1], "--mimo-frequency") == 0)) {
        const bool live_x2 = strcmp(argv[1], "--rx-x2-live") == 0;
        frontend_retry = strcmp(argv[1], "--rx-enable-frontend-retry") == 0;
        const struct backend_fns backend = {
            .rffe_control_read = read_rffe,
            .rffe_control_write = write_rffe,
            .enable_module = enable_backend,
            .rfic_command_read = read_status,
            .rfic_command_write = write_command,
        };
        const struct board_fns board = {
            .get_sample_rate = read_sample_rate,
            .get_channel_count = channel_count,
            .set_frequency = write_frequency,
        };
        const struct controller_fns rfic = { .get_frequency = read_frequency };
        const int errors[] = {
            0, BLADERF_ERR_TIMEOUT, BLADERF_ERR_IO, BLADERF_ERR_NODEV
        };
        unsigned int failures = 0, cases = 0;
        unsigned int last_step = 3;
        if (frontend_retry) {
            last_step = 2;
        }
        enable_retry = true;
        if (strcmp(argv[1], "--mimo-frequency") == 0) {
            struct bladerf2_board_data data            = { .rfic = &rfic };
            struct bladerf dev                         = { .backend    = &backend,
                                                           .board      = &board,
                                                           .board_data = &data };
            data.sync[BLADERF_RX].initialized          = true;
            data.sync[BLADERF_RX].stream_config.layout = BLADERF_RX_X2;
            for (unsigned int lane = 0; lane < 2; ++lane) {
                int status = _rfic_host_enable_module(
                    &dev, BLADERF_CHANNEL_RX(lane), true);
                printf("MIMO RX%u: status=%d frequency reads=%u writes=%u\n",
                       lane + 1, status, frequency_reads, frequency_writes);
                if (status != 0 || frequency_reads != 1 ||
                    frequency_writes != 1) {
                    return 1;
                }
            }
            return 0;
        }
        pending_status = final_status =
            1ULL << BLADERF_RFIC_STATUS_WQSUCCESS_SHIFT;
        for (int mode = 0; mode < 2; ++mode) {
            int (*enable)(struct bladerf *, bladerf_channel, bool) =
                _rfic_host_enable_module;
            if (mode != 0) {
                enable = _rfic_fpga_enable_module;
            }
            for (unsigned int step = 2; step <= last_step; ++step) {
                for (int applied = 0; applied <= 1; ++applied) {
                    for (size_t i = 0; i < ARRAY_SIZE(errors); ++i) {
                        struct bladerf2_board_data data;
                        struct bladerf dev = {
                            .backend = &backend, .board = &board
                        };
                        memset(&data, 0, sizeof(data));
                        dev.board_data = &data;
                        data.rfic = &rfic;
                        rffe_control = backend_changes = 0;
                        backend_fail_at = 0;
                        backend_error_applied = applied;
                        frontend_error_applied = applied;
                        frontend_error = 0;
                        rx_started = false;
                        const int initial = enable(
                            &dev, BLADERF_CHANNEL_RX(0), true);
                        bladerf_channel next = BLADERF_CHANNEL_RX(1);
                        if (live_x2) {
                            data.sync[BLADERF_RX].initialized = true;
                            data.sync[BLADERF_RX].stream_config.layout = BLADERF_RX_X2;
                            next = BLADERF_CHANNEL_RX(applied);
                            primes = 0;
                        }
                        backend_error = errors[i];
                        if (frontend_retry) {
                            frontend_error = errors[i];
                        } else if (backend_error != 0) {
                            backend_fail_at = step;
                        }
                        const int first = enable(&dev, next, true);
                        frontend_error = 0;
                        bool removed_ok = true;
                        if (errors[i] == BLADERF_ERR_NODEV) {
                            const unsigned int before = backend_changes;
                            const unsigned int commands = writes;
                            rffe_error = BLADERF_ERR_NODEV;
                            const int removed = enable(
                                &dev, BLADERF_CHANNEL_RX(1), true);
                            removed_ok = removed == BLADERF_ERR_NODEV &&
                                backend_changes == before && writes == commands;
                            rffe_error = 0;
                        }
                        const int retry = enable(&dev, next, true);
                        const unsigned int recovered = backend_changes;
                        const int repeat = enable(
                            &dev, BLADERF_CHANNEL_RX(1), true);
                        const bool channels_enabled =
                            _rffe_ch_enabled(rffe_control, BLADERF_CHANNEL_RX(0)) &&
                            _rffe_ch_enabled(rffe_control, BLADERF_CHANNEL_RX(1));
                        ++cases;
                        if (initial != 0 || first != errors[i] || retry != 0 ||
                            repeat != 0 || !rx_started || !channels_enabled ||
                            !removed_ok || backend_changes != recovered ||
                            (live_x2 && errors[i] == 0 &&
                             (recovered != 3 || primes != 1)) ||
                            (frontend_retry && recovered != 3)) {
                            fprintf(stderr, "RX enable retry: mode=%d step=%u "
                                    "applied=%d error=%d initial=%d first=%d "
                                    "retry=%d repeat=%d active=%d removed=%d "
                                    "backend=%u\n",
                                    mode, step, applied, errors[i], initial,
                                    first, retry, repeat, rx_started, removed_ok,
                                    recovered);
                            ++failures;
                        }
                        if (live_x2) {
                            data.sync[BLADERF_RX].stream_config.layout = BLADERF_RX_X1;
                            backend_changes = primes = 0;
                            if (errors[i] != 0) {
                                backend_fail_at = step - 1;
                            }
                            const int drop = enable(&dev, next, false);
                            backend_fail_at = 0;
                            const int again = enable(&dev, next, false);
                            const unsigned int reduced = backend_changes;
                            const int keep = enable(&dev, next ^ 2, true);
                            ++cases;
                            if (drop != errors[i] || again != 0 || keep != 0 ||
                                !rx_started || _rffe_ch_enabled(rffe_control, next) ||
                                !_rffe_ch_enabled(rffe_control, next ^ 2) ||
                                backend_changes != reduced ||
                                (errors[i] == 0 && (reduced != 2 || primes != 1))) {
                                fprintf(stderr, "RX X2 to X1: mode=%d lane=%d "
                                        "drop=%d retry=%d keep=%d backend=%u primes=%u\n",
                                        mode, applied, drop, again, keep,
                                        backend_changes, primes);
                                ++failures;
                            }
                        }
                    }
                }
            }
        }
        printf("RX enable retry: %u/%u passed\n", cases - failures, cases);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--rx-startup-latency") == 0) {
        const struct backend_fns backend = {
            .rffe_control_read = read_rffe,
            .enable_module = enable_backend,
            .rfic_command_read = read_status,
            .rfic_command_write = write_command,
        };
        const struct board_fns board = {
            .get_sample_rate = read_sample_rate,
            .get_channel_count = channel_count,
        };
        const struct controller_fns rfic = { .command_mode = RFIC_COMMAND_HOST };
        struct bladerf2_board_data data;
        struct bladerf dev = { .backend = &backend, .board = &board };
        memset(&data, 0, sizeof(data));
        dev.board_data = &data;
        data.rfic = &rfic;
        data.sync[BLADERF_RX].initialized = true;
        data.sync[BLADERF_RX].stream_config.layout = BLADERF_RX_X1;
        pending_status = final_status =
            1ULL << BLADERF_RFIC_STATUS_WQSUCCESS_SHIFT;
        delayed_rate_read = true;
        const int status = _rfic_fpga_enable_module(
            &dev, BLADERF_CHANNEL_RX(0), true);
        const unsigned int capacity = 16 * 4096;
        if (status != 0 || queued_samples > capacity || rate_reads != 1 ||
            backend_changes != 1 || primes != 1) {
            fprintf(stderr, "RX startup: status=%d queued=%u capacity=%u "
                    "rate_reads=%u backend=%u prime=%u\n", status,
                    queued_samples, capacity, rate_reads, backend_changes,
                    primes);
            return 1;
        }
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--rx-enable") == 0) {
        const struct backend_fns backend = {
            .rffe_control_read = read_rffe,
            .enable_module = enable_backend,
        };
        struct bladerf2_board_data data;
        struct bladerf dev = { .backend = &backend };
        unsigned int failures = 0;
        memset(&data, 0, sizeof(data));
        dev.board_data = &data;
        for (int mode = 0; mode < 2; ++mode) {
            for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
                for (int mimo = 0; mimo <= 1; ++mimo) {
                    for (int enable = 0; enable <= 1; ++enable) {
                        const bladerf_channel channel = dir;
                        rffe_control = 0;
                        if (enable) {
                            rffe_control =
                                1u << _get_rffe_control_bit_for_ch(channel);
                            rffe_control |= 1u << _get_rffe_control_bit_for_dir(dir);
                            if (mimo) {
                                rffe_control |= 1u <<
                                    _get_rffe_control_bit_for_ch(channel + 2);
                            }
                        }
                        data.sync[dir].initialized = true;
                        data.sync[dir].stream_config.layout = dir | (mimo << 1);
                        data.module_format[dir] = BLADERF_FORMAT_SC16_Q11;
                        bladerf_format expected_format = BLADERF_FORMAT_SC16_Q11;
                        if (!enable) {
                            expected_format = (bladerf_format)-1;
                        }
                        backend_changes = primes = sync_deinits = unexpected_callbacks = 0;
                        for (unsigned int attempt = 0; attempt < 2; ++attempt) {
                            int status;
                            if (mode == 0) {
                                status = _rfic_host_enable_module(&dev, channel, enable);
                            } else {
                                status = _rfic_fpga_enable_module(&dev, channel, enable);
                            }
                            if (status != 0 || backend_changes || primes ||
                                unexpected_callbacks || sync_deinits != (unsigned int)!enable ||
                                data.sync[dir].initialized != (bool)enable ||
                                data.module_format[dir] != expected_format) {
                                fprintf(stderr, "mode=%d dir=%d mimo=%d enable=%d "
                                        "attempt=%u status=%d sync_deinits=%u\n",
                                        mode, dir, mimo, enable, attempt, status,
                                        sync_deinits);
                                ++failures;
                            }
                        }
                    }
                }
            }
        }
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--late-reply") == 0) {
        const struct usb_fns ops = { .bulk_transfer = delayed_transfer };
        for (int same = 0; same <= 1; ++same) {
            for (int drop = 0; drop <= 1; ++drop) {
                struct delayed_replies state = { .timeout = true, .drop = drop };
                struct bladerf_usb usb = { .fn = &ops, .driver = &state };
                struct bladerf dev = { .backend_data = &usb };
                uint32_t value = 0;
                if (nios_config_read(&dev, &value) != BLADERF_ERR_TIMEOUT) {
                    return EXIT_FAILURE;
                }
                int status;
                if (same) {
                    status = nios_config_read(&dev, &value);
                } else {
                    status = nios_rffe_control_read(&dev, &value);
                }
                if (status != 0 || value != state.register_reads ||
                    state.sent != state.received) {
                    fprintf(stderr, "same=%d dropped=%d: status=%d value=%u "
                            "reads=%u pending=%u\n", same, drop, status, value,
                            state.register_reads, state.sent - state.received);
                    return EXIT_FAILURE;
                }
            }
        }
        return EXIT_SUCCESS;
    }
    if (argc == 2 && strcmp(argv[1], "--responses") == 0) {
        const struct {
            unsigned int mismatch;
            bool persistent, success;
            int write_error, read_error, expected;
            unsigned int reads;
        } cases[] = {
            { 0, false, true, 0, 0, 0, 1 },
            { 1, false, true, 0, 0, 0, 2 },
            { 2, false, true, 0, 0, 0, 2 },
            { 3, false, true, 0, 0, 0, 2 },
            { 4, false, true, 0, 0, 0, 2 },
            { 1, true, true, 0, 0, BLADERF_ERR_UNEXPECTED, 2 },
            { 0, false, false, 0, 0, BLADERF_ERR_FPGA_OP, 1 },
            { 0, false, true, BLADERF_ERR_IO, 0, BLADERF_ERR_IO, 0 },
            { 0, false, true, 0, BLADERF_ERR_TIMEOUT, BLADERF_ERR_TIMEOUT, 1 },
        };
        const struct usb_fns usb_fns = { .bulk_transfer = bulk_transfer };
        unsigned int failures = 0;
        for (unsigned int write = 0; write < 2; ++write) {
            for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
                struct transport_state state = {
                    .mismatch = cases[i].mismatch,
                    .persistent = cases[i].persistent,
                    .success = cases[i].success,
                    .write_error = cases[i].write_error,
                    .read_error = cases[i].read_error,
                };
                struct bladerf_usb usb = { .fn = &usb_fns, .driver = &state };
                struct bladerf dev = { .backend_data = &usb };
                uint64_t value = 0;
                int status;
                if (write) {
                    status = nios_rfic_command_write(&dev, 0x102, 0x3344);
                } else {
                    status = nios_rfic_command_read(&dev, 0x102, &value);
                }
                if (status != cases[i].expected || state.writes != 1 ||
                    state.reads != cases[i].reads ||
                    (!write && status == 0 && value != 0x22)) {
                    fprintf(stderr, "write=%u case=%zu: status=%d OUT=%u "
                            "IN=%u data=%" PRIu64 "\n", write, i, status,
                            state.writes, state.reads, value);
                    ++failures;
                }
            }
        }
        return failures != 0;
    }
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
