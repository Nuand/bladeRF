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

/* Hardware-free tests of the production NIOS query and board selection paths.
 * Only the libusb bulk transaction and RFIC controllers are replaced. No discovery,
 * device open, or physical RF operation is performed. */
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define libusb_bulk_transfer mock_bulk_transfer
#include "../src/backend/usb/libusb.c"
#undef libusb_bulk_transfer
#include "board/bladerf2/common.h"
#include "ad936x.h"
#include "streaming/sync_worker.h"
#include "nios_pkt_16x64.h"
#include "nios_pkt_8x32.h"

extern const struct backend_fns backend_fns_usb;
extern const struct backend_fns backend_fns_usb_legacy;
extern const struct board_fns bladerf2_board_fns;

#define REQUIRE(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static int transfer_result;
static int transfer_length = 16;
static uint8_t error_endpoint = PERIPHERAL_EP_IN;
static bool reply_success = true;
static int corrupt_byte = -1;
static uint64_t reply_mask;
static unsigned int transfers;
static unsigned int host_calls, fpga_calls;
static bool fpga_present = true;
static int host_init_error, fpga_init_error, fpga_state_error;
static unsigned int controller_writes;
static bladerf_rfic_init_state host_state, fpga_state;
static unsigned int load_phase;
static int load_error;
static int deinit_error;
static bool reload_cleanup_expected;

static void check_reload_cleanup(struct bladerf *dev)
{
    struct bladerf2_board_data *bd = dev->board_data;
    if (reload_cleanup_expected) {
        REQUIRE(load_phase == 0);
        REQUIRE(bd->state >= STATE_FPGA_LOADED);
        REQUIRE(bd->tuning_modes_state == TUNING_MODES_VALID);
    }
}

int LIBUSB_CALL mock_bulk_transfer(libusb_device_handle *handle,
    unsigned char endpoint, unsigned char *data, int length,
    int *transferred, unsigned int timeout)
{
    static const uint8_t request[16] = {0x45, 0x02};
    static uint8_t sync_address;
    (void)handle; (void)timeout;
    ++transfers;
    REQUIRE(length == 16);
    REQUIRE(endpoint == PERIPHERAL_EP_OUT || endpoint == PERIPHERAL_EP_IN);
    if (endpoint == PERIPHERAL_EP_OUT) {
        sync_address = 0;
        if (data[0] == NIOS_PKT_8x32_MAGIC) {
            uint8_t marker[sizeof(request)];
            sync_address = data[NIOS_PKT_8x32_IDX_ADDR];
            REQUIRE(sync_address == 1 || sync_address == 2);
            nios_pkt_8x32_pack(marker, NIOS_PKT_8x32_TARGET_VERSION, false,
                               sync_address, 0);
            REQUIRE(memcmp(data, marker, sizeof(marker)) == 0);
        }
    }
    if (sync_address != 0) {
        if (endpoint == PERIPHERAL_EP_IN) {
            nios_pkt_8x32_resp_pack(data, NIOS_PKT_8x32_TARGET_VERSION, false,
                                    sync_address, 0, true);
        }
        *transferred = length;
        return 0;
    }
    *transferred = endpoint == error_endpoint ? transfer_length : length;
    if (endpoint == error_endpoint && transfer_result != 0) return transfer_result;
    if (endpoint == PERIPHERAL_EP_OUT) {
        REQUIRE(memcmp(data, request, sizeof(request)) == 0);
        if (load_phase) REQUIRE(load_phase == 3);
    } else {
        nios_pkt_16x64_resp_pack(data, NIOS_PKT_16x64_TARGET_CAPABILITIES,
            false, NIOS_PKT_16x64_CAP_QUERY_TUNING_MODES,
            reply_mask, reply_success);
        if (corrupt_byte >= 0) data[corrupt_byte] ^= 0x80;
    }
    return 0;
}

static bool fake_fpga_present(struct bladerf *dev)
{ (void)dev; ++fpga_calls; return fpga_present; }
static int fake_host_state(struct bladerf *dev, bladerf_rfic_init_state *state)
{ (void)dev; ++host_calls; *state = host_state; return 0; }
static int fake_fpga_state(struct bladerf *dev, bladerf_rfic_init_state *state)
{
    (void)dev;
    ++fpga_calls;
    *state = fpga_state;
    return fpga_state_error;
}
static int fake_host_init(struct bladerf *dev)
{
    (void)dev;
    ++host_calls;
    ++controller_writes;
    if (host_init_error == BLADERF_ERR_IO) return host_init_error;
    host_state = BLADERF_RFIC_INIT_STATE_ON;
    return host_init_error;
}
static int fake_host_frequency(struct bladerf *dev, bladerf_channel ch,
                               bladerf_frequency *frequency)
{
    (void)dev;
    (void)ch;
    REQUIRE(host_state == BLADERF_RFIC_INIT_STATE_ON);
    *frequency = 915000000;
    return 0;
}
static int fake_fpga_init(struct bladerf *dev)
{
    (void)dev;
    ++fpga_calls;
    ++controller_writes;
    fpga_state = BLADERF_RFIC_INIT_STATE_ON;
    return fpga_init_error;
}
static int fake_host_deinit(struct bladerf *dev)
{
    ++host_calls;
    ++controller_writes;
    check_reload_cleanup(dev);
    if (deinit_error) return deinit_error;
    host_state = BLADERF_RFIC_INIT_STATE_OFF;
    return 0;
}
static int fake_fpga_deinit(struct bladerf *dev)
{
    ++fpga_calls;
    ++controller_writes;
    check_reload_cleanup(dev);
    if (deinit_error) return deinit_error;
    fpga_state = BLADERF_RFIC_INIT_STATE_OFF;
    return 0;
}

const struct controller_fns rfic_host_control = {
    .get_init_state = fake_host_state,
    .initialize = fake_host_init,
    .deinitialize = fake_host_deinit,
    .get_frequency = fake_host_frequency,
};
const struct controller_fns rfic_fpga_control = {
    .is_present = fake_fpga_present,
    .get_init_state = fake_fpga_state,
    .initialize = fake_fpga_init,
    .deinitialize = fake_fpga_deinit,
};

static void reset_controllers(void)
{
    host_calls = fpga_calls = 0;
    fpga_present = true;
    fpga_init_error = 0;
    deinit_error = 0;
    host_state = fpga_state = BLADERF_RFIC_INIT_STATE_ON;
}

static void test_configured_tuning_mode(struct bladerf *dev)
{
    struct bladerf2_board_data *bd = dev->board_data;
    bd->tuning_modes_state         = TUNING_MODES_VALID;
    bd->tuning_modes               = 3;
    bd->state                      = STATE_INITIALIZED;
    reset_controllers();
    bladerf_frequency frequency = 0;
    bladerf_tuning_mode selected;

    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_FPGA) == 0);
    host_init_error = BLADERF_ERR_TIMEOUT;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_HOST) ==
            BLADERF_ERR_TIMEOUT);
    REQUIRE(host_state == BLADERF_RFIC_INIT_STATE_ON);
    host_init_error = BLADERF_ERR_IO;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_HOST) ==
            BLADERF_ERR_IO);
    REQUIRE(host_state == BLADERF_RFIC_INIT_STATE_OFF);
    REQUIRE(bladerf_get_tuning_mode(dev, &selected) == BLADERF_ERR_NOT_INIT);
    REQUIRE(bladerf_get_frequency(dev, BLADERF_CHANNEL_RX(0), &frequency) ==
            BLADERF_ERR_NOT_INIT);
    host_init_error = 0;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_HOST) == 0);
    REQUIRE(bladerf_get_tuning_mode(dev, &selected) == 0 &&
            selected == BLADERF_TUNING_MODE_HOST);
    REQUIRE(bladerf_get_frequency(dev, BLADERF_CHANNEL_RX(0), &frequency) == 0 &&
            frequency == 915000000);

    for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
        for (bladerf_tuning_mode mode = BLADERF_TUNING_MODE_HOST;
             mode <= BLADERF_TUNING_MODE_FPGA; ++mode) {
            const bool host = mode == BLADERF_TUNING_MODE_HOST;
            const bladerf_tuning_mode other =
                host ? BLADERF_TUNING_MODE_FPGA : BLADERF_TUNING_MODE_HOST;
            bladerf_rfic_init_state *state = host ? &host_state : &fpga_state;
            REQUIRE(bladerf_set_tuning_mode(dev, mode) == 0);
            const struct controller_fns *owner = bd->rfic;
            unsigned int writes                = controller_writes;
            bd->module_format[dir]             = BLADERF_FORMAT_SC16_Q11;
            REQUIRE(bladerf_set_tuning_mode(dev, mode) == 0);
            REQUIRE(bladerf_set_tuning_mode(dev, other) == BLADERF_ERR_INVAL);
            bd->rfic = NULL;
            REQUIRE(bladerf_set_tuning_mode(dev, mode) != 0);
            bd->rfic               = owner;
            bd->tuning_modes_state = TUNING_MODES_UNKNOWN;
            REQUIRE(bladerf_set_tuning_mode(dev, mode) != 0);
            bd->tuning_modes_state = TUNING_MODES_VALID;
            bd->state              = STATE_FPGA_LOADED;
            REQUIRE(bladerf_set_tuning_mode(dev, mode) != 0);
            bd->state        = STATE_INITIALIZED;
            dev->invalidated = true;
            REQUIRE(bladerf_set_tuning_mode(dev, mode) != 0);
            dev->invalidated = false;
            *state           = BLADERF_RFIC_INIT_STATE_STANDBY;
            REQUIRE(bladerf_set_tuning_mode(dev, mode) != 0);
            *state = BLADERF_RFIC_INIT_STATE_OFF;
            REQUIRE(bladerf_set_tuning_mode(dev, mode) != 0);
            *state = BLADERF_RFIC_INIT_STATE_ON;
            if (!host) {
                fpga_present = false;
                REQUIRE(bladerf_set_tuning_mode(dev, mode) != 0);
                fpga_present     = true;
                fpga_state_error = BLADERF_ERR_IO;
                REQUIRE(bladerf_set_tuning_mode(dev, mode) == BLADERF_ERR_IO);
                fpga_state_error = 0;
            }
            REQUIRE(controller_writes == writes && bd->rfic == owner);
            REQUIRE(bd->tuning_mode == mode &&
                    bd->module_format[dir] == BLADERF_FORMAT_SC16_Q11);
            bd->module_format[dir] = (bladerf_format)-1;
        }
    }

    fpga_state      = BLADERF_RFIC_INIT_STATE_STANDBY;
    fpga_init_error = BLADERF_ERR_TIMEOUT;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_FPGA) ==
            BLADERF_ERR_TIMEOUT);
    REQUIRE(fpga_state == BLADERF_RFIC_INIT_STATE_ON);
    bd->module_format[BLADERF_TX] = BLADERF_FORMAT_SC16_Q11;
    unsigned int writes           = controller_writes;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_FPGA) != 0);
    REQUIRE(controller_writes == writes);
    bd->module_format[BLADERF_TX] = (bladerf_format)-1;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_FPGA) ==
            BLADERF_ERR_TIMEOUT);
    fpga_init_error = 0;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_FPGA) == 0);
    bd->module_format[BLADERF_TX] = BLADERF_FORMAT_SC16_Q11;
    writes                        = controller_writes;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_FPGA) == 0);
    REQUIRE(controller_writes == writes);
    bd->module_format[BLADERF_TX] = (bladerf_format)-1;
    deinit_error                  = BLADERF_ERR_IO;
    REQUIRE(bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_HOST) ==
            BLADERF_ERR_IO);
    REQUIRE(fpga_state == BLADERF_RFIC_INIT_STATE_ON);
    bladerf_tuning_mode active = BLADERF_TUNING_MODE_INVALID;
    REQUIRE(bladerf_get_tuning_mode(dev, &active) == 0 &&
            active == BLADERF_TUNING_MODE_FPGA);
    writes = controller_writes;
    REQUIRE(bladerf_set_tuning_mode(dev, active) == 0);
    bd->module_format[BLADERF_RX] = BLADERF_FORMAT_SC16_Q11;
    REQUIRE(bladerf_set_tuning_mode(dev, active) == 0);
    fpga_state = BLADERF_RFIC_INIT_STATE_OFF;
    REQUIRE(bladerf_set_tuning_mode(dev, active) != 0);
    REQUIRE(controller_writes == writes);
}

