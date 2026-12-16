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
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ad936x.h"
#include "backend/backend.h"
#include "backend/backend_config.h"
#include "backend/usb/usb.h"
#include "bladeRF.h"
#include "bladeRF1.h"
#include "bladeRF2.h"
#include "board/bladerf1/calibration.h"
#include "board/bladerf1/flash.h"
#include "board/bladerf2/common.h"
#include "board/board.h"
#include "device_calibration.h"
#include "libbladeRF.h"
#include "streaming/async.h"


static char gain_path[] = "/tmp/bladerf-gain-XXXXXX.csv";
static bool fail_gain_path_copy, fail_next_malloc, fail_gain_image_pack;

static int load_error, read_error, cleanup_error;
static unsigned int cleanup_calls;
static int reset_error;
static bool departed;
static unsigned int departed_io, close_io;
static unsigned int retunes_before_departure, closed_invalidated;
static uint8_t *image_buffer;
static unsigned int image_releases;

static int configured = 1, fpga_minor = 16, calls, closed;
static int fail_init;
static unsigned int load_calls;
static int fail_allocation, fail_version, fail_config;
static bool autoload;
static bool classic, calibration;
static unsigned int images_allocated, images_freed, tables_loaded;
static uint32_t gpio, rffe;
static const uint32_t tx_switches =
    (RFFE_CONTROL_SPDT_MASK << RFFE_CONTROL_TX_SPDT_1) |
    (RFFE_CONTROL_SPDT_MASK << RFFE_CONTROL_TX_SPDT_2);
static unsigned int restore_fault, route_reads, route_writes, bandwidth_updates;
static int route_error, bandwidth_error;

static int bandwidth_route_read(struct bladerf *dev, uint32_t *value)
{
    ++route_reads;
    *value = rffe;
    return route_error;
}

static bladerf_sample_rate calibration_rate;

static int calibration_write(struct bladerf *dev, uint32_t value)
{
    ++route_writes;
    if (restore_fault && (value & tx_switches) != 0) {
        if (restore_fault == 2) {
            rffe = value;
        }
        return BLADERF_ERR_TIMEOUT;
    }
    rffe = value;
    return 0;
}

int32_t __wrap_ad9361_set_rx_fir_config(struct ad9361_rf_phy *phy,
                                         AD9361_RXFIRConfig config)
{ return 0; }
int32_t __wrap_ad9361_set_rx_fir_en_dis(struct ad9361_rf_phy *phy, uint8_t enable)
{ assert((rffe & tx_switches) == 0); return 0; }
int32_t __wrap_ad9361_update_rf_bandwidth(struct ad9361_rf_phy *phy,
                                          uint32_t rx,
                                          uint32_t tx)
{
    assert((rffe & tx_switches) == 0);
    ++bandwidth_updates;
    if (bandwidth_error == 0) {
        phy->current_rx_bw_Hz = rx;
        phy->current_tx_bw_Hz = tx;
    }
    return bandwidth_error;
}
int32_t __wrap_ad9361_set_rx_sampling_freq(struct ad9361_rf_phy *phy, uint32_t rate)
{
    assert((rffe & tx_switches) == 0);
    calibration_rate = rate;
    return 0;
}
static int get_calibration_rate(struct bladerf *dev, bladerf_channel ch,
                                bladerf_sample_rate *rate)
{ *rate = calibration_rate; return 0; }
static int filter_register(struct bladerf *dev, uint16_t command, uint64_t *value)
{ *value = UINT64_MAX; return 0; }

static int quick_tx(struct bladerf *dev, bladerf_channel ch, uint64_t ts,
                    uint16_t nios, uint8_t profile, uint8_t port, uint8_t spdt)
{
    if (ch == BLADERF_CHANNEL_TX(0) && ts == BLADERF_RETUNE_NOW) {
        rffe &= ~tx_switches;
        rffe |= (spdt >> 4) << RFFE_CONTROL_TX_SPDT_1;
    }
    return 0;
}

static int assign_rx(struct bladerf *dev, unsigned int setting)
{
    switch (setting) {
        case 0: return bladerf_set_rfic_rx_fir(dev, BLADERF_RFIC_RXFIR_DEC2);
        case 1: return bladerf_set_bandwidth(dev, BLADERF_CHANNEL_RX(0), 3000000, NULL);
        default: return bladerf_set_sample_rate(dev, BLADERF_CHANNEL_RX(0), 8000000, NULL);
    }
}

static uint16_t trim;
static char image_path[] = "/tmp/bladerf-cleanup-XXXXXX";
static char calibration_path[] = "/tmp/bladerf-calibration-XXXXXX";
static bladerf_rfic_init_state rfic_state;
static int stream_init_error, stream_rate_error;
static unsigned int stream_rate_reads, counter_reads;
static int fpga_patch;
static struct bladerf_stream initialized_stream;

static void *stream_callback(struct bladerf *dev, struct bladerf_stream *stream,
                             struct bladerf_metadata *meta, void *samples,
                             size_t count, void *data)
{
    return BLADERF_STREAM_SHUTDOWN;
}

static int initialize_stream(struct bladerf_stream **stream, struct bladerf *dev,
                             bladerf_stream_cb callback, void ***buffers,
                             size_t count, bladerf_format format, size_t size,
                             size_t transfers, void *data)
{
    *stream = NULL;
    if (stream_init_error != 0) {
        return stream_init_error;
    }
    *stream = &initialized_stream;
    return 0;
}

static int stream_rate(struct bladerf *dev, bladerf_channel channel,
                       bladerf_sample_rate *rate)
{
    ++stream_rate_reads;
    if (stream_rate_error != 0) {
        return stream_rate_error;
    }
    *rate = 1000000;
    return 0;
}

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
static int jump_to_bootloader(struct bladerf *dev, bool *command_attempted)
{
    *command_attempted = true;
    return reset(dev);
}
static int vid_pid(struct bladerf *dev, uint16_t *vid, uint16_t *pid)
{ *vid = 0x2cf0; *pid = classic ? 0x5246 : 0x5250; return 0; }
static int speed(struct bladerf *dev, bladerf_dev_speed *value)
{ *value = BLADERF_DEVICE_SPEED_SUPER; return 0; }
static int firmware(struct bladerf *dev, struct bladerf_version *v)
{ v->major = 2; v->minor = 6; v->patch = 0; return 0; }
static int fpga(struct bladerf *dev, struct bladerf_version *v)
{ v->major = 0; v->minor = fpga_minor; v->patch = fpga_patch; return fail_version; }
static int protocol(struct bladerf *dev, backend_fpga_protocol value)
{ return 0; }
static int legacy_tuning_modes(struct bladerf *dev, uint32_t *modes)
{ return BLADERF_ERR_UNSUPPORTED; }
static void close_backend(struct bladerf *dev)
{
    ++closed;
    closed_invalidated += dev->invalidated;
}
static int read_gpio(struct bladerf *dev, uint32_t *value)
{ *value = gpio; return 0; }
static int write_gpio(struct bladerf *dev, uint32_t value)
{ gpio = value; return 0; }
static int read_rffe(struct bladerf *dev, uint32_t *value)
{
    if (cleanup_error != 0) {
        ++cleanup_calls;
        return cleanup_error;
    }
    *value = rffe;
    return 0;
}

static int cleanup_rfic_write(struct bladerf *dev, uint16_t address, uint64_t data)
{
    assert((address & 0xff) == BLADERF_RFIC_COMMAND_INIT);
    assert(data == BLADERF_RFIC_INIT_STATE_OFF && cleanup_error != 0);
    ++cleanup_calls;
    return cleanup_error;
}
static int write_rffe(struct bladerf *dev, uint32_t value)
{ rffe = value; return 0; }
static int read_trim(struct bladerf *dev, uint16_t *value)
{ *value = trim; return 0; }
static int write_trim(struct bladerf *dev, uint16_t value)
{ trim = value; return 0; }
static int write_pll(struct bladerf *dev, uint8_t address, uint32_t value)
{ return 0; }
static int read_counter(struct bladerf *dev, uint32_t addr, uint32_t *value)
{
    ++counter_reads;
    *value = addr + 1;
    return 0;
}

