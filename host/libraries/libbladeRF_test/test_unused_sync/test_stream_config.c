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

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "board/board.h"
#include "streaming/async.h"
#include "board/bladerf2/common.h"
#include "streaming/sync_worker.h"

static int read_count;

static int read_gpio(struct bladerf *dev, uint32_t *value)
{
    int status = pthread_mutex_trylock(&dev->lock);
    ++read_count;
    if (status == 0) {
        pthread_mutex_unlock(&dev->lock);
        fprintf(stderr, "device mutex was available during format setup\n");
        return BLADERF_ERR_UNEXPECTED;
    }
    *value = 0;
    if (status == EBUSY) {
        return 0;
    }
    return BLADERF_ERR_UNEXPECTED;
}

static int write_gpio(struct bladerf *dev, uint32_t value)
{
    return 0;
}

static int run_stream(struct bladerf_stream *stream,
                      bladerf_channel_layout layout)
{
    int status = pthread_mutex_trylock(&stream->dev->lock);
    if (status != 0) {
        fprintf(stderr, "device mutex was held during sample transfer\n");
        return BLADERF_ERR_UNEXPECTED;
    }
    pthread_mutex_unlock(&stream->dev->lock);
    stream->state = STREAM_DONE;
    return 0;
}

static void *stop_stream(struct bladerf *dev,
                         struct bladerf_stream *stream,
                         struct bladerf_metadata *meta,
                         void *samples,
                         size_t count,
                         void *context)
{
    return BLADERF_STREAM_SHUTDOWN;
}

static int check_format_lock(struct bladerf *dev)
{
    const struct backend_fns *saved = dev->backend;
    struct backend_fns backend      = *saved;
    struct bladerf_stream *stream;
    void **buffers;
    backend.config_gpio_read  = read_gpio;
    backend.config_gpio_write = write_gpio;
    backend.stream            = run_stream;
    for (unsigned dir = 0; dir < 2; ++dir) {
        int status =
            bladerf_init_stream(&stream, dev, stop_stream, &buffers, 16,
                                BLADERF_FORMAT_SC16_Q11, 4096, 8, NULL);
        if (status != 0) {
            return status;
        }
        dev->backend = &backend;
        bladerf_channel_layout layout =
            dir == 0 ? BLADERF_RX_X1 : BLADERF_TX_X1;
        status       = bladerf_stream(stream, layout);
        dev->backend = saved;
        bladerf_deinit_stream(stream);
        if (status != 0) {
            return status;
        }
    }
    printf("Checked format locking in %d directions\n", read_count);
    return read_count != 2;
}

static int check_rate_lock(struct bladerf *dev,
                           bladerf_channel ch,
                           bladerf_sample_rate rate)
{
    struct bladerf2_board_data *data = dev->board_data;
    struct bladerf_sync *sync        = &data->sync[BLADERF_RX];
    int status                       = pthread_mutex_trylock(&sync->lock);
    if (status == 0) {
        pthread_mutex_unlock(&sync->lock);
        fprintf(stderr,
                "RX stream mutex was available during rate assignment\n");
        return BLADERF_ERR_UNEXPECTED;
    }
    if (status == EBUSY) {
        return BLADERF_ERR_IO;
    }
    return BLADERF_ERR_UNEXPECTED;
}

static int check_rate_assignment(struct bladerf *dev)
{
    struct bladerf2_board_data *data   = dev->board_data;
    const struct controller_fns *saved = data->rfic;
    struct controller_fns controller   = *saved;
    bladerf_sample_rate current;
    int status = bladerf_get_sample_rate(dev, BLADERF_CHANNEL_RX(0), &current);
    if (status == 0) {
        status = bladerf_sync_config(
            dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11, 16, 4096, 8, 1000);
    }
    if (status != 0) {
        return status;
    }
    bladerf_sample_rate requested = current == 4000000 ? 5000000 : 4000000;
    controller.set_sample_rate    = check_rate_lock;
    data->rfic                    = &controller;
    status =
        bladerf_set_sample_rate(dev, BLADERF_CHANNEL_RX(0), requested, NULL);
    data->rfic = saved;
    printf("rate assignment returned %d, expected %d\n", status,
           BLADERF_ERR_IO);
    return status != BLADERF_ERR_IO;
}

static int check_transfer_timeout(struct bladerf *dev)
{
    const unsigned requested[]       = { 0, 1, 4999, 5000, 7000 };
    const unsigned expected[]        = { 0, 5000, 5000, 5000, 7000 };
    struct bladerf2_board_data *data = dev->board_data;
    unsigned failures                = 0;
    for (size_t i = 0; i < sizeof(requested) / sizeof(requested[0]); ++i) {
        int status =
            bladerf_sync_config(dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11, 16,
                                4096, 8, requested[i]);
        if (status != 0) {
            return status;
        }
        unsigned actual =
            data->sync[BLADERF_RX].worker->stream->transfer_timeout;
        printf("requested=%u transfer=%u expected=%u\n", requested[i], actual,
               expected[i]);
        failures += actual != expected[i];
    }
    return failures != 0;
}

