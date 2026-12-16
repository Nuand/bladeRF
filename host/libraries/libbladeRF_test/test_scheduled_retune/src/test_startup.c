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

#include <stdio.h>

#include "board/board.h"

#define main scheduled_retune_main
#define fopen(path, mode) tmpfile()
#include "main.c"
#undef fopen
#undef main

static bladerf_timestamp now;
static unsigned int reads;
static bool started;

static int set_frequency(struct bladerf *dev,
                         bladerf_channel ch,
                         bladerf_frequency frequency)
{
    now += SAMPLE_RATE / 25;
    return 0;
}

static int get_timestamp(struct bladerf *dev,
                         bladerf_direction dir,
                         bladerf_timestamp *timestamp)
{
    *timestamp = now;
    return 0;
}

static int schedule(struct bladerf *dev,
                    bladerf_channel ch,
                    bladerf_timestamp timestamp,
                    bladerf_frequency frequency,
                    struct bladerf_quick_tune *qt)
{
    return 0;
}

static int receive(struct bladerf *dev,
                   void *samples,
                   unsigned int count,
                   struct bladerf_metadata *meta,
                   unsigned int timeout)
{
    if (!started) {
        now += SAMPLE_RATE / 25;
        started = true;
    }
    if (meta->flags & BLADERF_META_FLAG_RX_NOW) {
        meta->timestamp = now;
    } else {
        if (meta->timestamp < now) {
            return BLADERF_ERR_TIME_PAST;
        }
        if (++reads == ITERATIONS + 1) {
            meta->status = BLADERF_META_STATUS_OVERRUN;
            meta->actual_count = count / 2;
            return 0;
        }
    }
    now                = meta->timestamp + count;
    meta->actual_count = count;
    return 0;
}

int main(void)
{
    const struct board_fns board = { .set_frequency   = set_frequency,
                                     .get_timestamp   = get_timestamp,
                                     .schedule_retune = schedule,
                                     .sync_rx         = receive };
    struct bladerf dev           = { .board = &board };
    struct hop_params hop        = { .f = 900000000 };
    struct hop_set hops          = { .count = 1, .params = &hop };
    int status, short_status;
    MUTEX_INIT(&dev.lock);
    status = run_test(&dev, BLADERF_MODULE_RX, &hops, true);
    short_status = run_test(&dev, BLADERF_MODULE_RX, &hops, true);
    MUTEX_DESTROY(&dev.lock);
    if (status != 0 || short_status != BLADERF_ERR_UNEXPECTED ||
        reads != ITERATIONS + 1) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