static int retune(struct bladerf *dev, bladerf_channel ch, uint64_t ts,
                  uint16_t nios, uint8_t profile, uint8_t port, uint8_t spdt)
{
    ++close_io;
    if (retunes_before_departure != 0 && --retunes_before_departure == 0) {
        departed = true;
    }
    if (departed) {
        ++departed_io;
        return BLADERF_ERR_NODEV;
    }
    return 0;
}
static int load(struct bladerf *dev, const uint8_t *image, size_t size)
{
    if (cleanup_error != 0) {
        struct bladerf2_board_data *bd = dev->board_data;
        assert(cleanup_calls == 1 && bd->phy == NULL && bd->rfic == NULL);
        assert(bd->tuning_mode == BLADERF_TUNING_MODE_INVALID);
        assert(bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
        assert(bd->state == STATE_FIRMWARE_LOADED);
        cleanup_error = 0;
        rfic_state = BLADERF_RFIC_INIT_STATE_OFF;
    }
    ++load_calls;
    if (load_error) return load_error;
    configured = 1;
    fpga_minor = 16;
    return 0;
}
static int read_lms(struct bladerf *dev, uint8_t address, uint8_t *value)
{
    *value = 0;
    if (address == 0x20) *value = 32;
    if (address == 0x25) *value = 12;
    return 0;
}
static int write_lms(struct bladerf *dev, uint8_t address, uint8_t value)
{ return 0; }
static int retune_classic(struct bladerf *dev, bladerf_channel ch, uint64_t ts,
    uint16_t nint, uint32_t nfrac, uint8_t freqsel, uint8_t vcocap,
    bool low_band, uint8_t xb_gpio, bool quick_tune)
{
    return retune(dev, ch, ts, 0, 0, 0, 0);
}
static int agc_correction(struct bladerf *dev, int16_t q_max, int16_t i_max,
    int16_t q_mid, int16_t i_mid, int16_t q_low, int16_t i_low)
{ return 0; }

static const struct backend_fns backend = {
    .get_vid_pid = vid_pid, .close = close_backend, .is_fw_ready = ready,
    .is_fpga_configured = configured_fpga, .get_fw_version = firmware,
    .get_fpga_version = fpga, .get_device_speed = speed,
    .get_tuning_modes = legacy_tuning_modes,
    .set_fpga_protocol = protocol, .config_gpio_read = read_gpio,
    .config_gpio_write = write_gpio, .rffe_control_read = read_rffe,
    .rffe_control_write = write_rffe, .rfic_command_write = cleanup_rfic_write,
    .ad56x1_vctcxo_trim_dac_read = read_trim,
    .ad56x1_vctcxo_trim_dac_write = write_trim, .retune2 = retune,
    .load_fpga = load, .adf400x_write = write_pll, .device_reset = reset,
    .jump_to_bootloader = jump_to_bootloader, .wishbone_master_read = read_counter,
    .lms_read = read_lms, .lms_write = write_lms, .retune = retune_classic,
    .set_agc_dc_correction = agc_correction,
};

void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    if (fail_next_malloc) {
        fail_next_malloc = false;
        return NULL;
    }
    return __real_malloc(size);
}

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
{
    if (strcmp(name, gain_path) == 0) {
        char *path       = strdup(name);
        fail_next_malloc = fail_gain_path_copy;
        return path;
    }
    if (calibration && (strstr(name, "_dc_rx.tbl") ||
                        strstr(name, "_dc_tx.tbl"))) {
        return strdup(calibration_path);
    }
    if (autoload) return strdup(image_path);
    return NULL;
}
int __wrap_spi_flash_read_flash_id(struct bladerf *dev, uint8_t *mid, uint8_t *did)
{ *mid = 0; *did = 0; return 0; }
int __wrap_spi_flash_decode_flash_architecture(struct bladerf *dev,
                                              bladerf_fpga_size *size)
{
    dev->flash_arch->status = STATUS_SUCCESS;
    dev->flash_arch->psize_bytes = 256;
    dev->flash_arch->tsize_bytes = 4 * 1024 * 1024;
    return 0;
}
int __wrap_spi_flash_read_fpga_size(struct bladerf *dev, bladerf_fpga_size *size)
{ *size = classic ? BLADERF_FPGA_40KLE : BLADERF_FPGA_A4; return 0; }
int __wrap_spi_flash_read_vctcxo_trim(struct bladerf *dev, uint16_t *value)
{ *value = 0x1ffc; return 0; }
int __wrap_ina219_init(struct bladerf *dev, float resistance)
{ return 0; }
int __wrap_default_tuning_mode(struct bladerf *dev, bladerf_tuning_mode *mode)
{ *mode = BLADERF_TUNING_MODE_FPGA; return 0; }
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
static int deinitialize(struct bladerf *dev)
{
    rfic_state = BLADERF_RFIC_INIT_STATE_OFF;
    return 0;
}
static int standby(struct bladerf *dev)
{
    ++close_io;
    if (departed) ++departed_io;
    rfic_state = BLADERF_RFIC_INIT_STATE_STANDBY;
    return 0;
}
extern const struct controller_fns __real_rfic_fpga_control;
extern const struct controller_fns __real_rfic_host_control;
const struct controller_fns __wrap_rfic_fpga_control = {
    .is_present = present, .get_init_state = fpga_state,
    .initialize = initialize, .standby = standby, .deinitialize = deinitialize,
};
const struct controller_fns __wrap_rfic_host_control = {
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

struct bladerf_image *__real_bladerf_alloc_image(struct bladerf *dev,
    bladerf_image_type type, uint32_t address, uint32_t length);
struct bladerf_image *__wrap_bladerf_alloc_image(struct bladerf *dev,
    bladerf_image_type type, uint32_t address, uint32_t length)
{
    struct bladerf_image *image =
        __real_bladerf_alloc_image(dev, type, address, length);
    if (image != NULL) ++images_allocated;
    if (fail_gain_image_pack && type == BLADERF_IMAGE_TYPE_GAIN_CAL) {
        fail_gain_image_pack = false;
        fail_allocation = 1;
    }
    return image;
}
void __real_bladerf_free_image(struct bladerf_image *image);
void __wrap_bladerf_free_image(struct bladerf_image *image)
{
    if (image != NULL) ++images_freed;
    __real_bladerf_free_image(image);
}
int __real_dc_cal_tbl_image_load(struct bladerf *dev, struct dc_cal_tbl **table,
                                const char *path);
int __wrap_dc_cal_tbl_image_load(struct bladerf *dev, struct dc_cal_tbl **table,
                                const char *path)
{
    int status = __real_dc_cal_tbl_image_load(dev, table, path);
    if (status == 0 && *table != NULL) {
        assert((*table)->n_entries == 1);
        assert((*table)->entries[0].dc_i == 7);
        ++tables_loaded;
    }
    return status;
}

#ifdef ENABLE_BACKEND_USB
struct stream_owner {
    bool attach;
    int status;
    unsigned int empty_calls, releases;
};

static int init_usb_owner(void *driver, struct bladerf_stream *stream, size_t n)
{
    struct stream_owner *owner = driver;
    if (owner->attach) {
        stream->backend_data = owner;
    }
    return owner->status;
}

static int release_usb_owner(void *driver, struct bladerf_stream *stream)
{
    struct stream_owner *owner = driver;
    if (stream->backend_data == NULL) {
        ++owner->empty_calls;
    } else {
        assert(stream->backend_data == owner);
        ++owner->releases;
        stream->backend_data = NULL;
    }
    return 0;
}

static int setting_error, jump_error, restore_error, fpga_reply;
static unsigned int settings, jumps, usb_closed, wrong_order;
static uint8_t selected_setting;
static int usb_setting(void *driver, uint8_t setting)
{
    ++settings;
    if (departed) ++departed_io;
    const int error =
        jumps && setting != USB_IF_NULL ? restore_error : setting_error;
    if (error != 0) {
        departed = error == BLADERF_ERR_NODEV;
        return error;
    }
    selected_setting = setting;
    return 0;
}
static int usb_control(void *driver, usb_target target, usb_request type,
    usb_direction direction, uint8_t request, uint16_t value, uint16_t index,
    void *buffer, uint32_t length, uint32_t timeout)
{
    assert(target == USB_TARGET_DEVICE && type == USB_REQUEST_VENDOR);
    if (request == BLADE_USB_CMD_QUERY_FPGA_STATUS) {
        assert(direction == USB_DIR_DEVICE_TO_HOST &&
               length == sizeof(int32_t));
        if (fpga_reply < 0) {
            return fpga_reply;
        }
        *(int32_t *)buffer = fpga_reply;
        return 0;
    }
    assert(direction == USB_DIR_HOST_TO_DEVICE);
    assert(request == BLADE_USB_CMD_JUMP_TO_BOOTLOADER);
    ++jumps;
    if (selected_setting != USB_IF_NULL)
        ++wrong_order;
    departed = jump_error == 0 || jump_error == BLADERF_ERR_NODEV;
    return jump_error;
}
static int usb_speed(void *driver, bladerf_dev_speed *value)
{
    if (departed) {
        ++departed_io;
        return BLADERF_ERR_NODEV;
    }
    *value = BLADERF_DEVICE_SPEED_SUPER;
    return 0;
}
static void usb_closed_driver(void *driver) { ++usb_closed; }
static const struct usb_fns usb_driver = {
    .change_setting = usb_setting, .control_transfer = usb_control,
    .close = usb_closed_driver, .get_speed = usb_speed,
};
extern const struct backend_fns backend_fns_usb, backend_fns_usb_legacy;
#endif

int __wrap_set_ad9361_port_by_freq(struct ad9361_rf_phy *phy, bladerf_channel ch,
                                   bool enabled, bladerf_frequency frequency,
                                   bladerf_frequency crossover)
{
    return 0;
}

static unsigned int frequency_reads;

static int gain_frequency(struct bladerf *dev,
                          bladerf_channel ch,
                          bladerf_frequency *frequency)
{
    ++frequency_reads;
    *frequency = 1000000000;
    return 0;
}

static int gain_write(struct bladerf *dev, bladerf_channel ch, int gain)
{
    return 0;
}

static int lane_txmute(struct bladerf *dev, bladerf_channel ch, bool mute)
{
    return 0;
}

#ifdef ENABLE_BACKEND_LIBUSB
static unsigned int frequency_writes;
static int frequency_error;
static bladerf_frequency requested_frequency;

static int lane_frequency(struct bladerf *dev, bladerf_channel ch,
                          bladerf_frequency frequency)
{
    ++frequency_writes;
    requested_frequency = frequency;
    if (frequency == 0) {
        return __real_rfic_host_control.set_frequency(dev, ch, frequency);
    }
    if (frequency_error != 0) {
        return frequency_error;
    }
    return __real_rfic_host_control.select_band(dev, ch, frequency);
}

static unsigned int lane_backend_calls;

static int lane_stream(struct bladerf_stream *stream, bladerf_channel_layout layout)
{
    MUTEX_LOCK(&stream->lock);
    while (stream->state == STREAM_RUNNING) {
        COND_WAIT(&stream->stream_started, &stream->lock);
    }
    MUTEX_UNLOCK(&stream->lock);
    return 0;
}

static int lane_backend_enable(struct bladerf *dev, bladerf_direction dir,
                               bool enabled)
{
    ++lane_backend_calls;
    return 0;
}
#endif

#ifdef ENABLE_BACKEND_LIBUSB
static struct bladerf_sync *timeout_sync;

static int capture_timeout_stream(struct bladerf_stream *stream, size_t n)
{
    timeout_sync = stream->user_data;
    return backend_fns_usb.init_stream(stream, n);
}

struct timeout_call {
    struct bladerf *dev;
    bladerf_direction dir;
    int notice;
};

static void *change_timeout(void *arg)
{
    struct timeout_call *call = arg;
    unsigned int value;
    assert(bladerf_get_stream_timeout(call->dev, call->dir, &value) == 0 &&
           value == 173);
    assert(bladerf_set_stream_timeout(call->dev, call->dir, 0) == 0);
    assert(bladerf_get_stream_timeout(call->dev, call->dir, &value) == 0 &&
           value == 0);
    assert(write(call->notice, "T", 1) == 1);
    return NULL;
}

static int rx_notice[2];
static int retired_status;

static int hold_rx(struct bladerf_stream *stream, bladerf_channel_layout layout)
{
    assert(write(rx_notice[1], "R", 1) == 1);
    int status = lane_stream(stream, layout);
    /* Keep the mock transport alive until its blocked caller has returned. */
    assert(read(rx_notice[0], &retired_status, sizeof(retired_status)) ==
           sizeof(retired_status));
    return status;
}

static void *receive_until_retired(void *arg)
{
    int16_t sample[2];
    int status = bladerf_sync_rx(arg, sample, 1, NULL, 500);
    assert(write(rx_notice[1], &status, sizeof(status)) == sizeof(status));
    return NULL;
}

static int test_timeout_lifetime(void)
{
    struct backend_fns be   = backend;
    struct bladerf_usb usb  = { .fn = usb_driver_libusb.fn };
    unsigned int failures   = 0;
    be.init_stream          = capture_timeout_stream;
    be.deinit_stream        = backend_fns_usb.deinit_stream;
    be.submit_stream_buffer = backend_fns_usb.submit_stream_buffer;
    be.enable_module        = lane_backend_enable;
    be.stream               = hold_rx;

    for (unsigned int model = 0; model < 3; ++model) {
        struct bladerf *dev = NULL;
        classic             = model == 2;
        gpio                = 1;
        rffe                = 0;
        assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
        const struct controller_fns *original = NULL;
        if (!classic) {
            struct bladerf2_board_data *bd = dev->board_data;
            original                       = bd->rfic;
            bd->rfic =
                model ? &__real_rfic_fpga_control : &__real_rfic_host_control;
        }
        dev->backend      = &be;
        dev->backend_data = &usb;
        for (bladerf_direction dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
            bladerf_channel_layout layout =
                dir == BLADERF_RX ? BLADERF_RX_X1 : BLADERF_TX_X1;
            unsigned int value;
            int16_t sample[2] = { 0 };
            assert(bladerf_sync_config(dev, layout, BLADERF_FORMAT_SC16_Q11, 4,
                                       2048, 2, 617) == 0);
            assert(bladerf_get_stream_timeout(dev, dir, &value) == 0 &&
                   value == 617);
            assert(bladerf_set_stream_timeout(dev, dir, 173) == 0);
            if (dir == BLADERF_RX) {
                for (unsigned int disable = 0; disable <= 1; ++disable) {
                    pthread_t reader;
                    char ready;
                    assert(pipe(rx_notice) == 0);
                    assert(pthread_create(&reader, NULL, receive_until_retired,
                                          dev) == 0);
                    assert(read(rx_notice[0], &ready, 1) == 1 && ready == 'R');
                    if (disable) {
                        assert(bladerf_enable_module(dev, dir, false) == 0);
                    } else {
                        assert(bladerf_sync_config(dev, layout,
                                                   BLADERF_FORMAT_SC16_Q11, 4,
                                                   2048, 2, 173) == 0);
                    }
                    assert(pthread_join(reader, NULL) == 0);
                    assert(close(rx_notice[0]) == 0 && close(rx_notice[1]) == 0);
                    printf("board %u RX disable=%u status=%d expected=%d\n",
                           model, disable, retired_status, BLADERF_ERR_INVAL);
                    failures += retired_status != BLADERF_ERR_INVAL;
                }
            } else {
                assert(bladerf_enable_module(dev, dir, false) == 0);
            }
            assert(!timeout_sync->initialized);
            int status = dir == BLADERF_RX
                             ? bladerf_sync_rx(dev, sample, 1, NULL, 10)
                             : bladerf_sync_tx(dev, sample, 1, NULL, 10);
            assert(status == BLADERF_ERR_INVAL);

            /* Both substitutes are live. Holding them exposes an accessor
             * that still depends on synchronization retired by disable. */
            MUTEX_INIT(&timeout_sync->lock);
            MUTEX_INIT(&timeout_sync->buf_mgmt.lock);
            MUTEX_LOCK(&timeout_sync->lock);
            MUTEX_LOCK(&timeout_sync->buf_mgmt.lock);
            int pipefd[2];
            assert(pipe(pipefd) == 0);
            pthread_t thread;
            struct timeout_call call = { dev, dir, pipefd[1] };
            assert(pthread_create(&thread, NULL, change_timeout, &call) == 0);
            struct pollfd notice = { pipefd[0], POLLIN, 0 };
            int done             = poll(&notice, 1, 1000);
            MUTEX_UNLOCK(&timeout_sync->buf_mgmt.lock);
            MUTEX_UNLOCK(&timeout_sync->lock);
            assert(pthread_join(thread, NULL) == 0);
            MUTEX_DESTROY(&timeout_sync->buf_mgmt.lock);
            MUTEX_DESTROY(&timeout_sync->lock);
            assert(close(pipefd[0]) == 0 && close(pipefd[1]) == 0);
            printf("board %u dir %d retired timeout access completed %d\n",
                   model, dir, done);
            failures += done != 1;
            assert(bladerf_sync_config(dev, layout, BLADERF_FORMAT_SC16_Q11, 4,
                                       2048, 2, 211) == 0);
            assert(bladerf_get_stream_timeout(dev, dir, &value) == 0 &&
                   value == 211);
            assert(bladerf_enable_module(dev, dir, false) == 0);
        }

        struct bladerf_sync *tx = timeout_sync;
        assert(!tx->initialized);
        assert(bladerf_sync_config(dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11_META,
                                   4, 2048, 2, 211) == 0);
        assert(gpio & BLADERF_GPIO_TIMESTAMP);
        tx->meta.last_burst_end = 1002044;
        assert(bladerf_sync_config(dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11,
                                   4, 2048, 2, 211) == 0);
        assert(!(gpio & BLADERF_GPIO_TIMESTAMP));
        printf("board %u TX bound after RX clock reset %" PRIu64 "\n",
               model, tx->meta.last_burst_end);
        failures += tx->meta.last_burst_end != 0;
        assert(bladerf_enable_module(dev, BLADERF_CHANNEL_RX(0), false) == 0);
        if (!classic) {
            ((struct bladerf2_board_data *)dev->board_data)->rfic = original;
        }
        dev->backend      = &backend;
        dev->backend_data = NULL;
        bladerf_close(dev);
    }
    return failures != 0;
}
#endif

int main(int argc, char **argv)
{
#ifdef ENABLE_BACKEND_LIBUSB
    if (argc == 2 && strcmp(argv[1], "--timeout-lifetime") == 0) {
        return test_timeout_lifetime();
    }
#endif
    if (argc == 2 && strcmp(argv[1], "--micro-counts") == 0) {
        struct bladerf *dev = NULL;
        assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
        struct bladerf2_board_data *bd = dev->board_data;
        const struct controller_fns *original = bd->rfic;
        const char sentinel[] = "untouched";
        unsigned int failures = 0, cases = 0;
        for (unsigned int fpga = 0; fpga < 2; ++fpga) {
            struct controller_fns rfic = fpga ? __real_rfic_fpga_control
                                              : __real_rfic_host_control;
            rfic.get_frequency = gain_frequency;
            bd->rfic = &rfic;
            for (bladerf_channel ch = 0; ch < 4; ++ch) {
                bool tx = BLADERF_CHANNEL_IS_TX(ch);
                const char *stage = tx ? "dsa" : "full";
                const char *other = tx ? "full" : "dsa";
                const struct bladerf_range *range = NULL;
                assert(bladerf_get_gain_stage_range(dev, ch, stage, &range) == 0);
                assert(range != NULL);
                assert(bladerf_get_gain_stage_range(dev, ch, other, &range) ==
                       BLADERF_ERR_INVAL);
                const struct bladerf_rfic_port_name_map *map =
                    tx ? bladerf2_tx_port_map : bladerf2_rx_port_map;
                for (unsigned int ports = 0; ports < 2; ++ports) {
                    int expected = 1;
                    if (ports) {
                        expected = tx ? 2 : 12;
                    }
                    if (fpga) {
                        expected = 0;
                    }
                    const unsigned int capacities[] = { 0, 1, 13 };
                    for (unsigned int n = 0; n < ARRAY_SIZE(capacities); ++n) {
                        const unsigned int capacity = capacities[n];
                        const char *names[14];
                        for (unsigned int i = 0; i < ARRAY_SIZE(names); ++i) {
                            names[i] = sentinel;
                        }
                        int count;
                        if (ports) {
                            count = bladerf_get_rf_ports(dev, ch, names, capacity);
                        } else {
                            count = bladerf_get_gain_stages(dev, ch, names, capacity);
                        }
                        bool passed = count == expected;
                        for (unsigned int i = 0; i < ARRAY_SIZE(names); ++i) {
                            if (i < capacity && i < (unsigned int)expected) {
                                const char *name = ports ? map[i].name : stage;
                                passed &= names[i] && strcmp(names[i], name) == 0;
                            } else if (fpga && capacity != 0 && i == 0) {
                                passed &= names[i] == NULL;
                            } else {
                                passed &= names[i] == sentinel;
                            }
                        }
                        if (capacity == 0 && passed) {
                            for (unsigned int size = 0; size < 2; ++size) {
                                int queried;
                                if (ports) {
                                    queried = bladerf_get_rf_ports(dev, ch, NULL, size);
                                } else {
                                    queried = bladerf_get_gain_stages(dev, ch, NULL, size);
                                }
                                if (queried != expected) {
                                    fprintf(stderr, "NULL query mode=%u ch=%d ports=%u "
                                            "capacity=%u count=%d\n",
                                            fpga, ch, ports, size, queried);
                                    ++failures;
                                }
                                ++cases;
                            }
                        }
                        if (!passed) {
                            fprintf(stderr, "mode=%u ch=%d ports=%u capacity=%u count=%d\n",
                                    fpga, ch, ports, capacity, count);
                            ++failures;
                        }
                        ++cases;
                    }
                }
            }
            bd->rfic = original;
        }
        bladerf_close(dev);
        printf("micro lists: %u/%u passed\n", cases - failures, cases);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--bandwidth-idempotence") == 0) {
        struct bladerf *dev = NULL;
        assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
        struct bladerf2_board_data *bd = dev->board_data;
        struct backend_fns be          = backend;
        struct controller_fns host     = __real_rfic_host_control;
        host.standby                   = standby;
        be.rffe_control_read           = bandwidth_route_read;
        be.rffe_control_write          = calibration_write;
        dev->backend                   = &be;
        bd->rfic                       = &host;
        bd->tuning_mode                = BLADERF_TUNING_MODE_HOST;
        bd->phy                        = calloc(1, sizeof(*bd->phy));
        assert(bd->phy != NULL);

        const uint32_t tx0      = RFFE_CONTROL_SPDT_LOWBAND
                                  << RFFE_CONTROL_TX_SPDT_1;
        const uint32_t tx1      = RFFE_CONTROL_SPDT_HIGHBAND
                                  << RFFE_CONTROL_TX_SPDT_2;
        const uint32_t routes[] = { tx0, tx1, tx0 | tx1, 0, 0 };
        const uint32_t enabled  = (1u << RFFE_CONTROL_ENABLE) |
                                  (1u << RFFE_CONTROL_TXNRX) |
                                  (1u << RFFE_CONTROL_MIMO_TX_EN_0) |
                                  (1u << RFFE_CONTROL_MIMO_TX_EN_1);
        const struct {
            uint32_t request, normalized;
            bool ad9363;
        } values[]         = { { 9000000, 9000000, false },
                               { 0, 200000, false },
                               { UINT32_MAX, 56000000, false },
                               { 38000000, 20000000, true } };
        unsigned int cases = 0, failures = 0;
        for (bladerf_channel ch = 0; ch < 4; ++ch) {
            for (size_t r = 0; r < ARRAY_SIZE(routes); ++r) {
                route_error = r == 4 ? BLADERF_ERR_UNSUPPORTED : 0;
                for (size_t i = 0; i < ARRAY_SIZE(values); ++i) {
                    bd->phy->dev_sel =
                        values[i].ad9363 ? ID_AD9363A : ID_AD9361;
                    bd->phy->current_rx_bw_Hz = 2000000;
                    bd->phy->current_tx_bw_Hz = 2000000;
                    uint32_t *current = BLADERF_CHANNEL_IS_TX(ch)
                                            ? &bd->phy->current_tx_bw_Hz
                                            : &bd->phy->current_rx_bw_Hz;
                    *current          = values[i].normalized;
                    uint32_t actual = 0, readback = 0;
                    rffe        = routes[r] | enabled;
                    route_reads = route_writes = bandwidth_updates = 0;
                    int status = bladerf_set_bandwidth(
                        dev, ch, values[i].request, &actual);
                    int repeat = bladerf_set_bandwidth(dev, ch ^ 2,
                                                       values[i].request, NULL);
                    bool ok =
                        status == 0 && repeat == 0 && actual == *current &&
                        bladerf_get_bandwidth(dev, ch, &readback) == 0 &&
                        readback == values[i].normalized && route_reads == 0 &&
                        route_writes == 0 && bandwidth_updates == 0;
                    const unsigned int noop_writes = route_writes;
                    route_reads = route_writes = 0;
                    actual                     = 0;
                    status = bladerf_set_bandwidth(dev, ch, 4000000, &actual);
                    ok &=
                        status == route_error && rffe == (routes[r] | enabled);
                    if (route_error == 0) {
                        ok &= actual == 4000000 && *current == actual &&
                              route_writes == 2 && bandwidth_updates == 1;
                    } else {
                        ok &= actual == 0 && *current == values[i].normalized &&
                              route_writes == 0 && bandwidth_updates == 0;
                    }
                    if (!ok) {
                        fprintf(stderr,
                                "bandwidth ch=%d route=%zu request=%u "
                                "no-op writes=%u changed status=%d actual=%u\n",
                                ch, r, values[i].request, noop_writes, status,
                                actual);
                        ++failures;
                    }
                    ++cases;
                }
            }

            route_error = 0;
            for (unsigned int fault = 1; fault <= 2; ++fault) {
                bd->phy->current_rx_bw_Hz = bd->phy->current_tx_bw_Hz = 2000000;
                rffe              = tx0 | tx1 | enabled;
                bandwidth_updates = 0;
                restore_fault     = fault;
                uint32_t actual   = 0;
                int status = bladerf_set_bandwidth(dev, ch, 5000000, &actual);
                bool ok    = status == BLADERF_ERR_TIMEOUT && actual == 0 &&
                             bandwidth_updates == 1 &&
                             bd->pending_tx_spdt == (tx0 | tx1);
                restore_fault = 0;
                route_reads = route_writes = 0;
                status = bladerf_set_bandwidth(dev, ch ^ 2, 5000000, &actual);
                ok &= status == 0 && actual == 5000000 && route_reads == 1 &&
                      route_writes == (fault == 1) && bandwidth_updates == 1 &&
                      bd->pending_tx_spdt == 0 && rffe == (tx0 | tx1 | enabled);
                if (!ok) {
                    fprintf(stderr,
                            "bandwidth retry ch=%d fault=%u writes=%u\n", ch,
                            fault, route_writes);
                    ++failures;
                }
                ++cases;
            }
            bandwidth_updates = 0;
            bandwidth_error   = -ETIMEDOUT;
            uint32_t actual   = 0;
            int status = bladerf_set_bandwidth(dev, ch, 6000000, &actual);
            uint32_t readback = 0;
            bool ok = status < 0 &&
                      status == errno_ad9361_to_bladerf(bandwidth_error) &&
                      actual == 0 && bandwidth_updates == 1 &&
                      bladerf_get_bandwidth(dev, ch, &readback) == 0 &&
                      readback == 5000000 && rffe == (tx0 | tx1 | enabled);
            bandwidth_error = 0;
            status          = bladerf_set_bandwidth(dev, ch, 6000000, &actual);
            failures += !ok || status != 0 || actual != 6000000 ||
                        bandwidth_updates != 2;
            ++cases;
        }
        bladerf_close(dev);
        printf("bandwidth idempotence: %u/%u passed\n", cases - failures,
               cases);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--calibration-route-retry") == 0) {
        struct controller_fns host = __real_rfic_host_control;
        struct backend_fns be = backend;
        const uint32_t routes = (RFFE_CONTROL_SPDT_LOWBAND << RFFE_CONTROL_TX_SPDT_1) |
                                (RFFE_CONTROL_SPDT_LOWBAND << RFFE_CONTROL_TX_SPDT_2);
        const uint32_t active = (1u << RFFE_CONTROL_TXNRX) |
                                (1u << RFFE_CONTROL_MIMO_TX_EN_0) |
                                (1u << RFFE_CONTROL_MIMO_TX_EN_1);
        unsigned int failures = 0;
        be.rffe_control_write = calibration_write;
        be.retune2 = quick_tx;
        be.ad9361_spi_read = filter_register;
        host.standby = standby;
        host.get_sample_rate = get_calibration_rate;
        host.set_txmute = lane_txmute;
        for (unsigned int setting = 0; setting < 3; ++setting) {
            for (unsigned int fault = 0; fault < 3; ++fault) {
                for (unsigned int change = 0; change < 6; ++change) {
                    struct bladerf *dev = NULL;
                    assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
                    struct bladerf2_board_data *bd = dev->board_data;
                    if (setting == 1) {
                        bd->phy = calloc(1, sizeof(*bd->phy));
                        assert(bd->phy != NULL);
                    }
                    bd->rfic = &host;
                    bd->tuning_mode = BLADERF_TUNING_MODE_HOST;
                    dev->backend = &be;
                    uint32_t expected = routes | active;
                    rffe = expected;
                    calibration_rate = 6000000;
                    restore_fault = fault;
                    int first = assign_rx(dev, setting);
                    bool passed = first == (fault ? BLADERF_ERR_TIMEOUT : 0);
                    passed &= rffe == (fault == 1 ? active : expected);
                    if (fault == 1) {
                        passed &= assign_rx(dev, setting) == BLADERF_ERR_TIMEOUT;
                        passed &= rffe == active;
                    }
                    restore_fault = 0;
                    if (change == 1) {
                        assert(bladerf_enable_module(dev, BLADERF_CHANNEL_TX(0), false) == 0);
                        expected &= ~((RFFE_CONTROL_SPDT_MASK << RFFE_CONTROL_TX_SPDT_1) |
                                      (1u << RFFE_CONTROL_MIMO_TX_EN_0));
                    } else if (change == 2) {
                        assert(bladerf_select_band(dev, BLADERF_CHANNEL_TX(0), 4000000000u) == 0);
                        expected = active | (RFFE_CONTROL_SPDT_HIGHBAND << RFFE_CONTROL_TX_SPDT_1) |
                                            (RFFE_CONTROL_SPDT_HIGHBAND << RFFE_CONTROL_TX_SPDT_2);
                    }
                    if (change == 3) {
                        struct bladerf_quick_tune profile = { .nios_profile = 0 };
                        assert(bladerf_schedule_retune(dev, BLADERF_CHANNEL_TX(0),
                                   BLADERF_RETUNE_NOW, 0, &profile) == 0);
                        expected = active;
                    } else if (change == 4) {
                        rffe = active | (RFFE_CONTROL_SPDT_HIGHBAND << RFFE_CONTROL_TX_SPDT_1);
                        expected = rffe;
                    } else if (change == 5) {
                        struct bladerf_quick_tune profile = { .nios_profile = 0 };
                        assert(bladerf_schedule_retune(dev, BLADERF_CHANNEL_TX(0),
                                                       1000, 0, &profile) == 0);
                        passed &= rffe == expected;
                        /* The queued shutdown takes effect before the retry. */
                        rffe &= ~tx_switches;
                        expected = active;
                    }
                    rffe |= (1u << RFFE_CONTROL_ENABLE);
                    expected |= (1u << RFFE_CONTROL_ENABLE);
                    int retry = assign_rx(dev, setting);
                    passed &= retry == 0 && rffe == expected;
                    if (!passed) {
                        fprintf(stderr, "setting=%u fault=%u change=%u first=%d retry=%d "
                                "RFFE=%08x expected=%08x\n",
                                setting, fault, change, first, retry, rffe, expected);
                        ++failures;
                    }
                    bladerf_close(dev);
                }
            }
        }
        printf("calibration route retry: %u/54 cases passed\n", 54 - failures);
        return failures != 0;
    }
#ifdef ENABLE_BACKEND_LIBUSB
    if (argc == 2 && strcmp(argv[1], "--x2-enable-frequency") == 0) {
        struct controller_fns host = __real_rfic_host_control;
        struct backend_fns be = backend;
        struct bladerf_usb usb = { .fn = usb_driver_libusb.fn };
        host.get_frequency = gain_frequency;
        host.set_frequency = lane_frequency;
        host.set_txmute = lane_txmute;
        host.standby = standby;
        be.init_stream = backend_fns_usb.init_stream;
        be.deinit_stream = backend_fns_usb.deinit_stream;
        be.submit_stream_buffer = backend_fns_usb.submit_stream_buffer;
        be.enable_module = lane_backend_enable;
        be.stream = lane_stream;
        unsigned int failures = 0;
        for (unsigned int dir = 0; dir < 2; ++dir) {
            for (unsigned int lane = 0; lane < 2; ++lane) {
                for (unsigned int peer = 0; peer < 2; ++peer) {
                    struct bladerf *dev = NULL;
                    rffe = 0;
                    assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
                    struct bladerf2_board_data *bd = dev->board_data;
                    struct board_fns board = *dev->board;
                    board.get_sample_rate = stream_rate;
                    dev->board = &board;
                    bd->rfic = &host;
                    bd->tuning_mode = BLADERF_TUNING_MODE_HOST;
                    dev->backend = &be;
                    dev->backend_data = &usb;
                    const bladerf_channel ch = 2 * lane + dir;
                    const bladerf_channel next = ch ^ (2 * peer);
                    bladerf_channel_layout layout = BLADERF_RX_X2;
                    if (dir == BLADERF_TX) {
                        layout = BLADERF_TX_X2;
                    }
                    frequency_error = 0;
                    assert(bladerf_enable_module(dev, ch, true) == 0);
                    assert(_rffe_ch_enabled(rffe, ch));
                    assert(!_rffe_ch_enabled(rffe, ch ^ 2));
                    assert(bladerf_sync_config(dev, layout, BLADERF_FORMAT_SC16_Q11,
                                               4, 2048, 2, 1000) == 0);
                    bool changed = dir == BLADERF_RX || peer;
                    frequency_reads = frequency_writes = 0;
                    lane_backend_calls = 0;
                    requested_frequency = 0;
                    frequency_error = BLADERF_ERR_IO;
                    int first = bladerf_enable_module(dev, next, true);
                    int expected = 0;
                    if (changed) {
                        expected = BLADERF_ERR_IO;
                    }
                    bool passed = first == expected;
                    passed &= _rffe_ch_enabled(rffe, ch) &&
                              _rffe_ch_enabled(rffe, ch ^ 2) == changed;
                    unsigned int peer_switch = RFFE_CONTROL_RX_SPDT_1;
                    if (dir == BLADERF_TX) {
                        peer_switch = RFFE_CONTROL_TX_SPDT_1;
                    }
                    if (lane == 0) {
                        peer_switch += 2;
                    }
                    if (dir == BLADERF_RX && !peer) {
                        passed &= ((rffe >> peer_switch) & RFFE_CONTROL_SPDT_MASK) ==
                                  RFFE_CONTROL_SPDT_SHUTDOWN;
                    }
                    frequency_error = 0;
                    int retry = bladerf_enable_module(dev, next, true);
                    const unsigned int restarted = lane_backend_calls;
                    int repeat = bladerf_enable_module(dev, next, true);
                    passed &= retry == 0 && repeat == 0 &&
                              restarted == 2u * (dir == BLADERF_RX) &&
                              lane_backend_calls == restarted &&
                              frequency_reads == 2u * changed &&
                              frequency_writes == 2u * changed;
                    if (changed) {
                        passed &= requested_frequency == 1000000000 &&
                                  ((rffe >> peer_switch) & RFFE_CONTROL_SPDT_MASK) ==
                                      RFFE_CONTROL_SPDT_LOWBAND;
                    }
                    printf("dir=%u lane=%u peer=%u first=%d retry=%d "
                           "frequency=%" PRIu64 " reads=%u writes=%u passed=%d\n",
                           dir, lane, peer, first, retry, requested_frequency,
                           frequency_reads, frequency_writes, passed);
                    failures += !passed;
                    bladerf_close(dev);
                }
            }
        }
        return failures != 0;
    }
#endif
    if (argc == 2 && strcmp(argv[1], "--counter-readiness") == 0) {
        struct bladerf *dev = NULL;
        struct bladerf_stream_counters counts;
        const uint8_t image = 0;
        size_t length;
        bool passed = true;
        fpga_patch = 1;
        assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
        assert(bladerf_get_fpga_bytes(dev, &length) == 0);
        struct bladerf2_board_data *bd = dev->board_data;
        for (unsigned int i = 0; i < 3; ++i) {
            assert(bd->state == STATE_INITIALIZED);
            assert(bladerf_get_stream_counters(dev, BLADERF_RX, &counts) == 0);
            assert(counts.overruns == (UINT64_C(5) << 32) + 1 &&
                   counts.underruns == 0);
            assert(bladerf_get_stream_counters(dev, BLADERF_TX, &counts) == 0);
            assert(counts.underruns == (UINT64_C(29) << 32) + 25 &&
                   counts.overruns == 0);
            if (i == 2) {
                break;
            }
            fail_version = i == 0 ? BLADERF_ERR_TIMEOUT : 0;
            fail_init    = i == 1;
            assert(dev->board->load_fpga(dev, &image, length) ==
                   BLADERF_ERR_TIMEOUT);
            assert(bd->state == STATE_FPGA_LOADED);
            assert((bd->rfic == NULL) == (i == 0));
            unsigned int before = counter_reads;
            int rx = bladerf_get_stream_counters(dev, BLADERF_RX, &counts);
            int tx = bladerf_get_stream_counters(dev, BLADERF_TX, &counts);
            fprintf(stderr, "partial stream counters RX=%d TX=%d reads=%u\n",
                    rx, tx, counter_reads - before);
            passed &= rx == BLADERF_ERR_NOT_INIT && tx == BLADERF_ERR_NOT_INIT &&
                      counter_reads == before;
            fail_version = fail_init = 0;
            assert(dev->board->load_fpga(dev, &image, length) == 0);
        }
        bladerf_close(dev);
        return !(passed && counter_reads == 12);
    }
    if (argc == 2 && strcmp(argv[1], "--reload-recovery") == 0) {
        const struct {
            int cleanup, load;
        } cases[] = {
            { BLADERF_ERR_TIMEOUT, 0 },
            { BLADERF_ERR_TIMEOUT, BLADERF_ERR_IO },
            { BLADERF_ERR_NODEV, 0 },
        };
        const uint8_t image = 0;
        for (unsigned int host = 0; host < 2; ++host) {
            for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
                struct bladerf *dev = NULL;
                size_t length;
                cleanup_error = 0;
                assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
                assert(bladerf_get_fpga_bytes(dev, &length) == 0);
                struct bladerf2_board_data *bd = dev->board_data;
                bd->rfic = &__real_rfic_fpga_control;
                if (host) {
                    bd->tuning_mode = BLADERF_TUNING_MODE_HOST;
                    bd->rfic = &__real_rfic_host_control;
                    bd->phy = calloc(1, sizeof(*bd->phy));
                    assert(bd->phy != NULL);
                    bd->phy->pdata = calloc(1, sizeof(*bd->phy->pdata));
                    assert(bd->phy->pdata != NULL);
                }
                cleanup_calls = load_calls = 0;
                cleanup_error = cases[i].cleanup;
                load_error = cases[i].load;
                const int result = dev->board->load_fpga(dev, &image, length);
                assert(cleanup_calls == 1);
                if (cases[i].cleanup == BLADERF_ERR_NODEV) {
                    assert(result == BLADERF_ERR_NODEV && load_calls == 0);
                    assert(dev->invalidated);
                    assert(dev->board->load_fpga(dev, &image, length) ==
                           BLADERF_ERR_NODEV);
                    assert(cleanup_calls == 1 && load_calls == 0);
                } else {
                    assert(result == cases[i].load && load_calls == 1);
                    if (load_error != 0) {
                        assert(bd->state == STATE_FIRMWARE_LOADED);
                        assert(bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
                        load_error = 0;
                        assert(dev->board->load_fpga(dev, &image, length) == 0);
                        assert(cleanup_calls == 1 && load_calls == 2);
                    }
                    assert(bd->state == STATE_INITIALIZED);
                    assert(bd->tuning_mode == BLADERF_TUNING_MODE_FPGA);
                    assert(rfic_state == BLADERF_RFIC_INIT_STATE_ON);
                }
                bladerf_close(dev);
            }
        }
        puts("PASS: reload recovers from old controller timeouts in both modes");
        return 0;
    }
    bool csv_errors = argc == 2 && strcmp(argv[1], "--gain-csv-errors") == 0;
    if (csv_errors || (argc == 2 && strcmp(argv[1], "--gain-path") == 0)) {
        const struct board_fns board = {
            .name          = "bladerf2",
            .get_frequency = gain_frequency,
            .set_gain      = gain_write,
        };
        struct bladerf_flash_arch flash = { .psize_bytes = 256,
                                            .tsize_bytes = 1 << 20 };
        struct bladerf dev       = { .board = &board, .flash_arch = &flash };
        const bladerf_channel ch = BLADERF_CHANNEL_TX(0);
        char boundary[PATH_MAX + 1];
        int fd = mkstemps(gain_path, 4);
        assert(fd >= 0);
        FILE *file = fdopen(fd, "w");
        assert(file);
        const char contents[] = "Serial: fixture\n"
            "TX Chain,TX Gain,Frequency of Signal (Hz),Frequency of "
            "bladeRF+PXI (Hz),VSA Measured Power (dBm)\n"
            "0,60,1000000000,1000000000,";
        fprintf(file, "%s3\n", contents);
        assert(fclose(file) == 0);
        strcpy(dev.ident.serial, "fixture");
        MUTEX_INIT(&dev.lock);
        memset(boundary, 'x', PATH_MAX);
        boundary[PATH_MAX] = '\0';
        int at_limit       = bladerf_load_gain_calibration(&dev, ch, boundary);
        boundary[PATH_MAX - 1] = '\0';
        int below_limit     = bladerf_load_gain_calibration(&dev, ch, boundary);
        fail_gain_path_copy = true;
        int no_memory = bladerf_load_gain_calibration(&dev, ch, gain_path);
        fail_gain_path_copy = false;
        int recovered = bladerf_load_gain_calibration(&dev, ch, gain_path);
        bool passed   = at_limit == BLADERF_ERR_INVAL &&
                      below_limit == BLADERF_ERR_NO_FILE &&
                      no_memory == BLADERF_ERR_MEM && recovered == 0 &&
                      dev.gain_tbls[ch].n_entries == 1 &&
                      dev.gain_tbls[ch].entries[0].gain_corr == 3;
        printf("gain path: at limit=%d below limit=%d allocation=%d retry=%d\n",
               at_limit, below_limit, no_memory, recovered);
        if (csv_errors) {
            char binary[sizeof(gain_path)];
            strcpy(binary, gain_path);
            strcpy(strrchr(binary, '.'), ".tbl");
            uint8_t *before = NULL, *after = NULL;
            size_t before_size, after_size;
            assert(__real_file_read_buffer(binary, &before, &before_size) == 0);
            assert(before_size > 0);
            FILE *csv = fopen(gain_path, "w");
            assert(csv && fclose(csv) == 0);
            int empty = bladerf_load_gain_calibration(&dev, ch, gain_path);
            int readback = __real_file_read_buffer(binary, &after, &after_size);
            bool preserved = readback == 0 && after_size == before_size &&
                             memcmp(before, after, before_size) == 0;
            free(after);
            after = NULL;
            struct bladerf_gain_cal_tbl *table = &dev.gain_tbls[ch];
            passed &= empty == BLADERF_ERR_INVAL && preserved &&
                      table->enabled && table->n_entries == 1 &&
                      table->entries[0].gain_corr == 3;

            csv = fopen(gain_path, "w");
            assert(csv && fprintf(csv, "%s5\n", contents) > 0 && fclose(csv) == 0);
            fail_gain_image_pack = true;
            int pack = bladerf_load_gain_calibration(&dev, ch, gain_path);
            readback = __real_file_read_buffer(binary, &after, &after_size);
            passed &= pack == BLADERF_ERR_MEM && table->entries[0].gain_corr == 3 &&
                      readback == 0 && after_size == before_size &&
                      memcmp(before, after, before_size) == 0;
            free(after);
            free(before);

            /* Limit only the child's temporary output to model a late flush error. */
            pid_t child = fork();
            assert(child >= 0);
            if (child == 0) {
                struct rlimit limit;
                assert(getrlimit(RLIMIT_FSIZE, &limit) == 0);
                limit.rlim_cur = 1;
                assert(signal(SIGXFSZ, SIG_IGN) != SIG_ERR);
                assert(setrlimit(RLIMIT_FSIZE, &limit) == 0);
                int status = gain_cal_csv_to_bin(&dev, gain_path, binary, ch);
                int load = bladerf_load_gain_calibration(&dev, ch, gain_path);
                _exit(status == BLADERF_ERR_IO && load == BLADERF_ERR_IO &&
                      table->entries[0].gain_corr == 3 ? 0 : 1);
            }
            int child_status;
            assert(waitpid(child, &child_status, 0) == child);
            bool flush = WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0;

            assert(unlink(binary) == 0 && mkdir(binary, 0700) == 0);
            int blocked = bladerf_load_gain_calibration(&dev, ch, gain_path);
            passed &= table->enabled && table->entries[0].gain_corr == 3;
            assert(rmdir(binary) == 0);
            int retry = bladerf_load_gain_calibration(&dev, ch, gain_path);
            passed &= flush && blocked == BLADERF_ERR_IO && retry == 0 &&
                      table->n_entries == 1 && table->entries[0].gain_corr == 5;
            printf("CSV conversion: empty=%d bytes preserved=%d pack=%d "
                   "flush detected=%d output directory=%d retry=%d\n",
                   empty, preserved, pack, flush, blocked, retry);
        }
        gain_cal_tbl_free(&dev.gain_tbls[ch]);
        MUTEX_DESTROY(&dev.lock);
        assert(unlink(gain_path) == 0);
        strcpy(strrchr(gain_path, '.'), ".tbl");
        assert(unlink(gain_path) == 0);
        return !passed;
    }
    if (argc == 2 && strcmp(argv[1], "--async-init") == 0) {
        const struct board_fns board = {
            .init_stream = initialize_stream, .get_sample_rate = stream_rate,
        };
        const struct {
            int init_error, rate_error;
            unsigned int timeout;
        } cases[] = {
            { BLADERF_ERR_MEM, 0, 1000 },
            { BLADERF_ERR_IO, 0, 1000 },
            { BLADERF_ERR_NODEV, 0, 1000 },
            { BLADERF_ERR_TIMEOUT, 0, 1000 },
            { BLADERF_ERR_NODEV, BLADERF_ERR_NODEV, 1000 },
            { 0, 0, 0 },
            { 0, BLADERF_ERR_NODEV, 1000 },
            { 0, BLADERF_ERR_IO, 1000 },
            { 0, 0, 1000 },
        };
        const struct rlimit core_limit = { 0, 0 };
        assert(setrlimit(RLIMIT_CORE, &core_limit) == 0);
        unsigned int failures = 0;
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const pid_t child = fork();
            assert(child >= 0);
            if (child == 0) {
                struct bladerf dev = { .board = &board };
                struct bladerf_stream *stream = NULL;
                stream_init_error = cases[i].init_error;
                stream_rate_error = cases[i].rate_error;
                initialized_stream.transfer_timeout = cases[i].timeout;
                MUTEX_INIT(&dev.lock);
                alarm(3);
                const int result = bladerf_init_stream(
                    &stream, &dev, stream_callback, NULL, 8,
                    BLADERF_FORMAT_SC16_Q11, 8192, 4, NULL);
                const int locked = pthread_mutex_trylock(&dev.lock);
                if (locked == 0) {
                    MUTEX_UNLOCK(&dev.lock);
                }
                bool passed = result == cases[i].init_error && locked == 0;
                if (cases[i].init_error != 0) {
                    passed = passed && stream == NULL && stream_rate_reads == 0;
                } else {
                    passed = passed && stream == &initialized_stream;
                }
                MUTEX_DESTROY(&dev.lock);
                return !passed;
            }
            int status;
            assert(waitpid(child, &status, 0) == child);
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                fprintf(stderr, "async init case=%zu init=%d rate=%d "
                        "timeout=%u child_status=%d\n", i, cases[i].init_error,
                        cases[i].rate_error, cases[i].timeout, status);
                ++failures;
            }
        }
        printf("async init: %zu/%zu cases passed\n",
               sizeof(cases) / sizeof(cases[0]) - failures,
               sizeof(cases) / sizeof(cases[0]));
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--disconnect") == 0) {
        unsigned int failures = 0;
        bladerf_log_set_verbosity(BLADERF_LOG_LEVEL_CRITICAL);
        for (int board = 0; board < 2; ++board) {
            classic = board != 0;
            gpio    = 1;
            for (unsigned int stage = 0; stage < 3; ++stage) {
                struct bladerf *dev = NULL;
                departed            = false;
                assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
                retunes_before_departure = stage;
                departed                 = stage == 0;
                departed_io = close_io = closed_invalidated = 0;
                bladerf_close(dev);
                if (departed_io != 1 || closed_invalidated != 1) {
                    fprintf(stderr,
                            "disconnect board=%d stage=%u late=%u "
                            "invalidated=%u\n",
                            board, stage, departed_io, closed_invalidated);
                    ++failures;
                }
                departed = false;
                assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
                bladerf_close(dev);
            }
        }
        assert(calls == closed);
        printf("disconnect close: %u/6 cases passed\n", 6 - failures);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--calibration-bounds") == 0) {
        const size_t lengths[] = {0, 23, 31, 32, 43, 44, 63, 64};
        const uint32_t counts[] = {0, 1, 2, UINT32_MAX};
        const size_t minimum_lengths[2][4] = {
            {SIZE_MAX, 32, 40, SIZE_MAX}, {SIZE_MAX, 44, 64, SIZE_MAX}};
        unsigned int cases = 0, failures = 0;
        for (unsigned int version = 1; version <= 2; ++version) {
            for (unsigned int n = 0; n < 4; ++n) {
                for (unsigned int l = 0; l < 8; ++l) {
                    uint8_t payload[64] = {0};
                    const size_t length = lengths[l];
                    payload[0] = 0xb1;
                    payload[1] = 0x1a;
                    payload[6] = version;
                    payload[10] = counts[n];
                    payload[11] = counts[n] >> 8;
                    payload[12] = counts[n] >> 16;
                    payload[13] = counts[n] >> 24;
                    uint8_t *buffer = malloc(length + (length == 0));
                    assert(buffer != NULL);
                    memcpy(buffer, payload, length);
                    struct dc_cal_tbl *table = dc_cal_tbl_load(buffer, length);
                    const bool valid = length >= minimum_lengths[version - 1][n];
                    if ((table != NULL) != valid) {
                        fprintf(stderr, "calibration version=%u count=%u "
                                "length=%zu accepted=%d\n", version, counts[n],
                                length, table != NULL);
                        ++failures;
                    }
                    dc_cal_tbl_free(&table);
                    free(buffer);
                    ++cases;
                }
            }
        }
        struct bladerf dev;
        struct bladerf_flash_arch flash;
        struct dc_cal_tbl *table = NULL;
        memset(&dev, 0, sizeof(dev));
        memset(&flash, 0, sizeof(flash));
        flash.psize_bytes = 256;
        flash.tsize_bytes = 4 * 1024 * 1024;
        dev.flash_arch = &flash;
        struct bladerf_image *image = bladerf_alloc_image(
            NULL, BLADERF_IMAGE_TYPE_RX_DC_CAL, UINT32_MAX, 32);
        assert(image != NULL);
        image->data[0] = 0xb1;
        image->data[1] = 0x1a;
        image->data[6] = 2;
        image->data[10] = 1;
        int fd = mkstemp(calibration_path);
        assert(fd >= 0 && close(fd) == 0);
        assert(bladerf_image_write(NULL, image, calibration_path) == 0);
        bladerf_free_image(image);
        int status = __real_dc_cal_tbl_image_load(&dev, &table, calibration_path);
        if (status != BLADERF_ERR_INVAL || table != NULL) ++failures;
        dc_cal_tbl_free(&table);
        assert(unlink(calibration_path) == 0);
        ++cases;
        printf("calibration bounds: %u/%u cases passed\n", cases - failures, cases);
        return failures != 0;
    }