static void test_wire(struct bladerf *dev)
{
    struct bladerf2_board_data *bd = dev->board_data;
    const int errors[] = { LIBUSB_ERROR_TIMEOUT, LIBUSB_ERROR_NO_DEVICE,
        LIBUSB_ERROR_IO, LIBUSB_ERROR_OVERFLOW, LIBUSB_ERROR_NOT_SUPPORTED,
        LIBUSB_ERROR_INTERRUPTED, LIBUSB_ERROR_ACCESS, LIBUSB_ERROR_PIPE };
    const struct { int offset, error; } bad_bytes[] = {
        {0, BLADERF_ERR_UNEXPECTED}, {1, BLADERF_ERR_UNEXPECTED},
        {2, BLADERF_ERR_IO},         {3, BLADERF_ERR_IO},
        {4, BLADERF_ERR_UNEXPECTED}, {5, BLADERF_ERR_UNEXPECTED},
        {14, BLADERF_ERR_IO},        {15, BLADERF_ERR_IO},
    };
    const struct backend_fns *backends[] = { &backend_fns_usb_legacy, &backend_fns_usb };
    size_t i, b, ep;
    uint32_t modes;
    int status;
    for (b = 0; b < sizeof(backends) / sizeof(backends[0]); ++b) {
        dev->backend = backends[b];
        reply_mask = 0x81234502;
        REQUIRE(dev->backend->get_tuning_modes(dev, &modes) == 0);
        REQUIRE(modes == reply_mask);
        REQUIRE(bladerf2_get_tuning_modes(dev) == 0);
        REQUIRE(bd->tuning_modes_state == TUNING_MODES_VALID && bd->tuning_modes == reply_mask);

        for (ep = 0; ep < 2; ++ep) {
            error_endpoint = ep ? PERIPHERAL_EP_IN : PERIPHERAL_EP_OUT;
            for (transfer_length = 0; transfer_length <= 17; ++transfer_length) {
                if (transfer_length == 16) continue;
                REQUIRE(bladerf2_get_tuning_modes(dev) == BLADERF_ERR_IO);
                REQUIRE(bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
            }
            transfer_length = 16;
            for (i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
                transfer_result = errors[i];
                status = bladerf2_get_tuning_modes(dev);
                REQUIRE(status < 0 && status != BLADERF_ERR_UNSUPPORTED);
                if (errors[i] == LIBUSB_ERROR_TIMEOUT) REQUIRE(status == BLADERF_ERR_TIMEOUT);
                if (errors[i] == LIBUSB_ERROR_NO_DEVICE) REQUIRE(status == BLADERF_ERR_NODEV);
                REQUIRE(bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
            }
            transfer_result = 0;
        }
        for (i = 0; i < sizeof(bad_bytes) / sizeof(bad_bytes[0]); ++i) {
            corrupt_byte = bad_bytes[i].offset;
            REQUIRE(bladerf2_get_tuning_modes(dev) == bad_bytes[i].error);
            REQUIRE(bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
        }
        corrupt_byte = -1;
        /* Reserved data bits do not change the supported tuning modes. */
        reply_mask = UINT64_C(0x8000000000000002);
        REQUIRE(bladerf2_get_tuning_modes(dev) == 0);
        REQUIRE(bd->tuning_modes == BLADE_TUNING_MODE_FPGA);
        reply_mask = 0;
        REQUIRE(bladerf2_get_tuning_modes(dev) == 0);
        REQUIRE(bd->tuning_modes_state == TUNING_MODES_VALID);
        REQUIRE(bd->tuning_modes == 0);
        REQUIRE(!bladerf2_tuning_mode_supported(dev, BLADERF_TUNING_MODE_HOST));
        REQUIRE(!bladerf2_tuning_mode_supported(dev, BLADERF_TUNING_MODE_FPGA));
        reply_success = false;
        REQUIRE(bladerf2_get_tuning_modes(dev) == 0);
        REQUIRE(bd->tuning_modes_state == TUNING_MODES_LEGACY);
        corrupt_byte = 1;
        REQUIRE(bladerf2_get_tuning_modes(dev) == BLADERF_ERR_UNEXPECTED);
        corrupt_byte = -1;
        reply_mask = UINT64_C(0x8000000000000000);
        REQUIRE(bladerf2_get_tuning_modes(dev) == BLADERF_ERR_FPGA_OP);
        REQUIRE(bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
        reply_success = true;
    }
    puts("PASS: exact NIOS request, both USB tables, transfer lengths/errors, reply identity, plain mask and legacy rejection");
}

static void test_advertised(struct bladerf *dev)
{
    struct bladerf2_board_data *bd = dev->board_data;
    const uint32_t masks[] = {0, 1, 2, 3, 0x80000002, 0x80000000};
    const char *envs[] = {NULL, "host", "fpga", "invalid", "FPGA"};
    size_t i, j;
    bladerf_tuning_mode mode, requested;
    int status, bit;
    transfer_result = 0;
    for (i = 0; i < sizeof(masks) / sizeof(masks[0]); ++i) {
        reply_mask = masks[i];
        REQUIRE(bladerf2_get_tuning_modes(dev) == 0);
        for (j = 0; j < sizeof(envs) / sizeof(envs[0]); ++j) {
            reset_controllers();
            if (envs[j]) setenv("BLADERF_DEFAULT_TUNING_MODE", envs[j], 1);
            else unsetenv("BLADERF_DEFAULT_TUNING_MODE");
            mode = BLADERF_TUNING_MODE_INVALID;
            status = default_tuning_mode(dev, &mode);
            bit = (masks[i] & 1) ? 1 : 2;
            if (j == 1) bit = 1;
            if (j == 2 || j == 4) bit = 2;
            if (!(masks[i] & bit)) {
                REQUIRE(status == BLADERF_ERR_UNSUPPORTED);
            } else {
                REQUIRE(status == 0);
                REQUIRE(mode == (bit == 1 ? BLADERF_TUNING_MODE_HOST : BLADERF_TUNING_MODE_FPGA));
            }
            REQUIRE(host_calls == 0 && fpga_calls == 0);
        }
        for (bit = 1; bit <= 2; ++bit) {
            reset_controllers();
            requested = bit == 1 ? BLADERF_TUNING_MODE_HOST : BLADERF_TUNING_MODE_FPGA;
            bd->tuning_mode = BLADERF_TUNING_MODE_INVALID;
            bd->rfic = NULL;
            status = dev->board->set_tuning_mode(dev, requested);
            if (!(masks[i] & bit)) {
                REQUIRE(status == BLADERF_ERR_UNSUPPORTED);
                REQUIRE(host_calls == 0 && fpga_calls == 0);
                REQUIRE(bd->rfic == NULL && bd->tuning_mode == BLADERF_TUNING_MODE_INVALID);
            } else {
                REQUIRE(status == 0 && bd->tuning_mode == requested);
                if (!(masks[i] & 1)) REQUIRE(host_calls == 0);
                if (!(masks[i] & 2)) REQUIRE(fpga_calls == 0);
                if ((masks[i] & 3) == 3) {
                    REQUIRE(host_calls > 0 && fpga_calls > 0);
                    REQUIRE((bit == 1 ? fpga_state : host_state) == BLADERF_RFIC_INIT_STATE_OFF);
                }
            }
        }
    }
    unsetenv("BLADERF_DEFAULT_TUNING_MODE");
    puts("PASS: all masks, reserved bits, overrides, explicit selection, controller handoff");
}

static void test_readiness_and_legacy(struct bladerf *dev)
{
    struct bladerf2_board_data *bd = dev->board_data;
    bladerf_tuning_mode mode;
    reply_mask = 2;
    transfer_result = 0;
    REQUIRE(bladerf2_get_tuning_modes(dev) == 0);
    reset_controllers();
    fpga_present = false;
    REQUIRE(default_tuning_mode(dev, &mode) == 0 && mode == BLADERF_TUNING_MODE_FPGA);
    REQUIRE(dev->board->set_tuning_mode(dev, mode) == BLADERF_ERR_UNSUPPORTED);
    REQUIRE(host_calls == 0);
    fpga_present = true;
    bd->capabilities = 0;
    REQUIRE(dev->board->set_tuning_mode(dev, mode) == BLADERF_ERR_UNSUPPORTED);
    REQUIRE(host_calls == 0);
    bd->capabilities = BLADERF_CAP_FPGA_TUNING;
    fpga_state = BLADERF_RFIC_INIT_STATE_OFF;
    fpga_init_error = BLADERF_ERR_TIMEOUT;
    REQUIRE(dev->board->set_tuning_mode(dev, mode) == BLADERF_ERR_TIMEOUT);
    REQUIRE(host_calls == 0);
    REQUIRE(dev->board->set_tuning_mode(dev, BLADERF_TUNING_MODE_HOST) == BLADERF_ERR_UNSUPPORTED);
    REQUIRE(host_calls == 0);
    REQUIRE(dev->board->set_tuning_mode(dev, BLADERF_TUNING_MODE_INVALID) == BLADERF_ERR_INVAL);

    reply_success = false;
    reply_mask = 0;
    REQUIRE(bladerf2_get_tuning_modes(dev) == 0);
    reset_controllers();
    REQUIRE(default_tuning_mode(dev, &mode) == 0 && mode == BLADERF_TUNING_MODE_HOST);
    REQUIRE(dev->board->set_tuning_mode(dev, mode) == 0);
    setenv("BLADERF_DEFAULT_TUNING_MODE", "fpga", 1);
    REQUIRE(default_tuning_mode(dev, &mode) == 0 && mode == BLADERF_TUNING_MODE_FPGA);
    REQUIRE(dev->board->set_tuning_mode(dev, mode) == 0);
    fpga_present = false;
    REQUIRE(default_tuning_mode(dev, &mode) == 0 && mode == BLADERF_TUNING_MODE_HOST);
    fpga_present = true;
    bd->capabilities = 0;
    REQUIRE(default_tuning_mode(dev, &mode) == 0 && mode == BLADERF_TUNING_MODE_HOST);
    unsetenv("BLADERF_DEFAULT_TUNING_MODE");
    puts("PASS: readiness failures never use forbidden host control; legacy defaults and overrides preserved");
}

static int fake_load_fpga(struct bladerf *dev, const uint8_t *buf, size_t length)
{
    struct bladerf2_board_data *bd = dev->board_data;
    (void)buf; (void)length;
    REQUIRE(bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
    REQUIRE(bd->state == STATE_FIRMWARE_LOADED);
    REQUIRE(bd->rfic == NULL);
    REQUIRE(bd->tuning_mode == BLADERF_TUNING_MODE_INVALID);
    if (reload_cleanup_expected) {
        REQUIRE(host_calls + fpga_calls == 1);
        REQUIRE(host_state == BLADERF_RFIC_INIT_STATE_OFF ||
                fpga_state == BLADERF_RFIC_INIT_STATE_OFF);
    }
    load_phase = 1;
    return load_error;
}

static int config_notice[2], config_status;
static pthread_t config_thread;

static void *configure_during_reload(void *arg)
{
    struct bladerf *dev = arg;
    int lock            = pthread_mutex_trylock(&dev->lock);
    if (lock == EBUSY) {
        REQUIRE(write(config_notice[1], "b", 1) == 1);
    } else {
        REQUIRE(lock == 0);
        MUTEX_UNLOCK(&dev->lock);
    }
    config_status = bladerf_sync_config(
        dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11, 4, 4096, 2, 1000);
    if (lock == 0) {
        REQUIRE(write(config_notice[1], "d", 1) == 1);
    }
    return NULL;
}

static int pause_outgoing_controller(struct bladerf *dev)
{
    struct pollfd notice = { .fd = config_notice[0], .events = POLLIN };
    REQUIRE(pthread_create(&config_thread, NULL, configure_during_reload,
                           dev) == 0);
    REQUIRE(poll(&notice, 1, 5000) == 1);
    return 0;
}

static int read_zero(struct bladerf *dev, uint32_t *value)
{
    *value = 0;
    return 0;
}

static int accept_format(struct bladerf *dev, uint32_t value)
{
    return 0;
}

static int stream_init_error;

static int init_idle_stream(struct bladerf_stream *stream, size_t transfers)
{
    return stream_init_error;
}

static void deinit_idle_stream(struct bladerf_stream *stream) {}

static int stop_idle_stream(struct bladerf_stream *stream,
                            void *buffer,
                            size_t *length,
                            unsigned int timeout,
                            bool nonblock)
{
    REQUIRE(buffer == BLADERF_STREAM_SHUTDOWN);
    return 0;
}

static void test_reload_stream_config(struct bladerf *dev)
{
    const struct controller_fns rfic = { .deinitialize =
                                             pause_outgoing_controller };
    const struct backend_fns backend = {
        .load_fpga            = fake_load_fpga,
        .config_gpio_read     = read_zero,
        .config_gpio_write    = accept_format,
        .rffe_control_read    = read_zero,
        .init_stream          = init_idle_stream,
        .deinit_stream        = deinit_idle_stream,
        .submit_stream_buffer = stop_idle_stream,
    };
    struct bladerf2_board_data *bd = dev->board_data;
    char image[]                   = "/tmp/bladerf-test-reload-XXXXXX";
    size_t length;
    bd->state     = STATE_INITIALIZED;
    bd->fpga_size = BLADERF_FPGA_A9;
    bd->rfic      = &rfic;
    bd->msg_size  = USB_MSG_SIZE_SS;
    dev->backend  = &backend;
    REQUIRE(dev->board->get_fpga_bytes(dev, &length) == 0);
    const int fd = mkstemp(image);
    REQUIRE(fd >= 0 && ftruncate(fd, length) == 0 && close(fd) == 0);
    REQUIRE(pipe(config_notice) == 0);
    MUTEX_INIT(&bd->sync_admission[BLADERF_RX]);
    load_error = BLADERF_ERR_TIMEOUT;
    REQUIRE(bladerf_load_fpga(dev, image) == load_error && load_phase == 1);
    REQUIRE(pthread_join(config_thread, NULL) == 0);
    sync_deinit(&bd->sync[BLADERF_RX]);
    MUTEX_DESTROY(&bd->sync_admission[BLADERF_RX]);
    REQUIRE(unlink(image) == 0);
    REQUIRE(close(config_notice[0]) == 0 && close(config_notice[1]) == 0);
    printf("Programming callback reached, concurrent sync configuration "
           "returned %d\n",
           config_status);
    REQUIRE(config_status == BLADERF_ERR_NOT_INIT);
}

static int fake_fpga_version(struct bladerf *dev, struct bladerf_version *version)
{
    (void)dev;
    REQUIRE(load_phase == 1);
    load_phase = 2;
    version->major = 0; version->minor = 16; version->patch = 0;
    version->describe = "test";
    return 0;
}

static int fake_set_protocol(struct bladerf *dev, backend_fpga_protocol protocol)
{
    (void)dev;
    REQUIRE(load_phase == 2 && protocol == BACKEND_FPGA_PROTOCOL_NIOSII);
    load_phase = 3;
    return 0;
}

static int stop_after_discovery(struct bladerf *dev, uint8_t addr, uint16_t data)
{
    struct bladerf2_board_data *bd = dev->board_data;
    (void)addr; (void)data;
    REQUIRE(load_phase == 3);
    REQUIRE(bd->tuning_modes_state != TUNING_MODES_UNKNOWN);
    load_phase = 4;
    /* End initialization before any RFIC calls or further peripherals. */
    return BLADERF_ERR_IO;
}

static uint32_t stream_gpio;
static unsigned int stream_gpio_writes;
static int stream_gpio_error;

static int read_stream_gpio(struct bladerf *dev, uint32_t *value)
{
    *value = stream_gpio;
    return 0;
}

static int write_stream_gpio(struct bladerf *dev, uint32_t value)
{
    ++stream_gpio_writes;
    if (stream_gpio_error != 0) {
        return stream_gpio_error;
    }
    stream_gpio = value;
    return 0;
}

static uint32_t stream_rffe;
static unsigned int rx_resumes;

static int read_stream_rffe(struct bladerf *dev, uint32_t *value)
{
    *value = stream_rffe;
    return 0;
}

static int track_rx_resume(struct bladerf *dev, bladerf_direction dir, bool enable)
{
    REQUIRE(dir == BLADERF_RX);
    rx_resumes += enable;
    return 0;
}

static int tx_completion_error;
static bool tx_stalled;
static void *tx_queued;
static unsigned int tx_completions;
static uint32_t tx_completion_gpio;
static int drain_notice[2] = { -1, -1 };
static int drain_release[2];

static int run_queued_tx(struct bladerf_stream *stream,
                         bladerf_channel_layout layout)
{
    struct bladerf_metadata meta = { 0 };
    for (unsigned int i = 0; i < 5000; ++i) {
        MUTEX_LOCK(&stream->lock);
        bool stopping = stream->state != STREAM_RUNNING;
        if (layout == BLADERF_RX_X1 && stream->format == BLADERF_FORMAT_SC16_Q11) {
            stream->error_code = BLADERF_ERR_TIMEOUT;
        }
        if (tx_queued && stream->drain_on_shutdown &&
            stream->transfer_timeout != 0 && !tx_stalled) {
            if (drain_notice[1] >= 0) {
                struct pollfd release = { drain_release[0], POLLIN, 0 };
                char byte;
                REQUIRE(write(drain_notice[1], "D", 1) == 1);
                MUTEX_UNLOCK(&stream->lock);
                REQUIRE(poll(&release, 1, 3000) == 1);
                REQUIRE(read(release.fd, &byte, 1) == 1);
                MUTEX_LOCK(&stream->lock);
            }
            ++tx_completions;
            tx_completion_gpio = stream_gpio;
            stream->error_code = tx_completion_error;
            void *next         = BLADERF_STREAM_NO_DATA;
            if (!stopping && !stream->error_code) {
                /* Verify the queued buffers completed in submission order. */
                REQUIRE(tx_queued == stream->buffers[(tx_completions - 1) %
                                                     stream->num_buffers]);
                next =
                    stream->cb(stream->dev, stream, &meta, tx_queued,
                               stream->samples_per_buffer, stream->user_data);
            }
            tx_queued = next == BLADERF_STREAM_NO_DATA ? NULL : next;
        }
        if (stopping || stream->error_code) {
            tx_queued     = NULL;
            stream->state = STREAM_DONE;
            MUTEX_UNLOCK(&stream->lock);
            return 0;
        }
        MUTEX_UNLOCK(&stream->lock);
        usleep(1000);
    }
    REQUIRE(false);
    return BLADERF_ERR_TIMEOUT;
}

static int submit_queued_tx(struct bladerf_stream *stream,
                            void *buffer,
                            size_t *length,
                            unsigned int timeout,
                            bool nonblock)
{
    if (buffer == BLADERF_STREAM_SHUTDOWN) {
        if (stream->state == STREAM_RUNNING) {
            stream->state = STREAM_SHUTTING_DOWN;
        }
    } else {
        REQUIRE(*length != 0 && nonblock);
        if (tx_queued) {
            return BLADERF_ERR_WOULD_BLOCK;
        }
        tx_queued = buffer;
    }
    return 0;
}

static void test_deferred_tx(struct bladerf *dev,
                             struct bladerf_sync *sync,
                             const int16_t *samples)
{
    const bladerf_format formats[] = { BLADERF_FORMAT_SC16_Q11,
                                       BLADERF_FORMAT_SC16_Q11_META };
    bool passed                    = true;
    for (size_t i = 0; i < ARRAY_SIZE(formats); ++i) {
        const bool metadata = formats[i] == BLADERF_FORMAT_SC16_Q11_META;
        struct bladerf_metadata meta = { .flags =
                                             BLADERF_META_FLAG_TX_NOW |
                                             BLADERF_META_FLAG_TX_BURST_START |
                                             BLADERF_META_FLAG_TX_BURST_END };
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, formats[i], 4, 4096, 1,
                                    1000) == 0);
        tx_completions = 0;
        for (unsigned int j = 0; j < 3; ++j) {
            REQUIRE(bladerf_sync_tx(dev, samples, metadata ? 1 : 4096,
                                    metadata ? &meta : NULL, 1000) == 0);
        }
        /* An unfinished fourth buffer stays in host memory. */
        if (!metadata) {
            REQUIRE(bladerf_sync_tx(dev, samples, 1, NULL, 1000) == 0);
        }
        REQUIRE(sync->buf_mgmt.status[0] == SYNC_BUFFER_IN_FLIGHT);
        REQUIRE(sync->buf_mgmt.status[1] == SYNC_BUFFER_FULL &&
                sync->buf_mgmt.status[2] == SYNC_BUFFER_FULL);
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, formats[i], 4, 4096, 1,
                                    1000) == 0);
        fprintf(stderr, "format %d accepted 3 completed %u\n", formats[i],
                tx_completions);
        passed &= tx_completions == 3;
    }
    for (unsigned int i = 0; i < 3; ++i) {
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, formats[0], 4, 4096, 1,
                                    1000) == 0);
        tx_stalled     = true;
        tx_completions = 0;
        REQUIRE(bladerf_sync_tx(dev, samples, 4096, NULL, 1000) == 0);
        REQUIRE(bladerf_sync_tx(dev, samples, 4096, NULL, 1000) == 0);
        if (i == 0) {
            REQUIRE(sync_deinit(sync) == 0);
        } else {
            unsigned int timeout = i == 1 ? 0 : 50;
            REQUIRE(async_set_transfer_timeout(sync->worker->stream, timeout) ==
                    0);
            int status = bladerf_sync_config(dev, BLADERF_TX_X1, formats[0], 4,
                                             4096, 1, 1000);
            passed &= status == (timeout ? BLADERF_ERR_TIMEOUT : 0);
        }
        REQUIRE(tx_completions == 0);
        tx_stalled = false;
    }
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, formats[0], 4, 4096, 1,
                                1000) == 0);
    REQUIRE(passed);
}

