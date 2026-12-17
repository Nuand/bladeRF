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
#include <libbladeRF.h>
#include "thread.h"

static unsigned attempts, fail_at, joined;
static bladerf_loopback loopback;

#undef THREAD_CREATE
#undef THREAD_JOIN
#define THREAD_CREATE(t, fn, arg) ((void)(fn), ++attempts == fail_at ? EAGAIN : 0)
#define THREAD_JOIN(t, value) (++joined)
#define bladerf_set_loopback(dev, mode) (loopback = (mode), 0)
#include "test_threads.c"

DECLARE_TEST_CASE(xb200);
const struct test_case test_case_gain = { .name = "gain" };
const struct test_case test_case_bandwidth = { .name = "bandwidth" };
const struct test_case test_case_frequency = { .name = "frequency" };
const struct test_case test_case_correction = { .name = "correction" };

failure_count test_xb200(struct bladerf *dev, struct app_params *p, bool quiet)
{
    abort();
}

int main(void)
{
    unsigned failures = 0;
    for (fail_at = 1; fail_at <= 2; ++fail_at) {
        struct app_params params = { .fast_test = true };
        attempts = joined = 0;
        loopback = BLADERF_LB_FIRMWARE;
        const failure_count result = test_threads(NULL, &params, true);
        printf("failed launch %u, reported %zu, expected 1\n", fail_at, result);
        failures += attempts != fail_at || joined != fail_at - 1 || result != 1 ||
                    params.module_enabled || loopback != BLADERF_LB_NONE;
    }
    return failures != 0;
}
