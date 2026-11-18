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

#include "board/board.h"
#include "driver/fpga_trigger.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct bladerf_range expected_range = { .min = 0 };
static unsigned int unlocked_callbacks;

static int trigger_read_error(struct bladerf *dev, bladerf_channel ch,
                              bladerf_trigger_signal signal, uint8_t *value)
{
    return BLADERF_ERR_TIMEOUT;
}

static int get_range(struct bladerf *dev, bladerf_channel ch,
                     const struct bladerf_range **range)
{
    const int status = pthread_mutex_trylock(&dev->lock);
    (void)ch;
    if (status == 0) {
        pthread_mutex_unlock(&dev->lock);
    }
    if (status != EBUSY) {
        ++unlocked_callbacks;
    }
    *range = &expected_range;
    return BLADERF_ERR_RANGE;
}

static int get_stage_range(struct bladerf *dev, bladerf_channel ch,
                           const char *stage,
                           const struct bladerf_range **range)
{
    (void)stage;
    return get_range(dev, ch, range);
}

static void *write_features(void *arg)
{
    struct bladerf *dev = arg;
    for (unsigned int i = 0; i < 1000; ++i) {
        bladerf_enable_feature(dev, BLADERF_FEATURE_OVERSAMPLE, (i & 1) != 0);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    static const struct board_fns board = {
        .name = "bladerf2",
        .get_gain_range = get_range,
        .get_gain_stage_range = get_stage_range,
        .get_sample_rate_range = get_range,
        .get_frequency_range = get_range,
    };
    static const struct backend_fns backend = { .read_trigger = trigger_read_error };
    struct bladerf dev = { .board = &board };
    const struct bladerf_range *range = NULL;
    dev.backend = &backend;
    MUTEX_INIT(&dev.lock);
    if (argc == 2 && strcmp(argv[1], "--trigger-errors") == 0) {
        const struct bladerf_trigger trigger = {
            .channel = BLADERF_CHANNEL_RX(0),
            .signal = BLADERF_TRIGGER_J51_1,
        };
        bool fired = true;
        const int first = fpga_trigger_state(&dev, &trigger, NULL, &fired, NULL);
        const int second = fpga_trigger_state(&dev, &trigger, NULL, NULL, NULL);
        MUTEX_DESTROY(&dev.lock);
        return first != BLADERF_ERR_TIMEOUT || second != BLADERF_ERR_TIMEOUT || fired;
    }
    if (argc == 2 && strcmp(argv[1], "--features") == 0) {
        unsigned int failures = 0;
        for (int invalid = -1; invalid <= 2; invalid += 3) {
            for (int enable = 0; enable <= 1; ++enable) {
                dev.feature = BLADERF_FEATURE_OVERSAMPLE;
                const int status = bladerf_enable_feature(
                    &dev, (bladerf_feature)invalid, enable != 0);
                if (status != BLADERF_ERR_UNSUPPORTED ||
                    dev.feature != BLADERF_FEATURE_OVERSAMPLE) {
                    fprintf(stderr, "Invalid feature %d, enable=%d: status=%d "
                            "feature=%d\n", invalid, enable, status, dev.feature);
                    ++failures;
                }
            }
        }
        dev.feature = BLADERF_FEATURE_DEFAULT;
        pthread_t writer;
        if (pthread_create(&writer, NULL, write_features, &dev) != 0) {
            return EXIT_FAILURE;
        }
        for (unsigned int i = 0; i < 1000; ++i) {
            bladerf_feature feature;
            if (bladerf_get_feature(&dev, &feature) != 0 ||
                (feature != BLADERF_FEATURE_DEFAULT &&
                 feature != BLADERF_FEATURE_OVERSAMPLE)) {
                ++failures;
            }
        }
        pthread_join(writer, NULL);
        MUTEX_DESTROY(&dev.lock);
        if (failures != 0) {
            return EXIT_FAILURE;
        }
        puts("Feature requests preserve valid synchronized state");
        return EXIT_SUCCESS;
    }
    const int statuses[] = {
        bladerf_get_gain_range(&dev, BLADERF_CHANNEL_RX(0), &range),
        bladerf_get_gain_stage_range(&dev, BLADERF_CHANNEL_TX(0), "test", &range),
        bladerf_get_sample_rate_range(&dev, BLADERF_CHANNEL_RX(0), &range),
        bladerf_get_frequency_range(&dev, BLADERF_CHANNEL_RX(0), &range),
    };
    MUTEX_DESTROY(&dev.lock);
    for (size_t i = 0; i < sizeof(statuses) / sizeof(statuses[0]); ++i) {
        if (statuses[i] != BLADERF_ERR_RANGE) {
            fprintf(stderr, "Range query %zu lost callback status\n", i);
            return EXIT_FAILURE;
        }
    }
    if (range != &expected_range || unlocked_callbacks != 0) {
        fprintf(stderr, "%u range callbacks entered without the device lock\n",
                unlocked_callbacks);
        return EXIT_FAILURE;
    }
    puts("Configuration range callbacks hold the device lock");
    return EXIT_SUCCESS;
}