static uint64_t device_tx_timestamp;
static int timestamp_error;
static int rate_error;

static int read_stream_rate(struct bladerf *dev,
                        bladerf_channel ch,
                        bladerf_sample_rate *rate)
{
    REQUIRE(ch == BLADERF_CHANNEL_TX(0) || ch == BLADERF_CHANNEL_RX(0));
    *rate = 2000000;
    return rate_error;
}

static int read_tx_timestamp(struct bladerf *dev,
                             bladerf_direction dir,
                             uint64_t *timestamp)
{
    REQUIRE(dir == BLADERF_TX);
    *timestamp = device_tx_timestamp;
    return timestamp_error;
}

static void test_scheduled_tx(struct bladerf *dev,
                              struct bladerf_sync *sync,
                              const int16_t *samples)
{
    enum {
        future,
        near_future,
        started,
        immediate,
        ended,
        earlier_burst,
        change_format,
        clock_error,
        rate_unavailable,
        usb_timeout,
        usb_error,
        delivered
    };
    const bladerf_format format = BLADERF_FORMAT_SC16_Q11_META;
    bool passed                 = true;
    struct board_fns board           = *dev->board;
    const struct board_fns *original = dev->board;
    board.get_sample_rate            = read_stream_rate;
    dev->board                       = &board;
    for (unsigned int mode = future; mode <= delivered; ++mode) {
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 4096, 1,
                                    1000) == 0);
        REQUIRE(async_set_transfer_timeout(sync->worker->stream, 60) == 0);
        struct bladerf_metadata meta = { .timestamp = 1000000,
                                         .flags =
                                             BLADERF_META_FLAG_TX_BURST_START };
        if (mode == earlier_burst) {
            struct bladerf_metadata prior = {
                .timestamp = 900000,
                .flags     = BLADERF_META_FLAG_TX_BURST_START |
                             BLADERF_META_FLAG_TX_BURST_END
            };
            REQUIRE(bladerf_sync_tx(dev, samples, 1, &prior, 1000) == 0);
        }
        if (mode == ended) {
            meta.flags |= BLADERF_META_FLAG_TX_BURST_END;
        }
        if (mode == immediate) {
            meta.flags |= BLADERF_META_FLAG_TX_NOW;
        }
        REQUIRE(bladerf_sync_tx(dev, samples, 4096, &meta, 1000) == 0);
        device_tx_timestamp = mode == started ? meta.timestamp : 100;
        if (mode == near_future) {
            device_tx_timestamp = meta.timestamp - 10000;
        }
        tx_completions      = 0;
        tx_stalled          = mode < usb_timeout;
        timestamp_error     = mode == clock_error ? BLADERF_ERR_IO : 0;
        rate_error          = mode == rate_unavailable ? BLADERF_ERR_IO : 0;
        if (mode == usb_timeout) {
            tx_completion_error = BLADERF_ERR_TIMEOUT;
        } else if (mode == usb_error) {
            tx_completion_error = BLADERF_ERR_IO;
        }
        bladerf_format next = format;
        if (mode == change_format) {
            next = BLADERF_FORMAT_SC8_Q7_META;
        }
        const int status =
            bladerf_sync_config(dev, BLADERF_TX_X1, next, 8, 4096, 1, 1000);
        int expected = BLADERF_ERR_TIMEOUT;
        if (mode == future || mode == delivered) {
            expected = 0;
        } else if (mode == usb_error) {
            expected = BLADERF_ERR_IO;
        }
        fprintf(stderr,
                "scheduled TX mode %u status %d expected %d completed %u\n",
                mode, status, expected, tx_completions);
        passed &= status == expected && sync->initialized == (expected == 0);
        if (mode == delivered) {
            passed &= tx_completions == 1;
            meta.timestamp = 1000001;
            const int overlap = bladerf_sync_tx(dev, samples, 1, &meta, 1000);
            fprintf(stderr, "Delivered open TX overlap %d expected %d\n",
                    overlap, BLADERF_ERR_TIME_PAST);
            REQUIRE(overlap == BLADERF_ERR_TIME_PAST);
            /* Two messages reached USB. The last eight samples did not. */
            meta.timestamp = 1000000 + 2 * 2044;
            REQUIRE(bladerf_sync_tx(dev, samples, 1, &meta, 1000) == 0);
            REQUIRE(sync_deinit(sync) == 0);
        } else if (mode == future) {
            REQUIRE(tx_completions == 0);
            REQUIRE(bladerf_sync_tx(dev, samples, 1, &meta, 1000) == 0);
        }
        tx_stalled          = false;
        tx_completion_error = 0;
    }
    struct bladerf_metadata burst = {
        .timestamp = 1000000,
        .flags = BLADERF_META_FLAG_TX_BURST_START | BLADERF_META_FLAG_TX_BURST_END
    };
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 2048, 1, 1000) == 0);
    tx_completions = 0;
    REQUIRE(bladerf_sync_tx(dev, samples, 1, &burst, 1000) == 0);
    const struct {
        bladerf_channel_layout layout;
        bladerf_format format;
    } replacements[] = {
        { BLADERF_TX_X1, BLADERF_FORMAT_SC16_Q11_META },
        { BLADERF_TX_X2, BLADERF_FORMAT_SC16_Q11_META },
        { BLADERF_TX_X1, BLADERF_FORMAT_SC8_Q7_META },
        { BLADERF_TX_X2, BLADERF_FORMAT_SC8_Q7_META },
        { BLADERF_TX_X1, BLADERF_FORMAT_PACKET_META },
    };
    for (size_t i = 0; i < ARRAY_SIZE(replacements); ++i) {
        REQUIRE(bladerf_sync_config(dev, replacements[i].layout,
                                    replacements[i].format, 8, 4096, 1,
                                    1000) == 0);
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 2048, 1,
                                    1000) == 0);
        REQUIRE(tx_completions == 1);
        burst.flags = BLADERF_META_FLAG_TX_BURST_START;
        burst.timestamp = 1000001;
        const int overlap = bladerf_sync_tx(dev, samples, 1, &burst, 1000);
        fprintf(stderr, "TX replacement %zu overlap %d expected %d\n",
                i, overlap, BLADERF_ERR_TIME_PAST);
        REQUIRE(overlap == BLADERF_ERR_TIME_PAST);
    }
    stream_init_error = BLADERF_ERR_MEM;
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 2048, 1,
                                1000) == BLADERF_ERR_MEM);
    stream_init_error = 0;
    REQUIRE(!sync->initialized);
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 2048, 1,
                                1000) == 0);
    const int retry = bladerf_sync_tx(dev, samples, 1, &burst, 1000);
    fprintf(stderr, "TX retry overlap %d expected %d\n", retry,
            BLADERF_ERR_TIME_PAST);
    REQUIRE(retry == BLADERF_ERR_TIME_PAST);
    burst.timestamp = 1000000 + 2044;
    REQUIRE(bladerf_sync_tx(dev, samples, 1, &burst, 1000) == 0);

    device_tx_timestamp = 2000000;
    stream_init_error = BLADERF_ERR_MEM;
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 2048, 1,
                                1000) == BLADERF_ERR_MEM);
    stream_init_error = 0;
    REQUIRE(!sync->initialized);
    stream_gpio_error = BLADERF_ERR_IO;
    REQUIRE(perform_format_config(dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11,
                                  NULL) == BLADERF_ERR_IO);
    REQUIRE(stream_gpio & BLADERF_GPIO_TIMESTAMP);
    REQUIRE(sync->meta.last_burst_end == 1000000 + 2044);
    stream_gpio_error = 0;
    REQUIRE(perform_format_config(dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11,
                                  NULL) == 0);
    REQUIRE(!(stream_gpio & BLADERF_GPIO_TIMESTAMP));
    device_tx_timestamp = 100;
    REQUIRE(perform_format_config(dev, BLADERF_RX_X1, format, NULL) == 0);
    REQUIRE(stream_gpio & BLADERF_GPIO_TIMESTAMP);
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 2048, 1,
                                1000) == 0);
    burst.timestamp = 500000;
    const int restart = bladerf_sync_tx(dev, samples, 1, &burst, 1000);
    fprintf(stderr, "TX after RX clock reset %d expected 0\n", restart);
    REQUIRE(perform_format_deconfig(dev, BLADERF_RX) == 0);
    passed &= restart == 0;

    REQUIRE(sync_deinit(sync) == 0);
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 2048, 1, 1000) == 0);
    tx_completions = 0;
    burst.timestamp = 100;
    burst.flags |= BLADERF_META_FLAG_TX_BURST_END;
    REQUIRE(bladerf_sync_tx(dev, samples, 1, &burst, 1000) == 0);
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, BLADERF_FORMAT_SC16_Q11,
                                8, 2048, 1, 1000) == 0);
    REQUIRE(tx_completions == 1);
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, format, 8, 2048, 1, 1000) == 0);
    burst.flags = BLADERF_META_FLAG_TX_BURST_START;
    REQUIRE(bladerf_sync_tx(dev, samples, 1, &burst, 1000) == 0);
    dev->board = original;
    REQUIRE(passed);
}

