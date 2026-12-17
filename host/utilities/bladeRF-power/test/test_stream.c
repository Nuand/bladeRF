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
 *
 * This program is intended to verify that C programs build against
 * libbladeRF without any unintended dependencies.
 */

#include "libbladeRF.h"
#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPECT(expr)                                              \
    do {                                                          \
        if (!(expr)) {                                            \
            printf("\nFailed at line %d: %s\n", __LINE__, #expr); \
            exit(1);                                              \
        }                                                         \
    } while (0)

static const char *scenario;
static bool configured, version_read;
static unsigned calls;
static uint64_t frames;
static bladerf_frequency frequency;
static struct bladerf_gain_cal_tbl table = { .ch = BLADERF_CHANNEL_TX(1) };

int bladerf_open(struct bladerf **dev, const char *selector)
{
    EXPECT(selector != NULL);
    scenario = selector;
    *dev     = (struct bladerf *)&table;
    return 0;
}

void bladerf_close(struct bladerf *dev)
{
    if (strcmp(scenario, "old") == 0) {
        EXPECT(version_read && !configured && calls == 0);
    } else {
        EXPECT(configured && calls > 11);
    }
    printf("\nPower stream checks complete\n");
}

int bladerf_get_devinfo(struct bladerf *dev, struct bladerf_devinfo *info)
{
    memset(info, 0, sizeof(*info));
    return 0;
}

int bladerf_fpga_version(struct bladerf *dev, struct bladerf_version *version)
{
    *version = (struct bladerf_version){ .minor = 16 };
    if (strcmp(scenario, "old") == 0)
        version->minor = 15;
    version_read = true;
    return 0;
}

int bladerf_set_sample_rate(struct bladerf *dev,
                            bladerf_channel ch,
                            bladerf_sample_rate rate,
                            bladerf_sample_rate *actual)
{
    EXPECT(ch == table.ch);
    if (strcmp(scenario, "packed-odd") == 0)
        EXPECT(rate == 1000000);
    else
        EXPECT(rate == 2000000);
    return 0;
}

int bladerf_set_bandwidth(struct bladerf *dev,
                          bladerf_channel ch,
                          bladerf_bandwidth requested,
                          bladerf_bandwidth *actual)
{
    *actual = requested;
    return 0;
}

int bladerf_set_frequency(struct bladerf *dev,
                          bladerf_channel ch,
                          bladerf_frequency value)
{
    EXPECT(ch == table.ch);
    frequency = value;
    return 0;
}

int bladerf_get_frequency(struct bladerf *dev,
                          bladerf_channel ch,
                          bladerf_frequency *value)
{
    *value = frequency;
    return 0;
}

int bladerf_sync_config(struct bladerf *dev,
                        bladerf_channel_layout layout,
                        bladerf_format format,
                        unsigned buffers,
                        unsigned size,
                        unsigned transfers,
                        unsigned timeout)
{
    EXPECT(layout == BLADERF_TX_X1);
    if (strcmp(scenario, "default") == 0) {
        EXPECT(format == BLADERF_FORMAT_SC16_Q11);
    } else {
        EXPECT(version_read && (strcmp(scenario, "packed") == 0 ||
                                strcmp(scenario, "packed-odd") == 0));
        EXPECT(format == BLADERF_FORMAT_SC16_Q11_PACKED);
    }
    configured = true;
    return 0;
}

int bladerf_get_frequency_range(struct bladerf *dev,
                                bladerf_channel ch,
                                const struct bladerf_range **value)
{
    static const struct bladerf_range range = { 47000000, 6000000000LL, 1, 1 };
    *value                                  = &range;
    return 0;
}

int bladerf_get_gain_range(struct bladerf *dev,
                           bladerf_channel ch,
                           const struct bladerf_range **value)
{
    static const struct bladerf_range range = { -24, 66, 1, 1 };
    *value                                  = &range;
    return 0;
}

int bladerf_load_gain_calibration(struct bladerf *dev,
                                  bladerf_channel ch,
                                  const char *path)
{
    EXPECT(ch == table.ch && path && strcmp(path, "fixture.csv") == 0);
    table.file_path = "fixture.tbl";
    table.enabled   = true;
    return 0;
}

int bladerf_set_gain(struct bladerf *dev,
                     bladerf_channel ch,
                     bladerf_gain value)
{
    EXPECT(ch == table.ch && table.enabled && value == 6);
    table.gain_target = value;
    return 0;
}

int bladerf_get_gain(struct bladerf *dev,
                     bladerf_channel ch,
                     bladerf_gain *value)
{
    *value = table.gain_target - 2;
    return 0;
}

int bladerf_get_gain_target(struct bladerf *dev, bladerf_channel ch, int *value)
{
    *value = table.gain_target;
    return 0;
}

int bladerf_get_gain_calibration(struct bladerf *dev,
                                 bladerf_channel ch,
                                 const struct bladerf_gain_cal_tbl **value)
{
    *value = &table;
    return 0;
}

int bladerf_enable_module(struct bladerf *dev, bladerf_channel ch, bool enable)
{
    EXPECT(ch == table.ch && enable);
    return 0;
}

int bladerf_sync_tx(struct bladerf *dev,
                    const void *data,
                    unsigned count,
                    struct bladerf_metadata *meta,
                    unsigned timeout)
{
    static const int16_t iq[] = { 2047, 0, 0, 2047, -2047, 0, 0, -2047 };
    static const int keys[]   = { 'h', 'l',  'f', '9', '2', '5',
                                  'M', '\n', 'i', ERR, 'x', 'q' };
    const int16_t *samples    = data;
    EXPECT(configured && table.gain_target == 6);
    if (strcmp(scenario, "packed-odd") == 0)
        EXPECT(count == 33332);
    else
        EXPECT(count == 2000000 / 30);
    for (unsigned i = 0; i < count; ++i, ++frames) {
        unsigned k = 2 * (frames % 4);
        EXPECT(samples[2 * i] == iq[k] && samples[2 * i + 1] == iq[k + 1]);
    }
    if (calls < 2)
        EXPECT(frequency == 915000000);
    else if (calls < 8)
        EXPECT(frequency == 1815000000);
    else
        EXPECT(frequency == 925000000);
    if (calls >= 9 && calls <= 11) {
        char line[128] = { 0 };
        EXPECT(mvwinnstr(curscr, 2, 0, line, sizeof(line) - 1) != ERR);
        EXPECT((strstr(line, "Gain Calibration Table Info") != NULL) ==
               (calls != 11));
    }
    if (calls < sizeof(keys) / sizeof(keys[0]) && keys[calls] != ERR) {
        EXPECT(ungetch(keys[calls]) == OK);
    }
    ++calls;
    EXPECT(calls <= sizeof(keys) / sizeof(keys[0]) + 1);
    return 0;
}
