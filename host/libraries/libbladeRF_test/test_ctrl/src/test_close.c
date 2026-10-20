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

#include <libbladeRF.h>
#include <libusb.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static int LIBUSB_CALL close_release(libusb_device_handle *handle,
                                     int interface);
static void LIBUSB_CALL close_handle(libusb_device_handle *handle);
static void LIBUSB_CALL close_context(libusb_context *context);
#define libusb_release_interface close_release
#define libusb_close close_handle
#define libusb_exit close_context
#define log_write close_log_write
#include "backend/usb/libusb.c"
#include "backend/usb/usb.c"
#include "board/bladerf2/bladerf2.c"
#define rfic_host_control close_unused_host_control
#include "board/bladerf2/rfic_host.c"
#undef rfic_host_control

static int fpga_status, retune_status, rffe_status, rffe_write_status,
    setting_status, release_status;
static unsigned int retunes, rffe_reads, rffe_writes, resets, errors;
static bool reset_failure;
static unsigned int released, closed, exited, settings, deinitialized;
static bool fpga_initialized;

void close_log_write(bladerf_log_level level, const char *format, ...)
{
    if (level >= BLADERF_LOG_LEVEL_ERROR) {
        ++errors;
    }
}

static int LIBUSB_CALL close_release(libusb_device_handle *handle,
                                     int interface)
{
    ++released;
    return release_status;
}

static void LIBUSB_CALL close_handle(libusb_device_handle *handle)
{
    ++closed;
}

static void LIBUSB_CALL close_context(libusb_context *context)
{
    ++exited;
}

void sync_deinit(struct bladerf_sync *sync)
{
    ++deinitialized;
}

int __real_gpio_set_value(struct gpio_device *gpio, int32_t number, bool value);

int __wrap_gpio_set_value(struct gpio_device *gpio, int32_t number, bool value)
{
    ++resets;
    if (reset_failure) {
        return __real_gpio_set_value(gpio, number, value);
    }
    return 0;
}

static int close_fpga_status(struct bladerf *dev)
{
    return fpga_status;
}

static int close_retunes(struct bladerf *dev, bladerf_channel ch)
{
    ++retunes;
    return retune_status;
}

static int close_rffe_read(struct bladerf *dev, uint32_t *value)
{
    ++rffe_reads;
    *value = 0;
    if (reset_failure && rffe_reads == 1) {
        return 0;
    }
    return rffe_status;
}

static int close_rffe_write(struct bladerf *dev, uint32_t value)
{
    ++rffe_writes;
    if (reset_failure && rffe_writes == 1) {
        return 0;
    }
    return rffe_write_status;
}

static int close_setting(void *driver, uint8_t setting)
{
    ++settings;
    return setting_status;
}

static bool close_fpga_present(struct bladerf *dev)
{
    return true;
}

static int close_fpga_state(struct bladerf *dev,
                            bladerf_rfic_init_state *state)
{
    *state = BLADERF_RFIC_INIT_STATE_OFF;
    if (fpga_initialized) {
        *state = BLADERF_RFIC_INIT_STATE_ON;
    }
    return 0;
}

static int close_fpga_initialize(struct bladerf *dev)
{
    fpga_initialized = true;
    return 0;
}

static int close_fpga_deinitialize(struct bladerf *dev)
{
    fpga_initialized = false;
    return 0;
}

const struct controller_fns rfic_host_control = {
    .get_init_state = _rfic_host_get_init_state,
    .deinitialize   = _rfic_host_deinitialize,
    .standby        = _rfic_host_standby,
    .get_gain_mode  = _rfic_host_get_gain_mode,
};

const struct controller_fns rfic_fpga_control = {
    .is_present     = close_fpga_present,
    .get_init_state = close_fpga_state,
    .initialize     = close_fpga_initialize,
    .deinitialize   = close_fpga_deinitialize,
    .standby        = close_fpga_deinitialize,
};