struct reconfiguration_call {
    struct bladerf *dev;
    unsigned int timeout;
    int done[2];
    int status;
    long elapsed_ms;
};

static void *send_during_reconfiguration(void *arg)
{
    struct reconfiguration_call *call = arg;
    const uint32_t sample             = 0;
    struct timespec before, after;
    REQUIRE(clock_gettime(CLOCK_MONOTONIC, &before) == 0);
    call->status = bladerf_sync_tx(call->dev, &sample, 1, NULL, call->timeout);
    REQUIRE(clock_gettime(CLOCK_MONOTONIC, &after) == 0);
    call->elapsed_ms = (after.tv_sec - before.tv_sec) * 1000 +
                       (after.tv_nsec - before.tv_nsec) / 1000000;
    REQUIRE(write(call->done[1], "T", 1) == 1);
    return NULL;
}

static void *replace_tx_format(void *arg)
{
    return (void *)(intptr_t)bladerf_sync_config(
        arg, BLADERF_TX_X1, BLADERF_FORMAT_SC8_Q7, 4, 4096, 1, 1000);
}

static void await_admission(struct bladerf_sync *sync, unsigned int *counter);

static void test_reconfiguration_deadline(struct bladerf *dev,
                                          struct bladerf_sync *sync,
                                          const int16_t *samples)
{
    bool passed = true;
    REQUIRE(pipe(drain_notice) == 0 && pipe(drain_release) == 0);
    for (unsigned int parked = 0; parked < 2; ++parked) {
        struct reconfiguration_call finite   = { .dev = dev, .timeout = 80 };
        struct reconfiguration_call infinite = { .dev = dev };
        struct pollfd draining               = { drain_notice[0], POLLIN, 0 };
        pthread_t config, short_call, zero_timeout;
        void *result;
        char byte;
        REQUIRE(pipe(finite.done) == 0 && pipe(infinite.done) == 0);
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, BLADERF_FORMAT_SC16_Q11,
                                    4, 4096, 1, 5000) == 0);
        REQUIRE(bladerf_sync_tx(dev, samples, 4096, NULL, 1000) == 0);
        tx_completions          = 0;
        const uint32_t old_gpio = stream_gpio;
        if (parked) {
            /* Reserve admission as a rate setter does before dropping
             * dev->lock. */
            MUTEX_LOCK(sync->admission);
            ++sync->rate_controls;
            MUTEX_UNLOCK(sync->admission);
            REQUIRE(pthread_create(&short_call, NULL,
                                   send_during_reconfiguration, &finite) == 0);
            await_admission(sync, &sync->waiting_calls);
        }
        REQUIRE(pthread_create(&config, NULL, replace_tx_format, dev) == 0);
        REQUIRE(poll(&draining, 1, 2000) == 1);
        REQUIRE(read(draining.fd, &byte, 1) == 1);
        if (!parked) {
            REQUIRE(pthread_create(&short_call, NULL,
                                   send_during_reconfiguration, &finite) == 0);
        }
        REQUIRE(pthread_create(&zero_timeout, NULL, send_during_reconfiguration,
                               &infinite) == 0);
        struct pollfd done = { finite.done[0], POLLIN, 0 };
        int short_finished = poll(&done, 1, 450);
        REQUIRE(short_finished >= 0);
        done.fd               = infinite.done[0];
        int infinite_finished = poll(&done, 1, 50);
        REQUIRE(infinite_finished >= 0);
        REQUIRE(write(drain_release[1], "R", 1) == 1);
        REQUIRE(pthread_join(config, &result) == 0 && (intptr_t)result == 0);
        if (parked) {
            MUTEX_LOCK(sync->admission);
            --sync->rate_controls;
            COND_BROADCAST(&sync->drained);
            MUTEX_UNLOCK(sync->admission);
        }
        REQUIRE(pthread_join(short_call, NULL) == 0);
        REQUIRE(pthread_join(zero_timeout, NULL) == 0);
        printf("parked=%u finite=%d elapsed=%ldms before_completion=%d "
               "infinite=%d before_completion=%d completed=%u\n",
               parked, finite.status, finite.elapsed_ms, short_finished,
               infinite.status, infinite_finished, tx_completions);
        passed &= short_finished && finite.status == BLADERF_ERR_TIMEOUT &&
                  !infinite_finished && infinite.status == BLADERF_ERR_INVAL &&
                  tx_completions == 1 && tx_completion_gpio == old_gpio;
        REQUIRE(close(finite.done[0]) == 0 && close(finite.done[1]) == 0);
        REQUIRE(close(infinite.done[0]) == 0 && close(infinite.done[1]) == 0);
    }
    REQUIRE(close(drain_notice[0]) == 0 && close(drain_notice[1]) == 0);
    drain_notice[1] = -1;
    REQUIRE(close(drain_release[0]) == 0 && close(drain_release[1]) == 0);
    REQUIRE(passed);
}

