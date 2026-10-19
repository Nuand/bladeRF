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

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#include "libbladeRF.h"
#include "bladeRF2.h"
#include "backend/backend.h"
#include "board/board.h"
#include "board/bladerf2/common.h"
#include "board/bladerf1/flash.h"


static int load_error, read_error;
static int reset_error;
static bool departed;
static unsigned int departed_io, close_io;
static uint8_t *image_buffer;
static unsigned int image_releases;

static int configured = 1, fpga_minor = 16, calls, closed;
static int fail_init;
static unsigned int load_calls;
static int fail_allocation, fail_version, fail_config;
static bool autoload;
static uint32_t gpio, rffe;
static uint16_t trim;
static char image_path[] = "/tmp/bladerf-cleanup-XXXXXX";
static bladerf_rfic_init_state rfic_state;

static int ready(struct bladerf *dev) { return 1; }
static int configured_fpga(struct bladerf *dev)
{
    ++close_io;
    if (departed) {
        ++departed_io;
        return BLADERF_ERR_NODEV;
    }
    return configured;
}
static int reset(struct bladerf *dev)
{
    departed = reset_error == 0 || reset_error == BLADERF_ERR_NODEV ||
               reset_error == BLADERF_ERR_IO || reset_error == BLADERF_ERR_TIMEOUT ||
               reset_error == BLADERF_ERR_UNEXPECTED;
    return reset_error;
}
static int vid_pid(struct bladerf *dev, uint16_t *vid, uint16_t *pid)
{ *vid = 0x2cf0; *pid = 0x5250; return 0; }
static int speed(struct bladerf *dev, bladerf_dev_speed *value)
{ *value = BLADERF_DEVICE_SPEED_SUPER; return 0; }
static int firmware(struct bladerf *dev, struct bladerf_version *v)
{ v->major = 2; v->minor = 6; v->patch = 0; return 0; }
static int fpga(struct bladerf *dev, struct bladerf_version *v)
{ v->major = 0; v->minor = fpga_minor; v->patch = 0; return fail_version; }
static int protocol(struct bladerf *dev, backend_fpga_protocol value)
{ return 0; }
static void close_backend(struct bladerf *dev) { ++closed; }
static int read_gpio(struct bladerf *dev, uint32_t *value)
{ *value = gpio; return 0; }
static int write_gpio(struct bladerf *dev, uint32_t value)
{ gpio = value; return 0; }
static int read_rffe(struct bladerf *dev, uint32_t *value)
{ *value = rffe; return 0; }
static int write_rffe(struct bladerf *dev, uint32_t value)
{ rffe = value; return 0; }
static int read_trim(struct bladerf *dev, uint16_t *value)
{ *value = trim; return 0; }
static int write_trim(struct bladerf *dev, uint16_t value)
{ trim = value; return 0; }
static int write_pll(struct bladerf *dev, uint8_t address, uint32_t value)
{ return 0; }
static int retune(struct bladerf *dev, bladerf_channel ch, uint64_t ts,
                  uint16_t nios, uint8_t profile, uint8_t port, uint8_t spdt)
{ ++close_io; if (departed) ++departed_io; return 0; }
static int load(struct bladerf *dev, const uint8_t *image, size_t size)
{ ++load_calls; if (load_error) return load_error; configured = 1; fpga_minor = 16; return 0; }

static const struct backend_fns backend = {
    .get_vid_pid = vid_pid, .close = close_backend, .is_fw_ready = ready,
    .is_fpga_configured = configured_fpga, .get_fw_version = firmware,
    .get_fpga_version = fpga, .get_device_speed = speed,
    .set_fpga_protocol = protocol, .config_gpio_read = read_gpio,
    .config_gpio_write = write_gpio, .rffe_control_read = read_rffe,
    .rffe_control_write = write_rffe, .ad56x1_vctcxo_trim_dac_read = read_trim,
    .ad56x1_vctcxo_trim_dac_write = write_trim, .retune2 = retune,
    .load_fpga = load, .adf400x_write = write_pll, .device_reset = reset,
};

void *__real_calloc(size_t count, size_t size);
void *__wrap_calloc(size_t count, size_t size)
{
    if (fail_allocation && --fail_allocation == 0) return NULL;
    return __real_calloc(count, size);
}
int __wrap_backend_open(struct bladerf *dev, struct bladerf_devinfo *info)
{ ++calls; dev->backend = &backend; return 0; }
int __wrap_config_load_options_file(struct bladerf *dev)
{ return fail_config; }
char *__wrap_file_find(const char *name)
{ if (autoload) return strdup(image_path); return NULL; }
int __wrap_spi_flash_read_flash_id(struct bladerf *dev, uint8_t *mid, uint8_t *did)
{ *mid = 0; *did = 0; return 0; }
int __wrap_spi_flash_decode_flash_architecture(struct bladerf *dev,
                                              bladerf_fpga_size *size)
{ dev->flash_arch->status = STATUS_SUCCESS; return 0; }
int __wrap_spi_flash_read_fpga_size(struct bladerf *dev, bladerf_fpga_size *size)
{ *size = BLADERF_FPGA_A4; return 0; }
int __wrap_spi_flash_read_vctcxo_trim(struct bladerf *dev, uint16_t *value)
{ *value = 0x1ffc; return 0; }
int __wrap_ina219_init(struct bladerf *dev, float resistance)
{ return 0; }
bladerf_tuning_mode __wrap_default_tuning_mode(struct bladerf *dev)
{ return BLADERF_TUNING_MODE_FPGA; }
static bool present(struct bladerf *dev) { return true; }
static int host_state(struct bladerf *dev, bladerf_rfic_init_state *state)
{ *state = BLADERF_RFIC_INIT_STATE_OFF; return 0; }
static int fpga_state(struct bladerf *dev, bladerf_rfic_init_state *state)
{ *state = rfic_state; return 0; }
static int initialize(struct bladerf *dev)
{
    if (fail_init || gpio & (1u << CFG_GPIO_CLOCK_SELECT)) return BLADERF_ERR_TIMEOUT;
    rfic_state = BLADERF_RFIC_INIT_STATE_ON;
    return 0;
}
static int standby(struct bladerf *dev)
{
    ++close_io;
    if (departed) ++departed_io;
    rfic_state = BLADERF_RFIC_INIT_STATE_STANDBY;
    return 0;
}
const struct controller_fns rfic_fpga_control = {
    .is_present = present, .get_init_state = fpga_state,
    .initialize = initialize, .standby = standby,
};
const struct controller_fns rfic_host_control = {
    .get_init_state = host_state,
};

