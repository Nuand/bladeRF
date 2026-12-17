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
static int LIBUSB_CALL control_reply(libusb_device_handle *handle,
                                     uint8_t type, uint8_t request,
                                     uint16_t value, uint16_t index,
                                     unsigned char *data, uint16_t length,
                                     unsigned int timeout);
#define libusb_release_interface close_release
#define libusb_close close_handle
#define libusb_exit close_context
#define libusb_control_transfer control_reply
#define log_write close_log_write
#include "backend/usb/libusb.c"
static int fpga_poll_sleep(useconds_t delay);
#define usleep fpga_poll_sleep
#include "backend/usb/usb.c"
#undef usleep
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
static int control_length;
static unsigned int fpga_queries, fpga_polls;
static const struct fpga_progress_case {
    int setting_status, begin_status, begin_result, bulk_status;
    unsigned int ready_at, failure_at;
    int response, query_status, expected;
    unsigned int expected_queries;
    bool force_no_fpga;
} *fpga_case;

static int LIBUSB_CALL control_reply(libusb_device_handle *handle,
                                     uint8_t type, uint8_t request,
                                     uint16_t value, uint16_t index,
                                     unsigned char *data, uint16_t length,
                                     unsigned int timeout)
{
    (void)request;
    (void)value;
    (void)index;
    (void)timeout;
    if (handle == NULL || control_length > length) {
        return LIBUSB_ERROR_INVALID_PARAM;
    }
    if (control_length > 0 && (type & LIBUSB_ENDPOINT_IN)) {
        memset(data, 0, (size_t)control_length);
    }
    return control_length;
}

static int fpga_poll_sleep(useconds_t delay)
{
    (void)delay;
    ++fpga_polls;
    return 0;
}

static int fpga_progress_control(void *driver, usb_target target,
                                 usb_request type, usb_direction direction,
                                 uint8_t request, uint16_t value,
                                 uint16_t index, void *buffer, uint32_t length,
                                 uint32_t timeout)
{
    (void)driver;
    if (target != USB_TARGET_DEVICE || type != USB_REQUEST_VENDOR ||
        direction != USB_DIR_DEVICE_TO_HOST || value != 0 || index != 0 ||
        length != sizeof(int32_t) || timeout != CTRL_TIMEOUT_MS) {
        return BLADERF_ERR_INVAL;
    }
    int32_t *result = buffer;
    if (request == BLADE_USB_CMD_BEGIN_PROG) {
        *result = fpga_case->begin_result;
        return fpga_case->begin_status;
    }
    if (request != BLADE_USB_CMD_QUERY_FPGA_STATUS) {
        return BLADERF_ERR_INVAL;
    }
    ++fpga_queries;
    if (fpga_queries == fpga_case->failure_at) {
        return fpga_case->query_status;
    }
    *result = 0;
    if (fpga_case->ready_at != 0 && fpga_queries >= fpga_case->ready_at) {
        *result = fpga_case->response;
    }
    return 0;
}

static int fpga_progress_bulk(void *driver, uint8_t endpoint, void *buffer,
                              uint32_t length, uint32_t timeout)
{
    (void)driver;
    if (endpoint != PERIPHERAL_EP_OUT || buffer == NULL || length == 0 ||
        timeout != 3 * CTRL_TIMEOUT_MS) {
        return BLADERF_ERR_INVAL;
    }
    return fpga_case->bulk_status;
}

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

static struct bladerf_sync *closing_sync;
static _Thread_local int admission_role;
static MUTEX admission_progress = PTHREAD_MUTEX_INITIALIZER;
static COND admission_changed   = PTHREAD_COND_INITIALIZER;
static unsigned int waiting_roles;
static bool caller_woke;

int __real_pthread_cond_wait(COND *cond, MUTEX *mutex);
int __wrap_pthread_cond_wait(COND *cond, MUTEX *mutex)
{
    if (admission_role == 0) {
        return __real_pthread_cond_wait(cond, mutex);
    }
    MUTEX_LOCK(&admission_progress);
    waiting_roles |= admission_role;
    COND_SIGNAL(&admission_changed);
    MUTEX_UNLOCK(&admission_progress);
    int status = __real_pthread_cond_wait(cond, mutex);
    if (admission_role == 2) {
        caller_woke = true;
    }
    return status;
}