struct triggered_rate {
    struct bladerf *dev;
    bladerf_sample_rate rate;
    int rx_status, rate_status;
};

static void *receive_triggered(void *arg)
{
    struct triggered_rate *test = arg;
    int16_t samples[2048];
    test->rx_status = bladerf_sync_rx(test->dev, samples, 1024, NULL, 2000);
    return NULL;
}

static void *assign_rate(void *arg)
{
    struct triggered_rate *test = arg;
    test->rate_status = bladerf_set_sample_rate(test->dev, BLADERF_CHANNEL_RX(0),
                                                test->rate, NULL);
    return NULL;
}

static const struct backend_fns *original_backend;
static bool released_during_read;

static void check_release_order(struct bladerf_stream *stream)
{
    struct bladerf2_board_data *board = stream->dev->board_data;
    MUTEX *lock = &board->sync[BLADERF_RX].lock;
    int status = pthread_mutex_trylock(lock);
    if (status != 0) {
        released_during_read = true;
        if (status == EBUSY) {
            status = pthread_mutex_lock(lock);
        }
    }
    if (status == 0) {
        pthread_mutex_unlock(lock);
    }
    original_backend->deinit_stream(stream);
}

static int check_trigger_rate(struct bladerf *dev, bool reconfigure)
{
    const bladerf_channel rx = BLADERF_CHANNEL_RX(0);
    struct bladerf2_board_data *board = dev->board_data;
    struct triggered_rate test = { .dev = dev };
    struct bladerf_trigger trigger;
    bladerf_sample_rate original;
    pthread_t reader, setter;
    uint8_t reg;
    if (bladerf_read_trigger(dev, rx, BLADERF_TRIGGER_J51_1, &reg) ||
        (reg & (BLADERF_TRIGGER_REG_ARM | BLADERF_TRIGGER_REG_FIRE)) ||
        bladerf_get_sample_rate(dev, rx, &original) ||
        bladerf_trigger_init(dev, rx, BLADERF_TRIGGER_J51_1, &trigger)) {
        return 1;
    }
    test.rate = original == 4000000 ? 5000000 : 4000000;
    trigger.role = BLADERF_TRIGGER_ROLE_MASTER;
    struct backend_fns backend = *dev->backend;
    if (reconfigure) {
        original_backend = dev->backend;
        backend.deinit_stream = check_release_order;
        dev->backend = &backend;
    }
    bool reading = false, setting = false;
    int status = bladerf_sync_config(dev, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11,
                                     16, 4096, 8, 0);
    if (!status) status = bladerf_trigger_arm(dev, &trigger, true, 0, 0);
    if (!status) status = bladerf_enable_module(dev, rx, true);
    if (!status) {
        status = pthread_create(&reader, NULL, receive_triggered, &test);
        reading = status == 0;
    }
    if (!status) {
        status = ETIMEDOUT;
        for (unsigned int i = 0; i < 500; ++i) {
            int locked = pthread_mutex_trylock(&board->sync[BLADERF_RX].lock);
            if (locked == EBUSY) {
                if (reconfigure) {
                    status = bladerf_sync_config(dev, BLADERF_RX_X1,
                        BLADERF_FORMAT_SC16_Q11, 16, 8192, 8, 0);
                } else {
                    status = pthread_create(&setter, NULL, assign_rate, &test);
                    setting = status == 0;
                }
                break;
            }
            if (locked != 0) {
                status = locked;
                break;
            }
            pthread_mutex_unlock(&board->sync[BLADERF_RX].lock);
            usleep(1000);
        }
    }
    if (!status) {
        usleep(100000);
        status = bladerf_trigger_fire(dev, &trigger);
    }
    if (reading) pthread_join(reader, NULL);
    if (setting) pthread_join(setter, NULL);
    printf("trigger=%d RX=%d rate=%d\n", status, test.rx_status, test.rate_status);
    if (reconfigure) {
        dev->backend = original_backend;
        printf("release during read=%d\n", released_during_read);
        if (test.rx_status == BLADERF_ERR_INVAL && !released_during_read) {
            int16_t samples[2048];
            test.rx_status = bladerf_sync_rx(dev, samples, 1024, NULL, 2000);
        } else {
            status = 1;
        }
    }
    status |= bladerf_trigger_arm(dev, &trigger, false, 0, 0);
    status |= bladerf_enable_module(dev, rx, false);
    status |= bladerf_set_sample_rate(dev, rx, original, NULL);
    status |= bladerf_write_trigger(dev, rx, BLADERF_TRIGGER_J51_1, reg);
    return status || test.rx_status || test.rate_status;
}

