/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2018 Nuand LLC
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

#include <stdlib.h>
#include <string.h>

#include "ad936x_helpers.h"
#include "board/board.h"
#include "capabilities.h"
#include "common.h"
#include "conversions.h"
#include "nios_pkt_16x64.h"
#include "streaming/format.h"


/******************************************************************************/
/* Constants */
/******************************************************************************/

/* Board state to string map */
char const *bladerf2_state_to_string[] = {
    [STATE_UNINITIALIZED]   = "Uninitialized",
    [STATE_FIRMWARE_LOADED] = "Firmware Loaded",
    [STATE_FPGA_LOADED]     = "FPGA Loaded",
    [STATE_INITIALIZED]     = "Initialized",
};


/******************************************************************************/
/* Sample format control */
/******************************************************************************/

static inline int requires_timestamps(bladerf_format format, bool *required)
{
    switch (format) {
        case BLADERF_FORMAT_SC8_Q7_META:
        case BLADERF_FORMAT_SC16_Q11_META:
        case BLADERF_FORMAT_PACKET_META:
            *required = true;
            break;

        case BLADERF_FORMAT_SC8_Q7:
        case BLADERF_FORMAT_SC16_Q11:
        case BLADERF_FORMAT_SC16_Q11_PACKED:
            *required = false;
            break;

        default:
            return BLADERF_ERR_INVAL;
    }

    return 0;
}

int perform_format_config(struct bladerf *dev,
                          bladerf_channel_layout layout,
                          bladerf_format format,
                          bool *resume_rx)
{
    CHECK_BOARD_STATE(STATE_INITIALIZED);

    struct bladerf2_board_data *board_data = dev->board_data;
    const bladerf_direction dir = layout & BLADERF_DIRECTION_MASK;
    const bool synchronous = resume_rx != NULL;
    bool use_timestamps;
    bladerf_channel other;
    uint32_t gpio_val;
    int status;

    status = requires_timestamps(format, &use_timestamps);
    if (status != 0) {
        log_debug("%s: Invalid format: %d\n", __FUNCTION__, format);
        return status;
    }

    switch (dir) {
        case BLADERF_RX:
            other = BLADERF_TX;
            break;

        case BLADERF_TX:
            other = BLADERF_RX;
            break;

        default:
            log_debug("Invalid direction: %d\n", dir);
            return BLADERF_ERR_INVAL;
    }

    if (board_data->module_format[other] != (bladerf_format)-1 &&
        board_data->module_format[other] != format) {
        log_debug("Format conflict detected: requested=%d, other=%d\n",
                  format, board_data->module_format[other]);
        return BLADERF_ERR_INVAL;
    }

    CHECK_STATUS(dev->backend->config_gpio_read(dev, &gpio_val));
    const uint32_t previous_gpio = gpio_val;

    if (use_timestamps) {
        gpio_val |= BLADERF_GPIO_TIMESTAMP;
    } else {
        if ((gpio_val & BLADERF_GPIO_TIMESTAMP) && dev->latest_rx_retune) {
            bladerf_timestamp now;
            CHECK_STATUS(dev->board->get_timestamp(dev, BLADERF_RX, &now));
            if (now >= dev->pending_rx_route) {
                dev->pending_rx_route = 0;
            }
            if (now >= dev->latest_rx_retune) {
                dev->latest_rx_retune = 0;
            }
        }
        gpio_val &= ~BLADERF_GPIO_TIMESTAMP;
    }

    if (format == BLADERF_FORMAT_PACKET_META) {
       gpio_val |= BLADERF_GPIO_PACKET | BLADERF_GPIO_TIMESTAMP;
    } else {
       gpio_val &= ~BLADERF_GPIO_PACKET;
    }

    if (format == BLADERF_FORMAT_SC8_Q7 || format == BLADERF_FORMAT_SC8_Q7_META) {
       gpio_val |= BLADERF_GPIO_8BIT_MODE;
    } else {
       gpio_val &= ~BLADERF_GPIO_8BIT_MODE;
    }

    if (format == BLADERF_FORMAT_SC16_Q11_PACKED) {
       gpio_val |= BLADERF_GPIO_HIGHLY_PACKED_MODE;
    } else {
       gpio_val &= ~BLADERF_GPIO_HIGHLY_PACKED_MODE;
    }

    if (synchronous && board_data->sync[dir].initialized &&
        board_data->sync[dir].stream_config.format != format) {
        board_data->module_format[dir] = (bladerf_format)-1;
        if (dir == BLADERF_TX) {
            CHECK_STATUS(sync_retire_tx(&board_data->sync[dir], false));
        } else {
            CHECK_STATUS(sync_deinit(&board_data->sync[dir]));
        }
    }

    bool restart_rx = false;
    if (synchronous) {
        *resume_rx = false;
    }
    if (dir == BLADERF_RX &&
        (gpio_val != previous_gpio || board_data->backend_pending[dir])) {
        uint32_t reg;
        CHECK_STATUS(dev->backend->rffe_control_read(dev, &reg));
        restart_rx = _rffe_dir_enabled(reg, dir);
        if (synchronous && restart_rx) {
            const unsigned int active =
                _rffe_ch_enabled(reg, BLADERF_CHANNEL_RX(0)) +
                _rffe_ch_enabled(reg, BLADERF_CHANNEL_RX(1));
            const unsigned int requested = layout == BLADERF_RX_X2 ? 2 : 1;
            *resume_rx = active == requested;
        }
        if (restart_rx || board_data->backend_pending[dir]) {
            board_data->backend_pending[dir] = true;
            CHECK_STATUS(dev->backend->enable_module(dev, dir, false));
            board_data->backend_pending[dir] = restart_rx;
        }
    }

    if (dir == BLADERF_TX && gpio_val != previous_gpio &&
        board_data->module_format[BLADERF_RX] == (bladerf_format)-1) {
        uint32_t reg;
        CHECK_STATUS(dev->backend->rffe_control_read(dev, &reg));
        if (_rffe_dir_enabled(reg, BLADERF_RX)) {
            board_data->backend_pending[BLADERF_RX] = true;
        }
    }

    status = dev->backend->config_gpio_write(dev, gpio_val);
    if (status == 0 && !use_timestamps &&
        !board_data->sync[BLADERF_TX].initialized) {
        board_data->sync[BLADERF_TX].meta.last_burst_end = 0;
    }
    if (restart_rx && (!synchronous || status != 0)) {
        int resume = dev->backend->enable_module(dev, dir, true);
        board_data->backend_pending[dir] = resume != 0;
        if (status == 0) {
            status = resume;
        }
    }
    if (status != 0) {
        return status;
    }

    board_data->dormant_x1_peer_mask[dir] = 0;
    if (board_data->module_format[dir] != format) {
        board_data->module_format[dir] = format;
        check_total_sample_rate(dev);
    }

    return 0;
}