int main(int argc, char **argv)
{
    const struct controller_fns rfic = {
        .deinitialize = _rfic_host_deinitialize,
        .standby      = _rfic_host_standby,
    };
    const struct board_fns board = {
        .cancel_scheduled_retunes = close_retunes,
        .set_tuning_mode         = bladerf2_set_tuning_mode,
        .get_gain_mode           = bladerf2_get_gain_mode,
    };
    const struct backend_fns backend = {
        .is_fpga_configured = close_fpga_status,
        .rffe_control_read  = close_rffe_read,
        .rffe_control_write = close_rffe_write,
    };
    const struct usb_fns usb_fns = {
        .change_setting = close_setting,
        .close          = lusb_close,
    };
    const struct {
        int fpga, retune, rffe, write;
        unsigned int expected_retunes, expected_reads, expected_resets,
            expected_errors;
        bool invalidated, reset_failure;
    } cases[] = {
        { 1, 0, 0, 0, 2, 1, 1, 0, false, false },
        { BLADERF_ERR_NODEV, 0, 0, 0, 0, 0, 0, 0, true, false },
        { BLADERF_ERR_IO, 0, 0, 0, 0, 1, 1, 0, false, false },
        { 1, BLADERF_ERR_NODEV, 0, 0, 1, 0, 0, 0, true, false },
        { 1, 0, BLADERF_ERR_NODEV, 0, 2, 1, 0, 1, true, false },
        { 1, 0, BLADERF_ERR_IO, 0, 2, 1, 0, 2, false, false },
        { 1, 0, 0, BLADERF_ERR_NODEV, 2, 1, 0, 0, true, false },
        { 1, 0, 0, BLADERF_ERR_IO, 2, 1, 0, 1, false, false },
        { 1, 0, BLADERF_ERR_NODEV, 0, 2, 2, 1, 0, true, true },
        { 1, 0, 0, BLADERF_ERR_NODEV, 2, 2, 1, 0, true, true },
        { 1, 0, BLADERF_ERR_IO, 0, 2, 2, 1, 0, false, true },
        { 1, 0, 0, BLADERF_ERR_IO, 2, 2, 1, 0, false, true },
        { 1, 0, BLADERF_ERR_TIMEOUT, 0, 2, 1, 0, 2, false, false },
        { 1, 0, 0, BLADERF_ERR_TIMEOUT, 2, 1, 0, 1, false, false },
    };
    const bool tuning_mode = argc == 2 &&
        (strcmp(argv[1], "--tuning-mode") == 0 ||
         strcmp(argv[1], "--tuning-nodev") == 0);
    const bool nodev = tuning_mode && strcmp(argv[1], "--tuning-nodev") == 0;
    if (tuning_mode) {
        const struct rlimit core_limit = { 0, 0 };
        if (setrlimit(RLIMIT_CORE, &core_limit) != 0) {
            return 1;
        }
    }
    unsigned int failures = 0;
    for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
        if (tuning_mode) {
            int error = cases[i].rffe;
            if (error == 0) {
                error = cases[i].write;
            }
            if (cases[i].reset_failure || error == 0 ||
                (error == BLADERF_ERR_NODEV) != nodev) {
                continue;
            }
            fflush(NULL);
            const pid_t child = fork();
            if (child < 0) {
                return 1;
            }
            if (child != 0) {
                int result = 0;
                const bool passed = waitpid(child, &result, 0) == child &&
                    WIFEXITED(result) && WEXITSTATUS(result) == 0;
                failures += !passed;
                printf("tuning transition case %zu: wait_status=%d %s\n",
                       i, result, passed ? "PASS" : "FAIL");
                continue;
            }
            alarm(5);
        }
        struct bladerf2_board_data *data = calloc(1, sizeof(*data));
        struct bladerf dev               = { .board      = &board,
                                             .board_data = data,
                                             .backend    = &backend };
        data->state                      = STATE_INITIALIZED;
        data->capabilities               = BLADERF_CAP_SCHEDULED_RETUNE;
        data->rfic                       = &rfic;
        data->phy                        = calloc(1, sizeof(*data->phy));
        data->phy->pdata                 = calloc(1, sizeof(*data->phy->pdata));
        data->phy->pdata->gpio_resetb    = RFFE_CONTROL_RESET_N;
        data->phy->spi                   = calloc(1, sizeof(*data->phy->spi));
        data->phy->gpio                  = calloc(1, sizeof(*data->phy->gpio));
        data->phy->gpio->userdata        = &dev;
#ifndef AXI_ADC_NOT_PRESENT
        data->phy->adc_conv  = calloc(1, sizeof(*data->phy->adc_conv));
        data->phy->adc_state = calloc(1, sizeof(*data->phy->adc_state));
#endif
        data->phy->clk_refin     = calloc(1, sizeof(*data->phy->clk_refin));
        data->phy->clk_data.clks = calloc(1, sizeof(*data->phy->clk_data.clks));
        for (size_t clock = 0; clock < NUM_AD9361_CLKS; ++clock) {
            data->phy->clks[clock] = calloc(1, sizeof(*data->phy->clks[clock]));
            data->phy->ref_clk_scale[clock] =
                calloc(1, sizeof(*data->phy->ref_clk_scale[clock]));
        }
        for (int dir = 0; dir < 2; ++dir) {
            MUTEX_INIT(&data->sync_admission[dir]);
        }
        fpga_status       = cases[i].fpga;
        retune_status     = cases[i].retune;
        rffe_status       = cases[i].rffe;
        rffe_write_status = cases[i].write;
        reset_failure = cases[i].reset_failure;
        retunes = rffe_reads = rffe_writes = resets = errors = deinitialized = 0;
        bool transition_valid = true;
        if (tuning_mode) {
            MUTEX_INIT(&dev.lock);
            data->capabilities |= BLADERF_CAP_FPGA_TUNING;
            data->rfic = &rfic_host_control;
            data->tuning_mode = BLADERF_TUNING_MODE_HOST;
            data->module_format[BLADERF_RX] = BLADERF_FORMAT_SC16_Q11;
            data->module_format[BLADERF_TX] = (bladerf_format)-1;
            data->phy->agc_mode[0] = RF_GAIN_MGC;
            struct ad9361_rf_phy *original_phy = data->phy;
            transition_valid = bladerf_set_tuning_mode(
                &dev, BLADERF_TUNING_MODE_FPGA) == BLADERF_ERR_INVAL &&
                data->phy == original_phy && rffe_reads == 0;
            data->module_format[BLADERF_RX] = (bladerf_format)-1;
            int expected_status = rffe_status;
            if (expected_status == 0) {
                expected_status = rffe_write_status;
            }
            const int status = bladerf_set_tuning_mode(
                &dev, BLADERF_TUNING_MODE_FPGA);
            bladerf_gain_mode mode = BLADERF_GAIN_DEFAULT;
            const int gain_status = bladerf_get_gain_mode(
                &dev, BLADERF_CHANNEL_RX(0), &mode);
            transition_valid &= status == expected_status &&
                gain_status == 0 && mode == BLADERF_GAIN_MGC &&
                data->phy == original_phy &&
                data->rfic == &rfic_host_control &&
                data->tuning_mode == BLADERF_TUNING_MODE_HOST &&
                data->state == STATE_INITIALIZED && dev.invalidated == nodev;
            if (!nodev) {
                rffe_status = rffe_write_status = 0;
                transition_valid &= bladerf_set_tuning_mode(
                    &dev, BLADERF_TUNING_MODE_HOST) == 0 &&
                    data->phy == original_phy;
                transition_valid &= bladerf_set_tuning_mode(
                    &dev, BLADERF_TUNING_MODE_FPGA) == 0 &&
                    data->phy == NULL && fpga_initialized &&
                    data->rfic == &rfic_fpga_control &&
                    data->tuning_mode == BLADERF_TUNING_MODE_FPGA &&
                    !dev.invalidated;
            }
            rffe_reads = rffe_writes = 0;
        }
        bladerf2_close(&dev);
        struct bladerf_usb *usb = calloc(1, sizeof(*usb));
        usb->fn                 = &usb_fns;
        usb->driver             = calloc(1, sizeof(struct bladerf_lusb));
        dev.backend_data        = usb;
        setting_status = release_status = 0;
        settings = released = closed = exited = 0;
        usb_close(&dev);
        bool valid = retunes == cases[i].expected_retunes &&
                           rffe_reads == cases[i].expected_reads &&
                           resets == cases[i].expected_resets &&
                           errors == cases[i].expected_errors &&
                           dev.invalidated == cases[i].invalidated &&
                           deinitialized == 2 &&
                           settings == !cases[i].invalidated &&
                           released == 1 && closed == 1 && exited == 1 &&
                           dev.backend_data == NULL;
        if (tuning_mode) {
            valid = transition_valid && rffe_reads == 0 && rffe_writes == 0 &&
                deinitialized == 2 && settings == !nodev &&
                released == 1 && closed == 1 && exited == 1 &&
                dev.backend_data == NULL;
            MUTEX_DESTROY(&dev.lock);
            printf("public tuning transition case %zu: %s\n", i,
                   valid ? "PASS" : "FAIL");
            return !valid;
        }
        if (!valid) {
            ++failures;
        }
        printf("board close case %zu: retunes=%u reads=%u resets=%u "
               "invalidated=%d settings=%u %s\n",
               i, retunes, rffe_reads, resets, dev.invalidated, settings,
               valid ? "PASS" : "FAIL");
    }
    if (tuning_mode) {
        return failures != 0;
    }
    const struct {
        int setting, release;
        bool invalidated;
        unsigned int expected_settings, expected_errors;
    } usb_cases[] = {
        { 0, 0, false, 1, 0 },
        { BLADERF_ERR_NODEV, LIBUSB_ERROR_NO_DEVICE, false, 1, 0 },
        { 0, LIBUSB_ERROR_NO_DEVICE, true, 0, 0 },
        { BLADERF_ERR_IO, LIBUSB_ERROR_BUSY, false, 1, 2 },
    };
    for (size_t i = 0; i < ARRAY_SIZE(usb_cases); ++i) {
        struct bladerf_usb *usb = calloc(1, sizeof(*usb));
        struct bladerf dev      = { .backend_data = usb,
                                    .invalidated  = usb_cases[i].invalidated };
        usb->fn                 = &usb_fns;
        usb->driver             = calloc(1, sizeof(struct bladerf_lusb));
        setting_status          = usb_cases[i].setting;
        release_status          = usb_cases[i].release;
        settings = released = closed = exited = errors = 0;
        usb_close(&dev);
        usb_close(&dev);
        const bool valid = settings == usb_cases[i].expected_settings &&
                           released == 1 && closed == 1 && exited == 1 &&
                           errors == usb_cases[i].expected_errors &&
                           dev.backend_data == NULL;
        failures += !valid;
        printf("USB close case %zu: errors=%u %s\n", i, errors,
               valid ? "PASS" : "FAIL");
    }
    return failures != 0;
}