#ifdef ENABLE_BACKEND_USB
    if (argc == 2 && strcmp(argv[1], "--usb-stream-owner") == 0) {
        const struct board_fns board = { .get_fw_version = firmware };
        const struct usb_fns driver  = { .init_stream   = init_usb_owner,
                                         .deinit_stream = release_usb_owner };
        const struct backend_fns *backends[] = { &backend_fns_usb,
                                                 &backend_fns_usb_legacy };
        unsigned int failures                = 0;
        for (unsigned int b = 0; b < 2; ++b) {
            for (unsigned int i = 0; i < 3; ++i) {
                struct stream_owner owner = { .attach = i != 0,
                                              .status = BLADERF_ERR_MEM };
                struct bladerf_usb usb    = { .fn = &driver, .driver = &owner };
                struct bladerf dev        = { .board        = &board,
                                              .backend      = backends[b],
                                              .backend_data = &usb };
                struct bladerf_stream *stream = NULL;
                if (i == 2) {
                    owner.status = 0;
                }
                int status =
                    async_init_stream(&stream, &dev, stream_callback, NULL, 2,
                                      BLADERF_FORMAT_SC16_Q11, 2048, 1, NULL);
                bool ok =
                    status == owner.status && (stream != NULL) == (status == 0);
                if (stream != NULL) {
                    async_deinit_stream(stream);
                }
                ok &= owner.empty_calls == 0 && owner.releases == owner.attach;
                printf("USB stream owner backend=%u case=%u status=%d "
                       "empty=%u releases=%u\n",
                       b, i, status, owner.empty_calls, owner.releases);
                failures += !ok;
            }
        }
        return failures != 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--bootloader-stage") == 0 ||
                      strcmp(argv[1], "--bootloader-usb") == 0 ||
                      strcmp(argv[1], "--bootloader-interfaces") == 0)) {
        const struct backend_fns *backends[] = {
            &backend_fns_usb, &backend_fns_usb_legacy};
        const struct {
            int prepare, command;
            bool invalidate;
            uint8_t previous;
            int restore;
        } cases[] = {
            { 0, 0, true, USB_IF_NULL, 0 },
            { 0, BLADERF_ERR_NODEV, true, USB_IF_NULL, 0 },
            { 0, BLADERF_ERR_TIMEOUT, true, USB_IF_NULL, 0 },
            { BLADERF_ERR_IO, 0, false, USB_IF_NULL, 0 },
            { BLADERF_ERR_UNSUPPORTED, 0, false, USB_IF_NULL, 0 },
            { BLADERF_ERR_TIMEOUT, 0, false, USB_IF_NULL, 0 },
            { BLADERF_ERR_UNEXPECTED, 0, false, USB_IF_NULL, 0 },
            { BLADERF_ERR_NODEV, 0, true, USB_IF_NULL, 0 },
            { BLADERF_ERR_INVAL, 0, false, USB_IF_NULL, 0 },
            { 0, BLADERF_ERR_IO, true, USB_IF_NULL, 0 },
            { 0, BLADERF_ERR_UNEXPECTED, true, USB_IF_NULL, 0 },
            { 0, BLADERF_ERR_INVAL, false, USB_IF_NULL, 0 },
            { 0, BLADERF_ERR_UNSUPPORTED, false, USB_IF_NULL, 0 },
            { 0, BLADERF_ERR_MEM, false, USB_IF_RF_LINK, 0 },
            { 0, BLADERF_ERR_PERMISSION, false, USB_IF_CONFIG, 0 },
            { 0, BLADERF_ERR_UNSUPPORTED, false, USB_IF_SPI_FLASH, 0 },
            { BLADERF_ERR_PERMISSION, 0, false, USB_IF_RF_LINK, 0 },
            { 0, 0, true, USB_IF_RF_LINK, 0 },
            { 0, BLADERF_ERR_TIMEOUT, true, USB_IF_RF_LINK, 0 },
            { 0, BLADERF_ERR_IO, true, USB_IF_CONFIG, 0 },
            { 0, BLADERF_ERR_MEM, false, USB_IF_RF_LINK, BLADERF_ERR_IO },
            { 0, BLADERF_ERR_PERMISSION, true, USB_IF_CONFIG,
              BLADERF_ERR_NODEV },
        };
        unsigned int failures = 0, count = 0;
        bladerf_log_set_verbosity(BLADERF_LOG_LEVEL_CRITICAL);
        for (unsigned int b = 0; b < ARRAY_SIZE(backends); ++b) {
            struct backend_fns be = backend;
            be.jump_to_bootloader = backends[b]->jump_to_bootloader;
            be.close = backends[b]->close;
            be.get_device_speed = backends[b]->get_device_speed;
            for (unsigned int i = 0; i < ARRAY_SIZE(cases); ++i) {
                const uint8_t previous = cases[i].previous;
                if (previous &&
                    strcmp(argv[1], "--bootloader-interfaces") != 0) {
                    continue;
                }
                ++count;
                struct bladerf *dev = NULL;
                struct bladerf_usb *usb = calloc(1, sizeof(*usb));
                assert(usb != NULL);
                departed         = false;
                selected_setting = USB_IF_NULL;
                assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
                usb->fn = &usb_driver;
                dev->backend = &be;
                dev->backend_data = usb;
                jumps = setting_error = restore_error = 0;
                if (previous != USB_IF_NULL) {
                    /* A zero-page read selects the real backend's post-flash
                     * interface without reading or writing any device data. */
                    fpga_reply = previous == USB_IF_RF_LINK;
                    if (previous == USB_IF_SPI_FLASH)
                        fpga_reply = BLADERF_ERR_IO;
                    int setup = backends[b]->read_flash_pages(dev, NULL, 0, 0);
                    assert(setup == (fpga_reply < 0 ? fpga_reply : 0));
                    assert(selected_setting == previous);
                }
                settings = jumps = usb_closed = wrong_order = departed_io = 0;
                restore_error = cases[i].restore;
                setting_error = cases[i].prepare;
                jump_error = cases[i].command;
                int expected = jump_error;
                if (setting_error != 0) expected = setting_error;
                int status = bladerf_jump_to_bootloader(dev);
                const bool restore = previous && !setting_error &&
                                     (!cases[i].invalidate || restore_error);
                const uint8_t expected_setting =
                    setting_error || (restore && !restore_error) ? previous
                                                                 : USB_IF_NULL;
                bool failed = status != expected || settings != 1u + restore ||
                              selected_setting != expected_setting ||
                              jumps != (setting_error == 0) || wrong_order != 0;
                bool invalidated = dev->invalidated;
                if (!cases[i].invalidate) {
                    failed |= bladerf_device_speed(dev) != BLADERF_DEVICE_SPEED_SUPER;
                }
                setting_error = restore_error = 0;
                if (cases[i].restore && !cases[i].invalidate) {
                    fpga_reply = previous == USB_IF_RF_LINK;
                    failed |=
                        backends[b]->read_flash_pages(dev, NULL, 0, 0) != 0 ||
                        selected_setting != previous;
                }
                unsigned int before_close = settings;
                close_io = 0;
                bladerf_close(dev);
                failed |= departed_io != 0 || usb_closed != 1;
                failed |= invalidated != cases[i].invalidate ||
                          settings != before_close + !cases[i].invalidate ||
                          (close_io == 0) != cases[i].invalidate;
                if (failed) {
                    fprintf(stderr, "bootloader USB backend=%u prepare=%d command=%d "
                            "status=%d invalidated=%d settings=%u jumps=%u close=%u\n",
                            b, cases[i].prepare, jump_error, status, invalidated,
                            settings, jumps, close_io);
                    ++failures;
                }
            }
        }
        printf("bootloader USB: %u/%u cases passed\n", count - failures, count);
        return failures != 0;
    }