int perform_format_deconfig(struct bladerf *dev, bladerf_direction dir)
{
    struct bladerf2_board_data *board_data = dev->board_data;

    switch (dir) {
        case BLADERF_RX:
        case BLADERF_TX:
            /* We'll reconfigure the HW when we call perform_format_config,
             * so we just need to update our stored information */
            board_data->module_format[dir] = -1;
            break;

        default:
            log_debug("%s: Invalid direction: %d\n", __FUNCTION__, dir);
            return BLADERF_ERR_INVAL;
    }

    return 0;
}


/******************************************************************************/
/* Size checks */
/******************************************************************************/

bool is_valid_fpga_size(struct bladerf *dev, bladerf_fpga_size fpga, size_t len)
{
    /* We do not build FPGAs with compression enabled. Therfore, they
     * will always have a fixed file size.
     */
    char const env_override[] = "BLADERF_SKIP_FPGA_SIZE_CHECK";

    bool valid;
    size_t expected;
    int status;

    status = dev->board->get_fpga_bytes(dev, &expected);
    if (status < 0) {
        log_error(
            "Error %d querying FPGA size.\n",
            status);
        return false;
    }

    /* Provide a means to override this check. This is intended to allow
     * folks who know what they're doing to work around this quickly without
     * needing to make a code change. (e.g., someone building a custom FPGA
     * image that enables compressoin) */
    if (getenv(env_override)) {
        log_info("Overriding FPGA size check per %s\n", env_override);
        valid = true;
    } else if (expected > 0) {
        valid = (len == expected);
    } else {
        log_debug("Unknown FPGA type (%d). Using relaxed size criteria.\n",
                  fpga);

        if (len < (1 * 1024 * 1024)) {
            valid = false;
        } else if (len >
                   (dev->flash_arch->tsize_bytes - BLADERF_FLASH_ADDR_FPGA)) {
            valid = false;
        } else {
            valid = true;
        }
    }

    if (!valid) {
        log_warning("Detected potentially incorrect FPGA file (length was %d, "
                    "expected %d).\n",
                    len, expected);

        log_debug("If you are certain this file is valid, you may define\n"
                  "BLADERF_SKIP_FPGA_SIZE_CHECK in your environment to skip "
                  "this check.\n\n");
    }

    return valid;
}