static void test_format_order(struct bladerf *dev, const char *mode)
{
    struct bladerf2_board_data *bd = dev->board_data;
    const bool rx                  = strcmp(mode, "--rx-format-order") == 0;
    const bladerf_direction dir    = rx ? BLADERF_RX : BLADERF_TX;
    struct bladerf_sync *sync      = &bd->sync[dir];
    struct backend_fns backend     = backend_fns_usb;
    const bladerf_format formats[] = { BLADERF_FORMAT_SC16_Q11,
                                       BLADERF_FORMAT_SC8_Q7,
                                       BLADERF_FORMAT_SC16_Q11_META,
                                       BLADERF_FORMAT_SC8_Q7_META };
    const int16_t samples[8192]    = { 0 };
    bool passed                    = true;
    backend.config_gpio_read       = read_stream_gpio;
    backend.config_gpio_write      = write_stream_gpio;
    backend.rffe_control_read      = read_stream_rffe;
    backend.get_timestamp          = read_tx_timestamp;
    backend.init_stream            = init_idle_stream;
    backend.deinit_stream          = deinit_idle_stream;
    backend.stream                 = run_queued_tx;
    backend.submit_stream_buffer   = submit_queued_tx;
    dev->backend                   = &backend;
    bd->state                      = STATE_INITIALIZED;
    bd->capabilities |= BLADERF_CAP_FPGA_8BIT_SAMPLES;
    bd->rfic        = &rfic_fpga_control;
    bd->msg_size    = USB_MSG_SIZE_SS;
    sync->admission = &bd->sync_admission[dir];
    MUTEX_INIT(sync->admission);
    COND_INIT(&sync->drained);
    if (rx) {
        struct board_fns board = *dev->board;
        const bladerf_channel_layout layouts[] = { BLADERF_RX_X1,
                                                   BLADERF_RX_X2 };
        board.get_sample_rate = read_stream_rate;
        dev->board            = &board;
        backend.enable_module = track_rx_resume;
        int16_t sample[2];
        REQUIRE(bladerf_sync_config(dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11,
                                    8, 4096, 1, 1000) == 0);
        REQUIRE(bladerf_sync_rx(dev, sample, 1, NULL, 1000) ==
                BLADERF_ERR_TIMEOUT);
        REQUIRE(sync_worker_wait_for_state(sync->worker, SYNC_WORKER_STATE_IDLE,
                                           1000) == 0);
        for (unsigned int mask = 1; mask <= 3; ++mask) {
            stream_rffe = 1u << _get_rffe_control_bit_for_dir(BLADERF_RX);
            for (unsigned int i = 0; i < 2; ++i) {
                if (mask & (1u << i)) {
                    const bladerf_channel ch = BLADERF_CHANNEL_RX(i);
                    stream_rffe |= 1u << _get_rffe_control_bit_for_ch(ch);
                }
            }
            for (size_t i = 0; i < ARRAY_SIZE(layouts); ++i) {
                const bool match = (mask == 3) == (layouts[i] == BLADERF_RX_X2);
                rx_resumes = stream_gpio = 0;
                REQUIRE(bladerf_sync_config(dev, layouts[i],
                                            BLADERF_FORMAT_SC16_Q11_META, 8,
                                            4096, 1, 1000) == 0);
                const bool running = sync_worker_get_state(sync->worker, NULL) ==
                                     SYNC_WORKER_STATE_RUNNING;
                fprintf(stderr, "RX mask=%u layout=%d resumed=%u expected=%d\n",
                        mask, layouts[i], rx_resumes, match);
                passed &= running == match && rx_resumes == match &&
                          bd->backend_pending[dir] == !match;
                REQUIRE(sync_deinit(sync) == 0);
            }
        }
        dev->board = &bladerf2_board_fns;
        goto out;
    }
    if (strcmp(mode, "--tx-scheduled") == 0) {
        bd->capabilities |= BLADERF_CAP_FW_SHORT_PACKET |
                            BLADERF_CAP_FPGA_PACKET_META;
        test_scheduled_tx(dev, sync, samples);
        goto out;
    }
    if (strcmp(mode, "--reconfiguration-deadline") == 0) {
        test_reconfiguration_deadline(dev, sync, samples);
        goto out;
    }
    if (strcmp(mode, "--tx-deferred") == 0) {
        test_deferred_tx(dev, sync, samples);
        goto out;
    }
    for (size_t i = 0; i < ARRAY_SIZE(formats); ++i) {
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, BLADERF_FORMAT_SC16_Q11,
                                    4, 4096, 2, 1000) == 0);
        REQUIRE(bladerf_sync_tx(dev, samples, 4096, NULL, 1000) == 0);
        REQUIRE(tx_queued);
        const uint32_t old_gpio    = stream_gpio;
        struct sync_worker *worker = sync->worker;
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, formats[i], 4, 4096, 4,
                                    1000) == BLADERF_ERR_INVAL);
        bd->module_format[BLADERF_RX] = BLADERF_FORMAT_SC16_Q11_META;
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, BLADERF_FORMAT_SC8_Q7,
                                    4, 4096, 2, 1000) == BLADERF_ERR_INVAL);
        bd->module_format[BLADERF_RX] = (bladerf_format)-1;
        REQUIRE(tx_queued && sync->worker == worker && stream_gpio == old_gpio);
        tx_completions      = 0;
        tx_completion_error = 0;
        if (i == 3) {
            tx_completion_error = BLADERF_ERR_TIMEOUT;
        }
        int status = bladerf_sync_config(dev, BLADERF_TX_X1, formats[i], 4,
                                         4096, 2, 1000);
        fprintf(stderr,
                "format %d old=0x%x completion=0x%x final=0x%x status=%d\n",
                formats[i], old_gpio, tx_completion_gpio, stream_gpio, status);
        passed &=
            !tx_queued && tx_completions == 1 && old_gpio == tx_completion_gpio;
        if (tx_completion_error == 0) {
            passed &=
                status == 0 && bd->module_format[BLADERF_TX] == formats[i];
        } else {
            passed &= status == tx_completion_error && !sync->initialized &&
                      stream_gpio == old_gpio &&
                      bd->module_format[BLADERF_TX] == (bladerf_format)-1;
        }
        REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, formats[i], 4, 4096, 2,
                                    1000) == 0);
    }
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, BLADERF_FORMAT_SC16_Q11, 4,
                                4096, 2, 1000) == 0);
    REQUIRE(bladerf_sync_tx(dev, samples, 4096, NULL, 1000) == 0 && tx_queued);
    struct bladerf_stream *stream = sync->worker->stream;
    MUTEX_LOCK(&stream->lock);
    stream->error_code = BLADERF_ERR_TIMEOUT;
    tx_queued          = NULL;
    MUTEX_UNLOCK(&stream->lock);
    REQUIRE(sync_worker_wait_for_state(sync->worker, SYNC_WORKER_STATE_IDLE,
                                       1000) == 0);
    REQUIRE(bladerf_sync_config(dev, BLADERF_TX_X1, BLADERF_FORMAT_SC16_Q11, 4,
                                4096, 2, 1000) == 0);
