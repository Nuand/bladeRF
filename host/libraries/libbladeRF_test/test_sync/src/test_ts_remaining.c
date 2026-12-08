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

#include "streaming/sync.c"

int main(void)
{
    struct bladerf_sync sync = { .dev = NULL };
    const struct {
        unsigned int offset;
        unsigned int remaining[2];
    } cases[] = {
        { 600, { 420, 210 } },
        { 0, { 1020, 510 } },
        { 2, { 1018, 509 } },
        { 1018, { 2, 1 } },
        { 1020, { 0, 0 } },
    };

    sync.meta.samples_per_msg = 1020;
    for (unsigned int channels = 1; channels <= 2; ++channels) {
        sync.meta.samples_per_ts = channels;
        for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
            sync.meta.curr_msg_off = cases[i].offset;
            const unsigned int expected = cases[i].remaining[channels - 1];
            const unsigned int actual = ts_remaining(&sync);
            if (actual != expected) {
                fprintf(stderr, "X%u offset %u: %u steps, expected %u\n",
                        channels, cases[i].offset, actual, expected);
                return EXIT_FAILURE;
            }
        }
    }
    puts("PASS: partially consumed X1/X2 timestamp intervals");
    return EXIT_SUCCESS;
}