bool is_valid_fw_size(size_t len)
{
    /* Simple FW applications generally are significantly larger than this
     */
    if (len < (50 * 1024)) {
        return false;
    } else if (len > BLADERF_FLASH_BYTE_LEN_FIRMWARE) {
        return false;
    } else {
        return true;
    }
}

void bladerf2_invalidate_tuning_modes(struct bladerf *dev)
{
    struct bladerf2_board_data *board_data = dev->board_data;
    board_data->tuning_modes = 0;
    board_data->tuning_modes_state = TUNING_MODES_UNKNOWN;
    board_data->fpga_rx_switchover_hz = 0;
}

int bladerf2_get_tuning_modes(struct bladerf *dev)
{
    struct bladerf2_board_data *board_data = dev->board_data;
    uint32_t modes;
    int status;

    bladerf2_invalidate_tuning_modes(dev);
    status = dev->backend->get_tuning_modes(dev, &modes);

    if (status == BLADERF_ERR_UNSUPPORTED) {
        board_data->tuning_modes_state = TUNING_MODES_LEGACY;
        /* Released images predating the control metadata used a 3 GHz RX split. */
        board_data->fpga_rx_switchover_hz = UINT64_C(3000000000);
        log_debug("Tuning modes query unsupported; using legacy policy.\n");
        return 0;
    }
    if (status != 0) {
        return status;
    }

    board_data->tuning_modes = modes;
    board_data->tuning_modes_state = TUNING_MODES_VALID;
    log_debug("Device tuning modes: host=%u fpga=%u (mask=0x%08" PRIx32 ")\n",
              !!(modes & BLADE_TUNING_MODE_HOST),
              !!(modes & BLADE_TUNING_MODE_FPGA), modes);
    return 0;
}

bool bladerf2_tuning_mode_supported(struct bladerf *dev, bladerf_tuning_mode mode)
{
    struct bladerf2_board_data *board_data = dev->board_data;
    uint32_t bit;

    switch (mode) {
        case BLADERF_TUNING_MODE_HOST: bit = BLADE_TUNING_MODE_HOST; break;
        case BLADERF_TUNING_MODE_FPGA: bit = BLADE_TUNING_MODE_FPGA; break;
        default: return false;
    }
    return board_data->tuning_modes_state == TUNING_MODES_LEGACY ||
           (board_data->tuning_modes_state == TUNING_MODES_VALID &&
            (board_data->tuning_modes & bit));
}