out:
    sync_deinit(sync);
    COND_DESTROY(&sync->drained);
    MUTEX_DESTROY(sync->admission);
    REQUIRE(passed);
}

struct admission_probe {
    struct bladerf *dev;
    bladerf_direction dir;
    bladerf_sample_rate requested;
    int release[2];
};

static void *hold_stream_lock(void *argument)
{
    struct admission_probe *probe = argument;
    struct bladerf_sync *sync = &probe->dev->rate_streams[probe->dir];
    char byte;
    MUTEX_LOCK(&sync->lock);
    REQUIRE(write(probe->release[1], "H", 1) == 1);
    REQUIRE(read(probe->release[1], &byte, 1) == 1);
    MUTEX_UNLOCK(&sync->lock);
    return NULL;
}

static void *zero_sample_call(void *argument)
{
    struct admission_probe *probe = argument;
    uint32_t storage[8]           = { 0 };
    int status;
    if (probe->dir == BLADERF_RX) {
        status = bladerf_sync_rx(probe->dev, storage, 0, NULL, 5000);
    } else {
        status = bladerf_sync_tx(probe->dev, storage, 0, NULL, 5000);
    }
    return (void *)(intptr_t)status;
}

static bladerf_sample_rate rfic_rate = 1920000;
static unsigned int rate_writes;

static int read_probe_clock(struct bladerf *dev, bladerf_channel ch,
                            bladerf_sample_rate *rate)
{
    *rate = rfic_rate;
    return 0;
}

static int write_probe_clock(struct bladerf *dev, bladerf_channel ch,
                             bladerf_sample_rate rate)
{
    rfic_rate = rate;
    ++rate_writes;
    return 0;
}

static int read_probe_filters(struct bladerf *dev, bladerf_channel ch,
                              bladerf_rfic_rxfir *rx, bladerf_rfic_txfir *tx)
{
    if (rx) {
        *rx = BLADERF_RFIC_RXFIR_DEC4;
    }
    if (tx) {
        *tx = BLADERF_RFIC_TXFIR_INT4;
    }
    return 0;
}

static int read_probe_filter_control(struct bladerf *dev, uint16_t address,
                                     uint64_t *value)
{
    REQUIRE(address == AD936X_REG_RX_ENABLE_FILTER_CTRL ||
            address == AD936X_REG_TX_ENABLE_FILTER_CTRL);
    /* Both channels, all half-band stages and the 4x FIR are enabled. */
    *value = UINT64_C(0xdf) << AD936X_SPI_FIRST_BYTE_SHIFT;
    return 0;
}

static void *set_probe_rate(void *argument)
{
    struct admission_probe *probe = argument;
    return (void *)(intptr_t)bladerf_set_sample_rate(probe->dev, probe->dir,
                                                     probe->requested, NULL);
}

static void await_admission(struct bladerf_sync *sync, unsigned int *counter)
{
    for (unsigned int i = 0; i < 2000; ++i) {
        MUTEX_LOCK(sync->admission);
        bool waiting = *counter != 0;
        MUTEX_UNLOCK(sync->admission);
        if (waiting) {
            return;
        }
        usleep(1000);
    }
    REQUIRE(false);
}