static void *closing_rate_call(void *argument)
{
    admission_role = 1;
    return (void *)(intptr_t)bladerf_set_sample_rate(
        argument, BLADERF_CHANNEL_RX(0), 10000000, NULL);
}

static void *closing_sync_call(void *argument)
{
    int16_t samples[2] = { 0 };
    admission_role     = 2;
    return (void *)(intptr_t)bladerf_sync_rx(argument, samples, 1, NULL, 0);
}

static int closing_set_rate(struct bladerf *dev,
                            bladerf_channel ch,
                            bladerf_sample_rate rate,
                            bladerf_sample_rate *actual)
{
    return sync_wait_for_rate_control(
        &dev->rate_streams[ch & BLADERF_DIRECTION_MASK], dev, NULL, NULL);
}

static int inspect_closing_admission(struct bladerf *dev)
{
    MUTEX_LOCK(closing_sync->admission);
    if (closing_sync->rate_controls != 0 || !caller_woke) {
        fprintf(stderr,
                "Close started teardown with %u pending rate controls "
                "and sync caller wake=%d\n",
                closing_sync->rate_controls, caller_woke);
        _exit(EXIT_FAILURE);
    }
    MUTEX_UNLOCK(closing_sync->admission);
    return 0;
}

static void closed_backend(struct bladerf *dev) {}