int default_tuning_mode(struct bladerf *dev, bladerf_tuning_mode *mode_out)
{
    struct bladerf2_board_data *board_data = dev->board_data;
    bladerf_tuning_mode mode;
    char const *env_var = getenv("BLADERF_MICRO2_RX_SWITCHOVER_FREQ");
    extern struct controller_fns const rfic_fpga_control;

    mode = BLADERF_TUNING_MODE_HOST;

    board_data->rx_switchover_hz = 0;
    if (env_var != NULL) {
        bool valid;
        board_data->rx_switchover_hz =
            str2bladerf_frequency(env_var, bladerf2_rx_frequency_range.min,
                                  bladerf2_rx_frequency_range.max, &valid);
        if (!valid) {
            board_data->rx_switchover_hz = 0;
            log_error("Invalid BLADERF_MICRO2_RX_SWITCHOVER_FREQ: %s\n", env_var);
        } else {
            log_info("BLADERF_MICRO2_RX_SWITCHOVER_FREQ frequency override: %"
                PRIu64 " Hz\n", board_data->rx_switchover_hz);
        }
    }

    if (board_data->tuning_modes_state == TUNING_MODES_UNKNOWN) {
        return BLADERF_ERR_NOT_INIT;
    }
    if (board_data->tuning_modes_state == TUNING_MODES_VALID) {
        /* Preserve the host preference when both implementations are allowed.
         * Readiness is checked by set_tuning_mode(), without changing policy. */
        if (bladerf2_tuning_mode_supported(dev, BLADERF_TUNING_MODE_HOST)) {
            mode = BLADERF_TUNING_MODE_HOST;
        } else if (bladerf2_tuning_mode_supported(dev, BLADERF_TUNING_MODE_FPGA)) {
            mode = BLADERF_TUNING_MODE_FPGA;
        } else {
            log_error("Device advertises no supported tuning mode.\n");
            return BLADERF_ERR_UNSUPPORTED;
        }

        env_var = getenv("BLADERF_DEFAULT_TUNING_MODE");
        if (env_var != NULL) {
            if (!strcasecmp("host", env_var)) {
                mode = BLADERF_TUNING_MODE_HOST;
            } else if (!strcasecmp("fpga", env_var)) {
                mode = BLADERF_TUNING_MODE_FPGA;
            } else {
                log_debug("Invalid tuning mode override: %s\n", env_var);
            }
        }
        if (!bladerf2_tuning_mode_supported(dev, mode)) {
            log_error("Device does not support the requested tuning mode: %s\n",
                      tuningmode2str(mode));
            return BLADERF_ERR_UNSUPPORTED;
        }
        log_debug("Default tuning mode: %s\n", tuningmode2str(mode));
        *mode_out = mode;
        return 0;
    }

    /* Detect TX FPGA bug and report warning */
    if (BLADERF_TUNING_MODE_FPGA == mode && rfic_fpga_control.is_present(dev) &&
        version_fields_less_than(&board_data->fpga_version, 0, 10, 2)) {
        log_warning("FPGA v%u.%u.%u has errata related to FPGA-based tuning; "
                    "defaulting to host-based tuning. To use FPGA-based "
                    "tuning, update to FPGA v%u.%u.%u, or set the "
                    "BLADERF_DEFAULT_TUNING_MODE enviroment variable to "
                    "'fpga'.\n",
                    board_data->fpga_version.major,
                    board_data->fpga_version.minor,
                    board_data->fpga_version.patch, 0, 10, 2);
        mode = BLADERF_TUNING_MODE_HOST;
    }

    env_var = getenv("BLADERF_DEFAULT_TUNING_MODE");

    if (env_var != NULL) {
        if (!strcasecmp("host", env_var)) {
            mode = BLADERF_TUNING_MODE_HOST;
        } else if (!strcasecmp("fpga", env_var)) {
            /* Capability check */
            if (!have_cap(board_data->capabilities, BLADERF_CAP_FPGA_TUNING)) {
                log_error("The loaded FPGA version (%u.%u.%u) does not support "
                          "the tuning mode being used to override the default. "
                          "Ignoring BLADERF_DEFAULT_TUNING_MODE.\n",
                          board_data->fpga_version.major,
                          board_data->fpga_version.minor,
                          board_data->fpga_version.patch);
            } else {
                mode = BLADERF_TUNING_MODE_FPGA;
            }
        } else {
            log_debug("Invalid tuning mode override: %s\n", env_var);
        }
    }

    /* Check if the FPGA actually has RFIC control built in */
    if (BLADERF_TUNING_MODE_FPGA == mode &&
        !rfic_fpga_control.is_present(dev)) {
        log_debug("FPGA does not have RFIC tuning capabilities, "
                  "defaulting to host-based control.\n");
        mode = BLADERF_TUNING_MODE_HOST;
    }

    switch (mode) {
        case BLADERF_TUNING_MODE_HOST:
            log_debug("Default tuning mode: Host\n");
            break;
        case BLADERF_TUNING_MODE_FPGA:
            log_debug("Default tuning mode: FPGA\n");
            break;
        default:
            assert(!"Bug encountered.");
            mode = BLADERF_TUNING_MODE_HOST;
    }

    *mode_out = mode;
    return 0;
}


/******************************************************************************/
/* Misc */
/******************************************************************************/