static void test_waiting_reconfiguration(struct bladerf *dev)
{
    struct bladerf2_board_data *bd   = dev->board_data;
    struct controller_fns controller = rfic_fpga_control;
    const struct backend_fns backend = {
        .ad9361_spi_read      = read_probe_filter_control,
        .config_gpio_read     = read_zero,
        .config_gpio_write    = accept_format,
        .read_trigger         = backend_fns_usb_legacy.read_trigger,
        .rffe_control_read    = read_zero,
        .init_stream          = init_idle_stream,
        .deinit_stream        = deinit_idle_stream,
        .submit_stream_buffer = stop_idle_stream,
    };
    reset_controllers();
    controller.get_sample_rate = read_probe_clock;
    controller.set_sample_rate = write_probe_clock;
    controller.get_filter      = read_probe_filters;
    dev->backend           = &backend;
    dev->rate_streams      = bd->sync;
    bd->state              = STATE_INITIALIZED;
    bd->tuning_mode        = BLADERF_TUNING_MODE_FPGA;
    bd->rfic               = &controller;
    bd->msg_size           = USB_MSG_SIZE_SS;
    bd->capabilities |= BLADERF_CAP_FPGA_8BIT_SAMPLES;
    enum { rate_only, rejected, same_format, changed_format };
    bool passed = true;
    for (unsigned int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
        bd->sync[dir].admission = &bd->sync_admission[dir];
        MUTEX_INIT(bd->sync[dir].admission);
        COND_INIT(&bd->sync[dir].drained);
    }
    for (unsigned int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
        struct admission_probe probe = { .dev = dev, .dir = dir };
        const bladerf_channel_layout layout =
            dir == BLADERF_RX ? BLADERF_RX_X1 : BLADERF_TX_X1;
        struct bladerf_sync *sync = &bd->sync[dir];
        REQUIRE(bladerf_sync_config(dev, layout, BLADERF_FORMAT_SC8_Q7, 4, 4096,
                                    1, 1000) == 0);
        REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, probe.release) == 0);
        for (unsigned int mode = rate_only; mode <= changed_format; ++mode) {
            pthread_t holder, active, setter, queued;
            void *result;
            char byte;
            const unsigned int writes = rate_writes;
            probe.requested = rfic_rate == 1920000 ? 2000000 : 1920000;
            REQUIRE(pthread_create(&holder, NULL, hold_stream_lock, &probe) == 0);
            REQUIRE(read(probe.release[0], &byte, 1) == 1);
            REQUIRE(pthread_create(&active, NULL, zero_sample_call, &probe) ==
                    0);
            await_admission(sync, &sync->active_calls);
            REQUIRE(pthread_create(&setter, NULL, set_probe_rate, &probe) == 0);
            await_admission(sync, &sync->rate_controls);
            REQUIRE(pthread_create(&queued, NULL, zero_sample_call, &probe) ==
                    0);
            await_admission(sync, &sync->waiting_calls);

            /* Take the device lock as sync_config does, before the setter
             * can reacquire it. The old admitted call can now finish. */
            MUTEX_LOCK(&dev->lock);
            REQUIRE(rate_writes == writes);
            REQUIRE(write(probe.release[0], "R", 1) == 1);
            REQUIRE(pthread_join(holder, NULL) == 0);
            REQUIRE(pthread_join(active, &result) == 0 &&
                    (intptr_t)result == 0);
            if (mode != rate_only) {
                bladerf_format format  = mode == changed_format
                                             ? BLADERF_FORMAT_SC16_Q11
                                             : BLADERF_FORMAT_SC8_Q7;
                unsigned int transfers = mode == rejected ? 4 : 1;
                int configured = dev->board->sync_config(dev, layout, format, 4,
                                                         4096, transfers, 1000);
                REQUIRE(configured ==
                        (mode == rejected ? BLADERF_ERR_INVAL : 0));
            }
            MUTEX_UNLOCK(&dev->lock);
            REQUIRE(pthread_join(setter, &result) == 0 &&
                    (intptr_t)result == 0);
            REQUIRE(pthread_join(queued, &result) == 0);
            REQUIRE(rate_writes == writes + 1 && rfic_rate == probe.requested);
            bladerf_sample_rate actual;
            REQUIRE(bladerf_set_sample_rate(dev, dir, probe.requested,
                                            &actual) == 0);
            REQUIRE(actual == probe.requested && rate_writes == writes + 1);
            const int expected = mode >= same_format ? BLADERF_ERR_INVAL : 0;
            printf("dir=%u mode=%u queued=%d expected=%d\n", dir, mode,
                   (int)(intptr_t)result, expected);
            passed &= (intptr_t)result == expected;
            REQUIRE(zero_sample_call(&probe) == NULL);
        }
        REQUIRE(close(probe.release[0]) == 0 && close(probe.release[1]) == 0);
        REQUIRE(sync_deinit(sync) == 0);
        REQUIRE(perform_format_deconfig(dev, dir) == 0);
    }
    for (unsigned int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
        COND_DESTROY(&bd->sync[dir].drained);
        MUTEX_DESTROY(bd->sync[dir].admission);
    }
    REQUIRE(passed);
}

static void test_rejected_sync_config(struct bladerf *dev)
{
    struct bladerf2_board_data *bd = dev->board_data;
    struct backend_fns backend = backend_fns_usb;
    const struct {
        bladerf_format format;
        unsigned int transfers;
        int error;
    } cases[] = {
        { BLADERF_FORMAT_SC16_Q11, 4, BLADERF_ERR_INVAL },
        { BLADERF_FORMAT_SC8_Q7, 2, BLADERF_ERR_UNSUPPORTED },
        { BLADERF_FORMAT_PACKET_META, 2, BLADERF_ERR_UNSUPPORTED },
    };
    size_t length;
    const uint8_t image = 0;
    backend.config_gpio_read = read_stream_gpio;
    backend.config_gpio_write = write_stream_gpio;
    backend.rffe_control_read = read_stream_rffe;
    backend.load_fpga = fake_load_fpga;
    dev->backend = &backend;
    bd->state = STATE_INITIALIZED;
    bd->rfic = &rfic_fpga_control;
    bd->tuning_mode = BLADERF_TUNING_MODE_FPGA;
    bd->tuning_modes_state = TUNING_MODES_VALID;
    bd->tuning_modes = BLADE_TUNING_MODE_HOST | BLADE_TUNING_MODE_FPGA;
    bd->msg_size = USB_MSG_SIZE_SS;
    bd->fpga_size = BLADERF_FPGA_A4;
    REQUIRE(dev->board->get_fpga_bytes(dev, &length) == 0);
    reset_controllers();
    load_error = BLADERF_ERR_IO;
    MUTEX_INIT(&dev->lock);
    for (unsigned int dir = 0; dir < 2; ++dir) {
        struct bladerf_sync *sync = &bd->sync[dir];
        bladerf_channel_layout layout = BLADERF_RX_X1;
        if (dir == BLADERF_TX) {
            layout = BLADERF_TX_X1;
        }
        MUTEX_INIT(&bd->sync_admission[dir]);
        sync->admission = &bd->sync_admission[dir];
        COND_INIT(&sync->drained);
        REQUIRE(bladerf_sync_config(dev, layout, BLADERF_FORMAT_SC16_Q11_META,
                                    4, 2048, 2, 1000) == 0);
        struct sync_worker *worker = sync->worker;
        const uint32_t gpio = stream_gpio;
        const unsigned int writes = stream_gpio_writes;
        REQUIRE(sync->initialized && worker != NULL && gpio != 0);
        for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
            REQUIRE(bladerf_sync_config(dev, layout, cases[i].format, 4, 2048,
                                        cases[i].transfers, 1000) == cases[i].error);
            REQUIRE(sync->initialized && sync->worker == worker);
            const int mode = bladerf_set_tuning_mode(dev, BLADERF_TUNING_MODE_HOST);
            const int reload = dev->board->load_fpga(dev, &image, length);
            REQUIRE(mode == BLADERF_ERR_INVAL && reload == BLADERF_ERR_INVAL);
            REQUIRE(host_calls == 0 && fpga_calls == 0 && load_phase == 0);
            REQUIRE(bd->module_format[dir] == BLADERF_FORMAT_SC16_Q11_META);
            REQUIRE(stream_gpio == gpio && stream_gpio_writes == writes);
        }
        sync_deinit(sync);
        REQUIRE(perform_format_deconfig(dev, dir) == 0);
        COND_DESTROY(&sync->drained);
        MUTEX_DESTROY(&bd->sync_admission[dir]);
    }
    MUTEX_DESTROY(&dev->lock);
    puts("PASS: rejected sync configurations preserve RX/TX workers, GPIO and reload guards");
}

static int unexpected_filter_read(struct bladerf *dev,
                                  bladerf_channel ch,
                                  bladerf_rfic_rxfir *rx,
                                  bladerf_rfic_txfir *tx)
{
    return BLADERF_ERR_UNEXPECTED;
}

static int unexpected_filter_write(struct bladerf *dev,
                                   bladerf_channel ch,
                                   bladerf_rfic_rxfir rx,
                                   bladerf_rfic_txfir tx)
{
    return BLADERF_ERR_UNEXPECTED;
}