void __real_free(void *ptr);
void __wrap_free(void *ptr)
{
    if (ptr != NULL && ptr == image_buffer) {
        ++image_releases;
        image_buffer = NULL;
    }
    __real_free(ptr);
}

int __real_file_read_buffer(const char *name, uint8_t **buffer, size_t *size);
int __wrap_file_read_buffer(const char *name, uint8_t **buffer, size_t *size)
{
    if (read_error != 0) {
        return read_error;
    }
    int status = __real_file_read_buffer(name, buffer, size);
    if (status == 0) {
        image_buffer = *buffer;
    }
    return status;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--allocation") == 0) {
        unsigned int failures = 0;
        for (int allocation = 1; allocation <= 3; ++allocation) {
            const pid_t child = fork();
            assert(child >= 0);
            if (child == 0) {
                struct bladerf *dev = NULL;
                fail_allocation = allocation;
                int status = bladerf_open_with_devinfo(&dev, NULL);
                if (status != BLADERF_ERR_MEM || dev != NULL || calls != closed) {
                    return 1;
                }
                fail_allocation = 0;
                assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
                bladerf_close(dev);
                return calls != closed;
            }
            int status;
            assert(waitpid(child, &status, 0) == child);
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                fprintf(stderr, "open allocation=%d child_status=%d\n",
                        allocation, status);
                ++failures;
            }
        }
        printf("open allocation cleanup: %u/3 cases passed\n", 3 - failures);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--reset") == 0) {
        const int results[] = {0, BLADERF_ERR_NODEV, BLADERF_ERR_IO,
            BLADERF_ERR_TIMEOUT, BLADERF_ERR_UNEXPECTED,
            BLADERF_ERR_UNSUPPORTED, BLADERF_ERR_INVAL};
        unsigned int failures = 0;
        bladerf_log_set_verbosity(BLADERF_LOG_LEVEL_ERROR);
        for (unsigned int i = 0; i < sizeof(results) / sizeof(results[0]); ++i) {
            struct bladerf *dev = NULL;
            departed = false;
            configured = 1;
            assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
            reset_error = results[i];
            assert(bladerf_device_reset(dev) == reset_error);
            const bool reset_accepted = departed;
            departed_io = close_io = 0;
            bladerf_close(dev);
            if (departed_io != 0 || (!reset_accepted && close_io == 0)) {
                fprintf(stderr, "reset status=%d departed_io=%u close_io=%u\n",
                        reset_error, departed_io, close_io);
                ++failures;
            }
            departed = false;
            assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
            close_io = 0;
            bladerf_close(dev);
            assert(close_io != 0);
        }
        assert(calls == closed);
        printf("reset close: %u/7 cases passed\n", 7 - failures);
        return failures != 0;
    }
    if (argc != 1) {
        return 1;
    }
    int fd = mkstemp(image_path);
    if (fd < 0 || ftruncate(fd, 2632660) != 0 || close(fd) != 0) {
        return 1;
    }
    autoload = true;
    bladerf_log_set_verbosity(BLADERF_LOG_LEVEL_ERROR);
    unsigned int failures = 0;
    for (unsigned int failure = 0; failure < 3; ++failure) {
        struct bladerf *dev = NULL;
        configured = 0;
        image_buffer = NULL;
        image_releases = load_calls = 0;
        load_error = read_error = 0;
        int expected = 0;
        unsigned int expected_images = 1;
        if (failure == 1) {
            load_error = BLADERF_ERR_IO;
            expected = load_error;
        } else if (failure == 2) {
            read_error = BLADERF_ERR_MEM;
            expected = read_error;
            expected_images = 0;
        }
        const int status = bladerf_open_with_devinfo(&dev, NULL);
        if (dev != NULL) {
            bladerf_close(dev);
        }
        if (status != expected || image_releases != expected_images ||
            load_calls != expected_images) {
            fprintf(stderr, "autoload case=%u status=%d expected=%d "
                    "loads=%u frees=%u\n", failure, status, expected,
                    load_calls, image_releases);
            ++failures;
        }
        image_buffer = NULL;
    }
    if (unlink(image_path) != 0 || calls != closed) {
        ++failures;
    }
    printf("autoload ownership: %u/3 cases passed\n", 3 - failures);
    return failures != 0;
}