bool check_total_sample_rate(struct bladerf *dev)
{
    int status;
    uint32_t reg;
    size_t i;

    const struct bladerf2_board_data *board_data = dev->board_data;
    uint64_t bytes_per_second      = 0;
    size_t active_channels         = 0;

    const uint64_t recommended_bytes_per_second = 320000000;

    /* Read RFFE control register */
    status = dev->backend->rffe_control_read(dev, &reg);
    if (status < 0) {
        return false;
    }

    /* Accumulate sample payload for all active channels */
    if (_rffe_dir_enabled(reg, BLADERF_RX) &&
        board_data->module_format[BLADERF_RX] != (bladerf_format)-1) {
        bladerf_sample_rate rx_rate;

        status =
            dev->board->get_sample_rate(dev, BLADERF_CHANNEL_RX(0), &rx_rate);
        if (status < 0) {
            return false;
        }

        for (i = 0; i < dev->board->get_channel_count(dev, BLADERF_RX); ++i) {
            if (_rffe_ch_enabled(reg, BLADERF_CHANNEL_RX(i))) {
                bytes_per_second += (uint64_t)rx_rate *
                    samples_to_bytes(board_data->module_format[BLADERF_RX], 1);
                ++active_channels;
            }
        }
    }

    if (_rffe_dir_enabled(reg, BLADERF_TX) &&
        board_data->module_format[BLADERF_TX] != (bladerf_format)-1) {
        bladerf_sample_rate tx_rate;

        status =
            dev->board->get_sample_rate(dev, BLADERF_CHANNEL_TX(0), &tx_rate);
        if (status < 0) {
            return false;
        }

        for (i = 0; i < dev->board->get_channel_count(dev, BLADERF_TX); ++i) {
            if (_rffe_ch_enabled(reg, BLADERF_CHANNEL_TX(i))) {
                bytes_per_second += (uint64_t)tx_rate *
                    samples_to_bytes(board_data->module_format[BLADERF_TX], 1);
                ++active_channels;
            }
        }
    }

    log_verbose("%s: %zu active channels, %g MB/s sample payload\n",
                __FUNCTION__, active_channels, bytes_per_second / 1e6);

    if (bytes_per_second > recommended_bytes_per_second) {
        log_warning("The total sample throughput for the %zu active channel%s, "
                    "%g MB/s, is greater than the recommended maximum sample "
                    "throughput, %g MB/s. You may experience dropped samples "
                    "unless the sample rate is reduced, or some channels are "
                    "deactivated.\n",
                    active_channels, (active_channels == 1 ? "" : "s"),
                    bytes_per_second / 1e6, recommended_bytes_per_second / 1e6);
        return false;
    }

    return true;
}

/* A quick tune changes one live port without updating the host PHY.
 * The next no-OS port setter programs both directions from that PHY. */
int bladerf2_sync_peer_port(struct bladerf *dev, bladerf_channel ch)
{
    struct bladerf2_board_data *data = dev->board_data;
    const bool tx = BLADERF_CHANNEL_IS_TX(ch);
    uint64_t value;

    if ((tx && !data->quick_tune_rx_profile) ||
        (!tx && !data->quick_tune_tx_profile)) {
        return 0;
    }
    CHECK_STATUS(dev->backend->ad9361_spi_read(
        dev, AD936X_READ | AD936X_CNT(1) | AD936X_REG_INPUT_SELECT, &value));
    const uint8_t ports = value >> AD936X_SPI_FIRST_BYTE_SHIFT;
    if (!tx) {
        data->phy->pdata->rf_tx_output_sel = (ports & AD936X_TX_OUTPUT_MASK) != 0;
    } else if ((ports & AD936X_RX_INPUT_MASK) == 0x03) {
        data->phy->pdata->rf_rx_input_sel = AD936X_A_BALANCED;
    } else if ((ports & AD936X_RX_INPUT_MASK) == 0x0c) {
        data->phy->pdata->rf_rx_input_sel = AD936X_B_BALANCED;
    }
    return 0;
}

bool does_rffe_dir_have_enabled_ch(uint32_t reg, bladerf_direction dir)
{
    switch (dir) {
        case BLADERF_RX:
            return _rffe_ch_enabled(reg, BLADERF_CHANNEL_RX(0)) ||
                   _rffe_ch_enabled(reg, BLADERF_CHANNEL_RX(1));
        case BLADERF_TX:
            return _rffe_ch_enabled(reg, BLADERF_CHANNEL_TX(0)) ||
                   _rffe_ch_enabled(reg, BLADERF_CHANNEL_TX(1));
    }

    return false;
}

int get_gain_offset(struct bladerf *dev, bladerf_channel ch, float *offset)
{
    CHECK_BOARD_STATE(STATE_INITIALIZED);
    NULL_CHECK(offset);

    struct bladerf_gain_range const *ranges = NULL;
    bladerf_frequency frequency             = 0;
    size_t i, ranges_len;

    if (BLADERF_CHANNEL_IS_TX(ch)) {
        ranges     = bladerf2_tx_gain_ranges;
        ranges_len = ARRAY_SIZE(bladerf2_tx_gain_ranges);
    } else {
        ranges     = bladerf2_rx_gain_ranges;
        ranges_len = ARRAY_SIZE(bladerf2_rx_gain_ranges);
        CHECK_STATUS(dev->board->get_frequency(dev, ch, &frequency));
    }

    for (i = 0; i < ranges_len; ++i) {
        struct bladerf_gain_range const *r = &(ranges[i]);
        struct bladerf_range const *rfreq  = &(r->frequency);

        // if the frequency range matches, and the range name is null,
        // then we found our match
        if ((BLADERF_CHANNEL_IS_TX(ch) || is_within_range(rfreq, frequency)) &&
            (NULL == r->name)) {
            *offset = r->offset;
            return 0;
        }
    }

    return BLADERF_ERR_INVAL;
}