static void test_reload(struct bladerf *dev, bool configured, bool partial)
{
    struct bladerf2_board_data *bd = dev->board_data;
    struct backend_fns backend = backend_fns_usb;
    const uint32_t masks[] = {3, 2, 1};
    const uint8_t image = 0;
    bladerf_tuning_mode mode;
    const struct controller_fns *controllers[] = {
        &rfic_host_control, &rfic_fpga_control
    };
    const bladerf_tuning_mode modes[] = {
        BLADERF_TUNING_MODE_HOST, BLADERF_TUNING_MODE_FPGA
    };
    size_t i, owner, length;

    backend.load_fpga = fake_load_fpga;
    backend.get_fpga_version = fake_fpga_version;
    backend.set_fpga_protocol = fake_set_protocol;
    backend.ina219_write = stop_after_discovery;
    dev->backend = &backend;
    bd->fpga_size = BLADERF_FPGA_A9;
    bd->fw_version.major = 2; bd->fw_version.minor = 6;
    bd->fw_version.patch = 0; bd->fw_version.describe = "test";
    REQUIRE(dev->board->get_fpga_bytes(dev, &length) == 0);
    reply_success = true;
    reload_cleanup_expected = true;
    if (configured) {
        for (unsigned int dir = 0; dir < 2; ++dir) {
            bd->module_format[dir] = BLADERF_FORMAT_SC16_Q11;
            bd->state = STATE_INITIALIZED;
            bd->rfic = &rfic_host_control;
            bd->tuning_mode = BLADERF_TUNING_MODE_HOST;
            bd->tuning_modes_state = TUNING_MODES_VALID;
            reset_controllers();
            int status = dev->board->load_fpga(dev, &image, length);
            REQUIRE(load_phase == 0 && host_calls == 0 && fpga_calls == 0);
            REQUIRE(status == BLADERF_ERR_INVAL && bd->state == STATE_INITIALIZED);
            REQUIRE(bd->rfic == &rfic_host_control);
            REQUIRE(bd->module_format[dir] == BLADERF_FORMAT_SC16_Q11);
            bd->module_format[dir] = (bladerf_format)-1;
        }
    }
    for (owner = 0; owner < 2; ++owner) {
        for (i = 0; i < sizeof(masks) / sizeof(masks[0]); ++i) {
            /* Also cover a controller selected during partial initialization. */
            bd->state = i == 2 ? STATE_FPGA_LOADED : STATE_INITIALIZED;
            bd->rfic = controllers[owner];
            bd->tuning_mode = modes[owner];
            bd->tuning_modes_state = TUNING_MODES_VALID;
            bd->tuning_modes = 1u << owner;
            reply_mask = masks[i];
            load_phase = 0;
            reset_controllers();
            REQUIRE(dev->board->load_fpga(dev, &image, length) == BLADERF_ERR_IO);
            REQUIRE(load_phase == 4);
            REQUIRE(bd->state == STATE_FPGA_LOADED);
            REQUIRE(bd->tuning_modes_state == TUNING_MODES_VALID);
            REQUIRE(bd->tuning_modes == masks[i]);
            REQUIRE(host_calls == (owner == 0) && fpga_calls == (owner == 1));
        }

        /* Other cleanup errors preserve the current controller for retry. */
        bd->state = STATE_INITIALIZED;
        bd->rfic = controllers[owner];
        bd->tuning_mode = modes[owner];
        bd->tuning_modes_state = TUNING_MODES_VALID;
        bd->tuning_modes = 1u << owner;
        load_phase = 0;
        reset_controllers();
        deinit_error = BLADERF_ERR_IO;
        REQUIRE(dev->board->load_fpga(dev, &image, length) == BLADERF_ERR_IO);
        REQUIRE(load_phase == 0 && bd->state == STATE_INITIALIZED);
        REQUIRE(bd->rfic == controllers[owner] && bd->tuning_mode == modes[owner]);
        REQUIRE(bd->tuning_modes_state == TUNING_MODES_VALID);
        REQUIRE(bd->tuning_modes == (1u << owner));
        REQUIRE(host_calls == (owner == 0) && fpga_calls == (owner == 1));
    }
    reload_cleanup_expected = false;
    reset_controllers();
    bd->rfic = NULL;
    bd->state = STATE_FPGA_LOADED;
    reply_success = false; reply_mask = 0;
    REQUIRE(dev->board->load_fpga(dev, &image, length) == BLADERF_ERR_IO);
    REQUIRE(load_phase == 4 && bd->tuning_modes_state == TUNING_MODES_LEGACY);

    /* A successful zero mask must replace the preceding legacy permission. */
    reply_success = true;
    REQUIRE(dev->board->load_fpga(dev, &image, length) == BLADERF_ERR_IO);
    REQUIRE(load_phase == 4 && bd->tuning_modes_state == TUNING_MODES_VALID);
    REQUIRE(bd->tuning_modes == 0);
    REQUIRE(default_tuning_mode(dev, &mode) == BLADERF_ERR_UNSUPPORTED);
    REQUIRE(!bladerf2_tuning_mode_supported(dev, BLADERF_TUNING_MODE_HOST));
    REQUIRE(!bladerf2_tuning_mode_supported(dev, BLADERF_TUNING_MODE_FPGA));

    /* A malformed reply leaves permissions unknown. */
    corrupt_byte = 1;
    REQUIRE(dev->board->load_fpga(dev, &image, length) == BLADERF_ERR_UNEXPECTED);
    REQUIRE(load_phase == 3 && bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
    REQUIRE(default_tuning_mode(dev, &mode) == BLADERF_ERR_NOT_INIT);
    REQUIRE(!bladerf2_tuning_mode_supported(dev, BLADERF_TUNING_MODE_HOST));
    REQUIRE(dev->board->set_tuning_mode(dev, BLADERF_TUNING_MODE_HOST) == BLADERF_ERR_UNSUPPORTED);
    REQUIRE(host_calls == 0 && fpga_calls == 0);
    corrupt_byte = -1;

    if (partial) {
        const struct controller_fns sentinel = {
            .command_mode = RFIC_COMMAND_FPGA,
            .get_filter   = unexpected_filter_read,
            .set_filter   = unexpected_filter_write,
        };
        transfer_result = LIBUSB_ERROR_TIMEOUT;
        REQUIRE(dev->board->load_fpga(dev, &image, length) ==
                BLADERF_ERR_TIMEOUT);
        REQUIRE(load_phase == 3 && bd->state == STATE_FPGA_LOADED &&
                bd->rfic == NULL);
        struct bladerf_version version;
        REQUIRE(bladerf_fpga_version(dev, &version) == 0 &&
                version.minor == 16);

        /* A sentinel makes accidental controller dispatch observable. */
        bd->rfic = &sentinel;
        bladerf_rfic_rxfir rx;
        bladerf_rfic_txfir tx;
        float temperature;
        const char *name;
        const int statuses[] = {
            bladerf_get_rfic_rx_fir(dev, &rx),
            bladerf_get_rfic_tx_fir(dev, &tx),
            bladerf_set_rfic_rx_fir(dev, BLADERF_RFIC_RXFIR_DEC4),
            bladerf_set_rfic_tx_fir(dev, BLADERF_RFIC_TXFIR_INT4),
            bladerf_get_rfic_temperature(dev, &temperature),
            bladerf_get_gain_stages(dev, BLADERF_CHANNEL_RX(0), &name, 1),
            bladerf_get_rf_ports(dev, BLADERF_CHANNEL_TX(0), &name, 1),
        };
        bd->rfic        = NULL;
        transfer_result = 0;
        REQUIRE(dev->board->load_fpga(dev, &image, length) == BLADERF_ERR_IO);
        REQUIRE(load_phase == 4);
        unsigned int failures = 0;
        for (size_t j = 0; j < ARRAY_SIZE(statuses); ++j) {
            if (statuses[j] != BLADERF_ERR_NOT_INIT) {
                fprintf(stderr, "Partial reload RFIC request %zu returned %d\n",
                        j, statuses[j]);
                ++failures;
            }
        }
        REQUIRE(failures == 0);
    }

    load_error = BLADERF_ERR_TIMEOUT;
    REQUIRE(dev->board->load_fpga(dev, &image, length) == BLADERF_ERR_TIMEOUT);
    REQUIRE(load_phase == 1 && bd->state == STATE_FIRMWARE_LOADED);
    REQUIRE(bd->tuning_modes_state == TUNING_MODES_UNKNOWN);
    load_phase = 0;
    dev->backend = &backend_fns_usb;
    puts("PASS: FPGA reload releases the old controller before programming and refreshes support before new RFIC access; cleanup I/O errors abort replacement; failed loads/replies retain no permission");
}

int main(int argc, char **argv)
{
    struct bladerf_lusb driver = {0};
    struct bladerf_usb usb = { .fn = &libusb_fns, .driver = &driver };
    struct bladerf2_board_data bd = { .state = STATE_FPGA_LOADED,
        .module_format = { (bladerf_format)-1, (bladerf_format)-1 },
        .capabilities = BLADERF_CAP_FPGA_TUNING,
        .fpga_version = { .major = 0, .minor = 10, .patch = 1 } };
    struct bladerf dev = { .backend = &backend_fns_usb, .backend_data = &usb,
        .board = &bladerf2_board_fns, .board_data = &bd };
    MUTEX_INIT(&dev.lock);
    if (argc == 2 && strcmp(argv[1], "--configured-tuning-mode") == 0) {
        test_configured_tuning_mode(&dev);
        MUTEX_DESTROY(&dev.lock);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--reload-stream-config") == 0) {
        test_reload_stream_config(&dev);
        MUTEX_DESTROY(&dev.lock);
        return 0;
    }
    unsetenv("BLADERF_DEFAULT_TUNING_MODE");
    unsetenv("BLADERF_MICRO2_RX_SWITCHOVER_FREQ");
    bladerf_log_set_verbosity(BLADERF_LOG_LEVEL_CRITICAL);
    if (argc == 2 && (strcmp(argv[1], "--tx-format-order") == 0 ||
                      strcmp(argv[1], "--rx-format-order") == 0 ||
                      strcmp(argv[1], "--tx-deferred") == 0 ||
                      strcmp(argv[1], "--tx-scheduled") == 0 ||
                      strcmp(argv[1], "--reconfiguration-deadline") == 0)) {
        test_format_order(&dev, argv[1]);
        MUTEX_DESTROY(&dev.lock);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--waiting-reconfiguration") == 0) {
        test_waiting_reconfiguration(&dev);
        MUTEX_DESTROY(&dev.lock);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--rejected-sync-config") == 0) {
        test_rejected_sync_config(&dev);
        return 0;
    }
    test_wire(&dev);
    test_advertised(&dev);
    test_readiness_and_legacy(&dev);
    test_reload(&dev, argc == 2 && strcmp(argv[1], "--configured-reload") == 0,
                argc == 2 && strcmp(argv[1], "--partial-reload-rfic") == 0);
    MUTEX_DESTROY(&dev.lock);
    printf("PASS: %u simulated bulk transfers; no hardware accessed\n", transfers);
    return 0;
}