static int check_idle_disable(struct bladerf *dev, bladerf_direction dir)
{
    bladerf_tuning_mode mode;
    int status = bladerf_get_tuning_mode(dev, &mode);
    if (status != 0) {
        return status;
    }
    for (int lane = 0; lane < 2; ++lane) {
        status = bladerf_enable_module(dev, (lane << 1) | dir, false);
        if (status != 0) {
            return status;
        }
    }

    bladerf_channel_layout layout = dir == BLADERF_RX ? BLADERF_RX_X1 : BLADERF_TX_X1;
    int16_t samples[4096 * 2] = { 0 };
    for (int selection = 0; selection < 3; ++selection) {
        const int port = selection % 2;
        CHECK_STATUS(bladerf_sync_config(dev, layout, BLADERF_FORMAT_SC16_Q11,
                                         16, 4096, 8, 1000));
        for (int lane = 0; lane < 2; ++lane) {
            CHECK_STATUS(bladerf_enable_module(dev, (lane << 1) | dir,
                                               lane == port));
        }
        for (int block = 0; block < 32; ++block) {
            if (dir == BLADERF_RX) {
                CHECK_STATUS(bladerf_sync_rx(dev, samples, 4096, NULL, 1000));
            } else {
                CHECK_STATUS(bladerf_sync_tx(dev, samples, 4096, NULL, 1000));
            }
        }
        CHECK_STATUS(bladerf_enable_module(dev, (port << 1) | dir, false));
    }

    status = bladerf_sync_config(dev, layout, BLADERF_FORMAT_SC16_Q11,
                                 16, 4096, 8, 1000);
    if (status != 0) {
        return status;
    }
    const bladerf_tuning_mode other = mode == BLADERF_TUNING_MODE_HOST
                                          ? BLADERF_TUNING_MODE_FPGA
                                          : BLADERF_TUNING_MODE_HOST;
    if (bladerf_set_tuning_mode(dev, mode) != 0 ||
        bladerf_set_tuning_mode(dev, other) != BLADERF_ERR_INVAL) {
        return 1;
    }
    status = bladerf_enable_module(dev, dir, false);
    if (status != 0) {
        return status;
    }
    status = bladerf_set_tuning_mode(dev, other);
    printf("mode=%d direction=%d controller switch after disable=%d\n",
           mode, dir, status);
    if (status != 0 && status != BLADERF_ERR_UNSUPPORTED) {
        return status;
    }
    return bladerf_set_tuning_mode(dev, mode);
}

int main(int argc, char **argv)
{
    struct bladerf *dev;
    if (argc != 3) {
        fprintf(stderr,
                "Usage: %s DEVICE "
                "{--classic-format-lock|--rate-lock|--transfer-timeout|--trigger-rate|--rx-reconfigure|--idle-rx-disable|--idle-tx-disable}\n",
                argv[0]);
        return 2;
    }
    int status = bladerf_open(&dev, argv[1]);
    if (status != 0) {
        fprintf(stderr, "Device open failed: %s\n", bladerf_strerror(status));
        return 2;
    }
    if (strcmp(argv[2], "--classic-format-lock") == 0 &&
        strcmp(bladerf_get_board_name(dev), "bladerf1") == 0) {
        status = check_format_lock(dev);
    } else if (strcmp(bladerf_get_board_name(dev), "bladerf2") == 0 &&
               strcmp(argv[2], "--rate-lock") == 0) {
        status = check_rate_assignment(dev);
    } else if (strcmp(bladerf_get_board_name(dev), "bladerf2") == 0 &&
               strcmp(argv[2], "--transfer-timeout") == 0) {
        status = check_transfer_timeout(dev);
    } else if (strcmp(bladerf_get_board_name(dev), "bladerf2") == 0 &&
               (strcmp(argv[2], "--trigger-rate") == 0 ||
                strcmp(argv[2], "--rx-reconfigure") == 0)) {
        status = check_trigger_rate(dev, strcmp(argv[2], "--rx-reconfigure") == 0);
    } else if (strcmp(bladerf_get_board_name(dev), "bladerf2") == 0 &&
               (strcmp(argv[2], "--idle-rx-disable") == 0 ||
                strcmp(argv[2], "--idle-tx-disable") == 0)) {
        bladerf_direction dir = strcmp(argv[2], "--idle-rx-disable") == 0
                                    ? BLADERF_RX : BLADERF_TX;
        status = check_idle_disable(dev, dir);
    } else {
        fprintf(stderr, "Unknown check or incompatible board\n");
        status = 2;
    }
    bladerf_close(dev);
    return status;
}