void __wrap_sync_deinit(struct bladerf_sync *sync)
{
    ++deinitialized;
    if (closing_sync != NULL && sync == closing_sync) {
        MUTEX_LOCK(sync->admission);
        sync->initialized  = false;
        sync->active_calls = 0;
        COND_BROADCAST(&sync->drained);
        MUTEX_UNLOCK(sync->admission);
    }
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

static uint32_t *format_gpio;

static int close_rffe_read(struct bladerf *dev, uint32_t *value)
{
    ++rffe_reads;
    *value = format_gpio ? *format_gpio : 0;
    if (reset_failure && rffe_reads == 1) {
        return 0;
    }
    return rffe_status;
}

static int close_rffe_write(struct bladerf *dev, uint32_t value)
{
    ++rffe_writes;
    if (format_gpio) {
        *format_gpio = value;
    }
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

static int close_fpga_load(struct bladerf *dev, const uint8_t *buf, size_t length)
{
    ++settings;
    return fpga_status;
}

static int unexpected_host_initialize(struct bladerf *dev)
{
    return BLADERF_ERR_UNEXPECTED;
}

const struct controller_fns rfic_host_control = {
    .initialize     = unexpected_host_initialize,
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

static int rx_stop_after, rx_resume_after;

static int track_rx_backend(struct bladerf *dev, bladerf_direction dir, bool enable)
{
    if (dir != BLADERF_RX) {
        return BLADERF_ERR_INVAL;
    }
    if (enable) {
        rx_resume_after = rffe_writes;
    } else {
        rx_stop_after = rffe_writes;
    }
    return 0;
}

static uint32_t active_channels;
static bladerf_sample_rate stream_rate;

static int read_active_channels(struct bladerf *dev, uint32_t *value)
{
    *value = active_channels;
    return 0;
}

static int get_stream_rate(struct bladerf *dev,
                           bladerf_channel ch,
                           bladerf_sample_rate *rate)
{
    *rate = stream_rate;
    return 0;
}

struct flash_test {
    uint32_t page;
    int read_error;
    int restore_error;
};

static int flash_test_speed(void *driver, bladerf_dev_speed *speed)
{
    *speed = BLADERF_DEVICE_SPEED_SUPER;
    return 0;
}

static int flash_test_control(void *driver, usb_target target, usb_request type,
                             usb_direction direction, uint8_t request,
                             uint16_t value, uint16_t index, void *buffer,
                             uint32_t length, uint32_t timeout)
{
    struct flash_test *test = driver;

    switch (request) {
        case BLADE_USB_CMD_QUERY_FPGA_STATUS:
            *(int32_t *)buffer = 1;
            return test->restore_error;
        case BLADE_USB_CMD_FLASH_READ:
        case BLADE_USB_CMD_FLASH_WRITE:
            if (index != test->page) {
                return BLADERF_ERR_INVAL;
            }
            ++test->page;
            *(int32_t *)buffer = 0;
            if (request == BLADE_USB_CMD_FLASH_READ && index == 1) {
                return test->read_error;
            }
            return 0;
        case BLADE_USB_CMD_READ_PAGE_BUFFER:
        case BLADE_USB_CMD_WRITE_PAGE_BUFFER:
            return 0;
        default:
            return BLADERF_ERR_UNSUPPORTED;
    }
}

static unsigned int profile_ops, profile_failure, profile_saves, profile_writes;

static int profile_read(struct bladerf *dev, uint16_t cmd, uint64_t *data)
{
    *data = 0;
    if (++profile_ops == profile_failure) {
        return BLADERF_ERR_IO;
    }
    return 0;
}

static int profile_write(struct bladerf *dev, uint16_t cmd, uint64_t data)
{
    ++profile_writes;
    if (++profile_ops == profile_failure) {
        return BLADERF_ERR_IO;
    }
    return 0;
}

static int profile_save(struct bladerf *dev, bool tx, uint8_t rffe, uint16_t nios)
{
    ++profile_saves;
    return 0;
}

static int profile_frequency(struct bladerf *dev, bladerf_channel ch,
                             bladerf_frequency *freq)
{
    *freq = 3500000000ULL;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--quick-update") == 0) {
        const struct backend_fns backend = {
            .ad9361_spi_read = profile_read,
            .ad9361_spi_write = profile_write,
            .rffe_fastlock_save = profile_save,
        };
        const struct board_fns board = {
            .get_frequency = profile_frequency,
            .get_quick_tune = bladerf2_get_quick_tune,
        };
        const struct controller_fns rfic = {
            .store_fastlock_profile = _rfic_host_store_fastlock_profile,
        };
        struct spi_device spi = {.id_no = 0};
        struct ad9361_rf_phy phy = {.spi = &spi};
        struct bladerf2_board_data data = {
            .state = STATE_INITIALIZED, .phy = &phy, .rfic = &rfic,
            .tuning_mode = BLADERF_TUNING_MODE_HOST,
            .quick_tune_tx_profile = 1, .quick_tune_rx_profile = 1,
        };
        struct bladerf dev = {
            .board = &board, .board_data = &data, .backend = &backend,
        };
        unsigned int failures = 0;
        spi.userdata = &dev;
        MUTEX_INIT(&dev.lock);
        for (unsigned int tx = 0; tx < 2; ++tx) {
            bladerf_channel ch = BLADERF_CHANNEL_RX(0);
            if (tx) {
                ch = BLADERF_CHANNEL_TX(0);
            }
            struct bladerf_quick_tune original = {.nios_profile = 0};
            failures += bladerf2_quick_tune_route(ch, 915000000, 0, &original) != 0;
            unsigned int total = 0, reads = 0;
            for (profile_failure = 0; profile_failure <= total; ++profile_failure) {
                struct bladerf_quick_tune qt = original;
                data.quick_tune_rx_frequency[0] = 915000000;
                phy.fastlock.entry[tx][0].flags = 0;
                profile_ops = profile_saves = profile_writes = 0;
                int status = bladerf_update_quick_tune(&dev, ch, &qt);
                if (!profile_failure) {
                    total = profile_ops;
                    reads = total - profile_writes;
                    failures += status || reads < 2 || !profile_writes ||
                                profile_saves != 1 || !phy.fastlock.entry[tx][0].flags;
                } else if (status >= 0 || profile_saves ||
                           (profile_failure <= reads && profile_writes) ||
                           phy.fastlock.entry[tx][0].flags ||
                           memcmp(&qt, &original, sizeof(qt)) ||
                           data.quick_tune_rx_frequency[0] != 915000000) {
                    printf("tx=%u failure=%u result=%d saves=%u\n",
                           tx, profile_failure, status, profile_saves);
                    ++failures;
                }
            }
            printf("quick-update tx=%u operations=%u failures=%u\n",
                   tx, total, failures);
        }
        MUTEX_DESTROY(&dev.lock);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--close-rate-admission") == 0) {
        const struct board_fns board = { .close           = bladerf2_close,
                                         .sync_rx         = bladerf2_sync_rx,
                                         .set_sample_rate = closing_set_rate };
        const struct backend_fns backend = { .is_fpga_configured =
                                                 inspect_closing_admission,
                                             .close = closed_backend };
        struct bladerf *dev              = calloc(1, sizeof(*dev));
        struct bladerf2_board_data *data = calloc(1, sizeof(*data));
        THREAD setter, receiver;
        void *rate_status, *rx_status;
        alarm(8);
        dev->board        = &board;
        dev->backend      = &backend;
        dev->board_data   = data;
        dev->rate_streams = data->sync;
        data->state       = STATE_INITIALIZED;
        MUTEX_INIT(&dev->lock);
        for (int dir = BLADERF_RX; dir <= BLADERF_TX; ++dir) {
            data->sync[dir].admission = &data->sync_admission[dir];
            MUTEX_INIT(data->sync[dir].admission);
            COND_INIT(&data->sync[dir].drained);
        }
        closing_sync               = &data->sync[BLADERF_RX];
        closing_sync->initialized  = true;
        closing_sync->active_calls = 1;
        MUTEX_LOCK(&admission_progress);
        if (THREAD_CREATE(&setter, closing_rate_call, dev) != 0) {
            return EXIT_FAILURE;
        }
        while (!(waiting_roles & 1)) {
            COND_WAIT(&admission_changed, &admission_progress);
        }
        if (THREAD_CREATE(&receiver, closing_sync_call, dev) != 0) {
            return EXIT_FAILURE;
        }
        while (!(waiting_roles & 2)) {
            COND_WAIT(&admission_changed, &admission_progress);
        }
        MUTEX_UNLOCK(&admission_progress);
        bladerf_close(dev);
        THREAD_JOIN(setter, &rate_status);
        THREAD_JOIN(receiver, &rx_status);
        return rate_status != NULL || (intptr_t)rx_status != BLADERF_ERR_INVAL;
    }
    if (argc == 2 && (strcmp(argv[1], "--flash-errors") == 0 ||
                      strcmp(argv[1], "--flash-read-range") == 0 ||
                      strcmp(argv[1], "--flash-write-range") == 0)) {
        struct flash_test test = { .page = 0 };
        const struct usb_fns fns = { .get_speed = flash_test_speed,
                                     .change_setting = close_setting,
                                     .control_transfer = flash_test_control };
        struct bladerf_usb usb = { .fn = &fns, .driver = &test };
        struct bladerf_flash_arch flash = { .psize_bytes = 256 };
        struct bladerf dev = { .backend_data = &usb, .flash_arch = &flash };
        if (strcmp(argv[1], "--flash-errors") == 0) {
            const int results[][3] = {
                { 0, 0, 0 },
                { BLADERF_ERR_IO, 0, BLADERF_ERR_IO },
                { 0, BLADERF_ERR_TIMEOUT, BLADERF_ERR_TIMEOUT },
                { BLADERF_ERR_IO, BLADERF_ERR_TIMEOUT, BLADERF_ERR_IO },
            };
            uint8_t buffer[3 * 256];
            unsigned int failures = 0;
            for (size_t i = 0; i < ARRAY_SIZE(results); ++i) {
                test.page = 0;
                test.read_error = results[i][0];
                test.restore_error = results[i][1];
                int status = usb_read_flash_pages(&dev, buffer, 0, 3);
                printf("read=%d restore=%d returned=%d pages=%u\n",
                       test.read_error, test.restore_error, status, test.page);
                failures += status != results[i][2] ||
                            test.page != (test.read_error ? 2u : 3u);
            }
            return failures != 0;
        }

        const uint32_t count = UINT16_MAX + 1u;
        uint8_t *buffer = calloc(count, flash.psize_bytes);
        if (buffer == NULL) {
            return 1;
        }
        int status;
        if (strcmp(argv[1], "--flash-read-range") == 0) {
            status = usb_read_flash_pages(&dev, buffer, 0, count);
        } else {
            status = usb_write_flash_pages(&dev, buffer, 0, count);
        }
        printf("status=%d pages=%u expected=%u\n", status, test.page, count);
        free(buffer);
        return status != 0 || test.page != count;
    }
    if (argc == 2 && strcmp(argv[1], "--throughput") == 0) {
        const struct backend_fns backend = {
            .rffe_control_read = read_active_channels,
        };
        const struct board_fns board = {
            .get_sample_rate   = get_stream_rate,
            .get_channel_count = bladerf2_get_channel_count,
        };
        struct bladerf2_board_data data = { .state = STATE_UNINITIALIZED };
        struct bladerf dev              = {
            .board      = &board,
            .board_data = &data,
            .backend    = &backend,
            .feature    = BLADERF_FEATURE_OVERSAMPLE,
        };
        const unsigned rx1 =
            (1u << _get_rffe_control_bit_for_dir(BLADERF_RX)) |
            (1u << _get_rffe_control_bit_for_ch(BLADERF_CHANNEL_RX(0)));
        const unsigned rx2 =
            1u << _get_rffe_control_bit_for_ch(BLADERF_CHANNEL_RX(1));
        const unsigned tx1 =
            (1u << _get_rffe_control_bit_for_dir(BLADERF_TX)) |
            (1u << _get_rffe_control_bit_for_ch(BLADERF_CHANNEL_TX(0)));
        const struct {
            bladerf_format format;
            bladerf_sample_rate rate;
            unsigned channels;
            bool within_budget;
        } cases[] = {
            { (bladerf_format)-1, 122880000, rx1, true },
            { BLADERF_FORMAT_SC16_Q11, 122880000, 0, true },
            { BLADERF_FORMAT_SC16_Q11, 80000000, rx1, true },
            { BLADERF_FORMAT_SC16_Q11_META, 80000001, rx1, false },
            { BLADERF_FORMAT_SC8_Q7, 122880000, rx1, true },
            { BLADERF_FORMAT_SC16_Q11_PACKED, 100000000, rx1, true },
            { BLADERF_FORMAT_SC16_Q11_PACKED, 122880000, rx1, false },
            { BLADERF_FORMAT_SC16_Q11, 61440000, rx1 | rx2, false },
            { BLADERF_FORMAT_SC16_Q11, 61440000, rx1 | tx1, false },
            { BLADERF_FORMAT_SC16_Q11, 61440000, tx1, true },
        };
        unsigned failures = 0;
        for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
            data.module_format[BLADERF_RX] = cases[i].format;
            data.module_format[BLADERF_TX] = cases[i].format;
            stream_rate                    = cases[i].rate;
            active_channels                = cases[i].channels;
            if (check_total_sample_rate(&dev) != cases[i].within_budget) {
                fprintf(stderr, "Unexpected throughput result for case %zu\n",
                        i);
                ++failures;
            }
        }
        return failures != 0;
    }
    const bool synchronous = argc == 2 && strcmp(argv[1], "--sync-rx-format") == 0;
    const bool active_rx = synchronous ||
                           (argc == 2 && strcmp(argv[1], "--async-rx-format") == 0);
    if (active_rx || (argc == 2 && strcmp(argv[1], "--format-conflicts") == 0)) {
        if (active_rx) {
            active_channels = (1u << _get_rffe_control_bit_for_dir(BLADERF_RX)) |
                              (1u << _get_rffe_control_bit_for_ch(BLADERF_CHANNEL_RX(0)));
        }
        log_set_verbosity(BLADERF_LOG_LEVEL_DEBUG);
        const bladerf_format formats[] = {
            BLADERF_FORMAT_SC16_Q11, BLADERF_FORMAT_SC16_Q11_META,
            BLADERF_FORMAT_SC16_Q11_PACKED, BLADERF_FORMAT_SC8_Q7,
            BLADERF_FORMAT_SC8_Q7_META, BLADERF_FORMAT_PACKET_META,
        };
        const struct backend_fns backend = {
            .config_gpio_read = close_rffe_read,
            .config_gpio_write = close_rffe_write,
            .rffe_control_read = read_active_channels,
            .enable_module = track_rx_backend,
        };
        const struct board_fns board = {
            .get_sample_rate   = get_stream_rate,
            .get_channel_count = bladerf2_get_channel_count,
        };
        stream_rate = 20000000;
        unsigned int cases = 0, failures = 0;
        for (unsigned int direction = 0; direction < 2; ++direction) {
            for (size_t active = 0; active <= ARRAY_SIZE(formats); ++active) {
                for (size_t next = 0; next < ARRAY_SIZE(formats); ++next) {
                    struct bladerf2_board_data data = {
                        .state = STATE_INITIALIZED, .module_format = {-1, -1},
                    };
                    struct bladerf dev = {
                        .board = &board, .board_data = &data,
                        .backend = &backend,
                    };
                    bladerf_format other = (bladerf_format)-1;
                    if (active < ARRAY_SIZE(formats)) {
                        other = formats[active];
                    }
                    data.module_format[1 - direction] = other;
                    const bool compatible = other == (bladerf_format)-1 ||
                                            other == formats[next];
                    int expected = BLADERF_ERR_INVAL;
                    bladerf_format expected_format = (bladerf_format)-1;
                    if (compatible) {
                        expected = 0;
                        expected_format = formats[next];
                    }
                    const bool restart = active_rx && direction == BLADERF_RX &&
                                         compatible && formats[next] != BLADERF_FORMAT_SC16_Q11;
                    const int expected_stop = restart ? 0 : -1;
                    const int expected_resume = restart && !synchronous ? 1 : -1;
                    uint32_t gpio = 0;
                    format_gpio = &gpio;
                    rx_stop_after = rx_resume_after = -1;
                    rffe_reads = rffe_writes = 0;
                    bool resume_rx = false;
                    bool *resume = synchronous ? &resume_rx : NULL;
                    const int status = perform_format_config(
                        &dev, (bladerf_channel_layout)direction, formats[next], resume);
                    ++cases;
                    if (status != expected || rffe_reads != compatible ||
                        rffe_writes != compatible ||
                        rx_stop_after != expected_stop ||
                        rx_resume_after != expected_resume ||
                        resume_rx != (restart && synchronous) ||
                        data.backend_pending[direction] != (restart && synchronous) ||
                        data.module_format[direction] != expected_format ||
                        data.module_format[1 - direction] != other) {
                        fprintf(stderr, "Format admission: dir=%u active=%d "
                                "next=%d status=%d expected=%d reads=%u "
                                "writes=%u stop=%d resume=%d\n", direction,
                                other, formats[next], status, expected, rffe_reads,
                                rffe_writes, rx_stop_after, rx_resume_after);
                        ++failures;
                    }
                    if (active_rx && direction == BLADERF_TX &&
                        other == (bladerf_format)-1 &&
                        (formats[next] == BLADERF_FORMAT_SC16_Q11_META ||
                         formats[next] == BLADERF_FORMAT_SC8_Q7_META)) {
                        const int rx = perform_format_config(
                            &dev, BLADERF_RX_X1, formats[next], NULL);
                        ++cases;
                        if (rx || rffe_reads != 2 || rffe_writes != 2 ||
                            rx_stop_after != 1 || rx_resume_after != 2 ||
                            data.backend_pending[BLADERF_RX]) {
                            fprintf(stderr, "TX before RX: format=%d status=%d "
                                    "stop=%d resume=%d\n", formats[next], rx,
                                    rx_stop_after, rx_resume_after);
                            ++failures;
                        }
                    }
                    format_gpio = NULL;
                }
            }
        }
        printf("Sample format admission: %u cases, %u failures\n", cases,
               failures);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--fpga-reload-failure") == 0) {
        const int errors[] = {BLADERF_ERR_IO, BLADERF_ERR_NODEV,
                              BLADERF_ERR_TIMEOUT};
        const struct backend_fns backend = {.load_fpga = close_fpga_load};
        const struct board_fns board = {
            .get_fpga_bytes = bladerf2_get_fpga_bytes,
        };
        struct bladerf2_board_data data = {
            .state = STATE_FIRMWARE_LOADED, .fpga_size = BLADERF_FPGA_A4,
            .module_format = { (bladerf_format)-1, (bladerf_format)-1 },
        };
        struct bladerf dev = {
            .board = &board, .board_data = &data, .backend = &backend,
        };
        size_t length;
        if (bladerf2_get_fpga_bytes(&dev, &length) != 0) {
            return 1;
        }
        uint8_t *image = calloc(length, 1);
        if (image == NULL) {
            return 1;
        }
        unsigned int failures = 0;
        for (size_t i = 0; i < ARRAY_SIZE(errors); ++i) {
            data.state = STATE_INITIALIZED;
            data.rfic = &rfic_fpga_control;
            fpga_initialized = true;
            fpga_status = errors[i];
            settings = 0;
            for (unsigned int attempt = 1; attempt <= 2; ++attempt) {
                const int result = bladerf2_load_fpga(&dev, image, length);
                const bool passed = result == errors[i] &&
                    data.state == STATE_FIRMWARE_LOADED && data.rfic == NULL &&
                    !fpga_initialized && settings == attempt;
                printf("fpga-reload-failure case=%zu attempt=%u result=%d "
                       "state=%d passed=%u\n", i, attempt, result,
                       data.state, passed);
                failures += !passed;
            }
        }
        free(image);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--control-progress") == 0) {
        const unsigned int lengths[] = {0, 1, 4, 16};
        const int errors[] = {LIBUSB_ERROR_IO, LIBUSB_ERROR_NO_DEVICE,
            LIBUSB_ERROR_TIMEOUT, LIBUSB_ERROR_ACCESS, LIBUSB_ERROR_PIPE};
        const usb_direction directions[] = {
            USB_DIR_DEVICE_TO_HOST, USB_DIR_HOST_TO_DEVICE,
        };
        struct bladerf_lusb backend = {
            .handle = (libusb_device_handle *)&backend,
        };
        unsigned char buffer[16] = {0};
        unsigned int failures = 0, cases = 0;
        for (unsigned int direction = 0; direction < ARRAY_SIZE(directions);
             ++direction) {
            for (unsigned int size = 0; size < ARRAY_SIZE(lengths); ++size) {
                const unsigned int length = lengths[size];
                for (unsigned int reply = 0;
                     reply <= length + ARRAY_SIZE(errors); ++reply) {
                    control_length = (int)reply;
                    if (reply > length) {
                        control_length = errors[reply - length - 1];
                    }
                    const int result = lusb_control_transfer(&backend,
                        USB_TARGET_DEVICE, USB_REQUEST_VENDOR,
                        directions[direction], BLADE_USB_CMD_QUERY_FPGA_STATUS,
                        0, 0, buffer, length, 1000);
                    bool passed = result < 0;
                    if (control_length == (int)length) {
                        passed = result == 0;
                    } else if (control_length < 0) {
                        passed = result == error_conv(control_length);
                    }
                    printf("control-progress direction=%u length=%u "
                           "reply=%d result=%d passed=%u\n", direction, length,
                           control_length, result, passed);
                    failures += !passed;
                    ++cases;
                }
            }
        }
        printf("control-progress cases=%u failures=%u\n", cases, failures);
        return failures != 0;
    }
    if (argc == 2 && strcmp(argv[1], "--fpga-progress") == 0) {
        const struct fpga_progress_case cases[] = {
            {.ready_at = 1, .response = 1, .expected_queries = 1},
            {.ready_at = 10, .response = 1, .expected_queries = 10},
            {.expected = BLADERF_ERR_TIMEOUT, .expected_queries = 10},
            {.failure_at = 1, .query_status = BLADERF_ERR_IO,
             .expected = BLADERF_ERR_IO, .expected_queries = 1},
            {.failure_at = 3, .query_status = BLADERF_ERR_NODEV,
             .expected = BLADERF_ERR_NODEV, .expected_queries = 3},
            {.ready_at = 1, .response = 2, .expected = BLADERF_ERR_UNEXPECTED,
             .expected_queries = 1},
            {.setting_status = BLADERF_ERR_IO, .expected = BLADERF_ERR_IO},
            {.begin_status = BLADERF_ERR_IO, .expected = BLADERF_ERR_IO},
            {.begin_result = 1, .expected = BLADERF_ERR_UNEXPECTED},
            {.bulk_status = BLADERF_ERR_NODEV, .expected = BLADERF_ERR_NODEV},
            {.ready_at = 1, .response = 1, .expected_queries = 1,
             .force_no_fpga = true},
            {.expected = BLADERF_ERR_TIMEOUT, .expected_queries = 10,
             .force_no_fpga = true},
        };
        const struct usb_fns functions = {
            .change_setting = close_setting,
            .control_transfer = fpga_progress_control,
            .bulk_transfer = fpga_progress_bulk,
        };
        struct bladerf_usb usb = {.fn = &functions};
        struct bladerf2_board_data data = {
            .state = STATE_FIRMWARE_LOADED, .fpga_size = BLADERF_FPGA_A4,
        };
        const struct board_fns board = {.name = "bladerf2"};
        struct bladerf dev = {
            .board = &board, .board_data = &data, .backend_data = &usb,
        };
        size_t image_size;
        if (bladerf2_get_fpga_bytes(&dev, &image_size) != 0) {
            return 1;
        }
        uint8_t *image = calloc(image_size, 1);
        if (image == NULL) {
            return 1;
        }
        unsetenv("BLADERF_FORCE_NO_FPGA_PRESENT");
        unsigned int failures = 0;
        for (unsigned int i = 0; i < ARRAY_SIZE(cases); ++i) {
            fpga_case = &cases[i];
            setting_status = fpga_case->setting_status;
            fpga_queries = fpga_polls = 0;
            if (fpga_case->force_no_fpga) {
                failures += setenv("BLADERF_FORCE_NO_FPGA_PRESENT", "1", 1) != 0;
                failures += usb_is_fpga_configured(&dev) != 0 || fpga_queries;
            }
            const int result = usb_load_fpga(&dev, image, image_size);
            printf("fpga-progress case=%u result=%d queries=%u polls=%u\n",
                   i, result, fpga_queries, fpga_polls);
            failures += result != fpga_case->expected ||
                        fpga_queries != fpga_case->expected_queries ||
                        fpga_polls > 10;
            if (fpga_case->force_no_fpga) {
                failures += usb_is_fpga_configured(&dev) != 0;
                failures += change_setting(&dev, USB_IF_SPI_FLASH) != 0;
                failures += restore_post_flash_setting(&dev) != 0;
                uint8_t expected = USB_IF_CONFIG;
                if (fpga_case->expected == 0) {
                    expected = USB_IF_RF_LINK;
                }
                printf("fpga-progress case=%u restored=%u expected=%u\n",
                       i, usb.alt_setting, expected);
                failures += usb.alt_setting != expected;
                unsetenv("BLADERF_FORCE_NO_FPGA_PRESENT");
            }
        }
        free(image);
        return failures != 0;
    }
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
            data->sync[dir].admission = &data->sync_admission[dir];
            MUTEX_INIT(data->sync[dir].admission);
            COND_INIT(&data->sync[dir].drained);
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
            data->tuning_modes_state = TUNING_MODES_LEGACY;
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
