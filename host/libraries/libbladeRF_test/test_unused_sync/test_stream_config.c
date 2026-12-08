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

int main(int argc, char **argv)
{
    struct bladerf *dev;
    if (argc != 3) {
        fprintf(stderr,
                "Usage: %s DEVICE "
                "{--classic-format-lock|--rate-lock|--transfer-timeout}\n",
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
    } else {
        fprintf(stderr, "Unknown check or incompatible board\n");
        status = 2;
    }
    bladerf_close(dev);
    return status;
}