#endif
    if (argc == 2 && (strcmp(argv[1], "--calibration") == 0 ||
                     strcmp(argv[1], "--calibration-errors") == 0)) {
        const bool errors = strcmp(argv[1], "--calibration-errors") == 0;
        const int results[] = {0, BLADERF_ERR_IO, BLADERF_ERR_MEM};
        unsigned int failures = 0;
        struct bladerf_image *image = bladerf_alloc_image(
            NULL, BLADERF_IMAGE_TYPE_RX_DC_CAL, UINT32_MAX, 44);
        assert(image != NULL);
        image->data[0] = 0xb1;
        image->data[1] = 0x1a;
        image->data[6] = 2;
        image->data[10] = 1;
        image->data[25] = 0xca;
        image->data[26] = 0x9a;
        image->data[27] = 0x3b;
        image->data[28] = 7;
        int fd = mkstemp(calibration_path);
        assert(fd >= 0 && close(fd) == 0);
        assert(bladerf_image_write(NULL, image, calibration_path) == 0);
        bladerf_free_image(image);
        classic = calibration = true;
        bladerf_log_set_verbosity(BLADERF_LOG_LEVEL_ERROR);
        if (errors) {
            assert(unsetenv("BLADERF_FORCE_NO_FPGA_PRESENT") == 0);
        } else {
            assert(setenv("BLADERF_FORCE_NO_FPGA_PRESENT", "1", 1) == 0);
        }
        for (unsigned int i = 0; i < sizeof(results) / sizeof(results[0]); ++i) {
            struct bladerf *dev = NULL;
            configured = 0;
            read_error = results[i];
            images_allocated = images_freed = tables_loaded = 0;
            assert(bladerf_open_with_devinfo(&dev, NULL) == 0);
            int gain_status = 0;
            if (!errors && read_error == 0) {
                size_t bytes;
                assert(bladerf_get_fpga_bytes(dev, &bytes) == 0);
                fd = mkstemp(image_path);
                assert(fd >= 0 && ftruncate(fd, bytes) == 0 && close(fd) == 0);
                gpio = 1;
                assert(bladerf_load_fpga(dev, image_path) == 0);
                gain_status = bladerf_set_gain_mode(
                    dev, BLADERF_CHANNEL_RX(0), BLADERF_GAIN_AUTOMATIC);
                assert(unlink(image_path) == 0);
            }
            bladerf_close(dev);
            unsigned int expected = 2;
            if (read_error != 0) expected = 0;
            if (tables_loaded != expected || images_allocated != images_freed ||
                gain_status != 0) {
                fprintf(stderr, "calibration read=%d loaded=%u expected=%u "
                        "images=%u/%u agc=%d\n", read_error, tables_loaded,
                        expected, images_allocated, images_freed, gain_status);
                ++failures;
            }
        }
        assert(calls == closed);
        assert(unlink(calibration_path) == 0);
        printf("calibration %s: %u/3 cases passed\n",
               argv[1], 3 - failures);
        return failures != 0;
    }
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
    if (argc == 2 && (strcmp(argv[1], "--reset") == 0 ||
                     strcmp(argv[1], "--bootloader") == 0)) {
        const bool bootloader = strcmp(argv[1], "--bootloader") == 0;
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
            int status;
            if (bootloader) {
                status = bladerf_jump_to_bootloader(dev);
            } else {
                status = bladerf_device_reset(dev);
            }
            assert(status == reset_error);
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
        printf("%s close: %u/7 cases passed\n", argv[1], 7 - failures);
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
