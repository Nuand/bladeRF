/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2014 Nuand LLC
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
#include "host_config.h"
#include "test_ctrl.h"
#include <inttypes.h>

DECLARE_TEST_CASE(samplerate);


static int set_and_check(struct bladerf *dev,
                         bladerf_channel ch,
                         bladerf_sample_rate rate)
{
    static bladerf_sample_rate samplerate_hist[5];
    static const int HIST_LEN = sizeof(samplerate_hist)/sizeof(samplerate_hist[0]);
    bladerf_sample_rate actual, readback;
    int status;

    // Shift the history buffer to the right and
    // prepend the current rate
    for (int i = HIST_LEN - 1; i > 0; i--) {
        samplerate_hist[i] = samplerate_hist[i-1];
    }
    samplerate_hist[0] = rate;

    status = bladerf_set_sample_rate(dev, ch, rate, &actual);
    if (status != 0) {
        PR_ERROR("Failed to set sample rate to %uHz\n", rate);
        printf("Sample rate history:\n");
        for (int i = 0; i < HIST_LEN; i++) {
            printf("[%i] %u\n", i, samplerate_hist[i]);
        }

        return status;
    }

    status = bladerf_get_sample_rate(dev, ch, &readback);
    if (status != 0) {
        PR_ERROR("Failed to read back sample rate: %s\n",
                 bladerf_strerror(status));
        return status;
    }

    return 0;
}

static int set_and_check_rational(struct bladerf *dev,
                                  bladerf_channel ch,
                                  struct bladerf_rational_rate *rate,
                                  bool check_reapplication)
{
    struct bladerf_rational_rate actual, readback, reapplied;
    int status;

    status = bladerf_set_rational_sample_rate(dev, ch, rate, &actual);
    if (status != 0) {
        PR_ERROR("Failed to set rational sample rate: %s\n",
                 bladerf_strerror(status));
        return status;
    }

    status = bladerf_get_rational_sample_rate(dev, ch, &readback);
    if (status != 0) {
        PR_ERROR("Failed to read back rational sample rate: %s\n",
                 bladerf_strerror(status));
        return status;
    }

    if (actual.integer != readback.integer || actual.num != readback.num ||
        actual.den != readback.den) {
        PR_ERROR("Readback mismatch:\n"
                 " actual:   int=%" PRIu64 " num=%" PRIu64 " den=%" PRIu64 "\n"
                 "  readback: int=%" PRIu64 " num=%" PRIu64 " den=%" PRIu64
                 "\n",
                 actual.integer, actual.num, actual.den, readback.integer,
                 readback.num, readback.den);

        status = BLADERF_ERR_UNEXPECTED;
        return status;
    }

    if (!check_reapplication) {
        return 0;
    }

    status = bladerf_set_rational_sample_rate(dev, ch, &actual, &reapplied);
    if (status != 0) {
        PR_ERROR("Failed to reapply rational sample rate: %s\n",
                 bladerf_strerror(status));
        return status;
    }

    if (actual.integer != reapplied.integer || actual.num != reapplied.num ||
        actual.den != reapplied.den) {
        PR_ERROR("Reapplied sample rate mismatch:\n"
                 "    actual: int=%" PRIu64 " num=%" PRIu64 " den=%" PRIu64
                 "\n"
                 " reapplied: int=%" PRIu64 " num=%" PRIu64 " den=%" PRIu64
                 "\n",
                 actual.integer, actual.num, actual.den, reapplied.integer,
                 reapplied.num, reapplied.den);

        status = BLADERF_ERR_UNEXPECTED;
        return status;
    }

    return 0;
}

static failure_count sweep_samplerate(struct bladerf *dev,
                                      struct app_params *p,
                                      bladerf_channel ch,
                                      bool quiet,
                                      bladerf_sample_rate min,
                                      bladerf_sample_rate max)
{
    bladerf_sample_rate const inc = (p->fast_test) ? 10e6 : 10000;

    bladerf_sample_rate rate;
    size_t n;
    failure_count failures = 0;
    int status;

    for (rate = min, n = 0; rate <= max; rate += inc, n++) {
        status = set_and_check(dev, ch, rate);
        if (status != 0) {
            failures++;
        } else if (n % 50 == 0) {
            PRINT("\r  Sample rate currently set to %-10u Hz...", rate);
            fflush(stdout);
        }
    }

    PRINT("\n");
    fflush(stdout);
    return failures;
}

static failure_count random_samplerates(struct bladerf *dev,
                                        struct app_params *p,
                                        bladerf_channel ch,
                                        bool quiet,
                                        bladerf_sample_rate min,
                                        bladerf_sample_rate max)
{
    size_t const iterations = (p->fast_test) ? 25 : 2500;

    bladerf_sample_rate rate;
    size_t i, n;
    failure_count failures = 0;
    int status;

    for (i = n = 0; i < iterations; i++, n++) {
        bladerf_sample_rate const mod = max - min + 1;

        randval_update(&p->randval_state);

        rate = min + (p->randval_state % mod);
        assert(rate <= max);

        status = set_and_check(dev, ch, rate);
        if (status != 0) {
            failures++;
        } else if (n % 50 == 0) {
            PRINT("\r  Sample rate currently set to %-10u Hz...", rate);
            fflush(stdout);
        }
    }

    PRINT("\n");
    fflush(stdout);
    return failures;
}

static failure_count random_rational_samplerates(struct bladerf *dev,
                                                 struct app_params *p,
                                                 bladerf_channel ch,
                                                 bool quiet,
                                                 bladerf_sample_rate min,
                                                 bladerf_sample_rate max)
{
    size_t const iterations = (p->fast_test) ? 25 : 2500;

    struct bladerf_rational_rate rate;
    size_t i, n;
    unsigned failures = 0;
    int status;

    for (i = n = 0; i < iterations; i++, n++) {
        size_t const mod = max - min;

        randval_update(&p->randval_state);
        rate.integer = min + (p->randval_state % mod);

        if (rate.integer < min) {
            rate.integer = min;
        } else if (rate.integer > max) {
            rate.integer = max;
        }

        if (rate.integer != max) {
            randval_update(&p->randval_state);
            rate.num = (p->randval_state % max);

            randval_update(&p->randval_state);
            rate.den = (p->randval_state % max);

            if (0 == rate.den) {
                rate.den = 1;
            }

            while ((rate.num / rate.den) > max) {
                rate.num /= 2;
            }

            while ((1 + rate.integer + (rate.num / rate.den)) > max) {
                rate.num /= 2;
            }

        } else {
            rate.num = 0;
            rate.den = 1;
        }

        status = set_and_check_rational(dev, ch, &rate, false);
        if (status != 0) {
            failures++;
        } else if (n % 50 == 0) {
            PRINT("\r  Sample rate currently set to %-10" PRIu64 " %-10" PRIu64
                  "/%-10" PRIu64 " Hz...",
                  rate.integer, rate.num, rate.den);
            fflush(stdout);
        }
    }

    PRINT("\n");
    fflush(stdout);
    return failures;
}

failure_count test_samplerate(struct bladerf *dev,
                              struct app_params *p,
                              bool quiet)
{
    struct bladerf_rational_rate issue_427_rate = {
        .integer = 9142857,
        .num = 1428,
        .den = 10000,
    };
    failure_count failures = 0;
    int status;

    bladerf_direction dir;

    PRINT("%s: Testing rational sample rate idempotence...\n", __FUNCTION__);
    status = set_and_check_rational(dev, BLADERF_CHANNEL_RX(0),
                                    &issue_427_rate, true);
    if (status != 0) {
        failures++;
        goto restore;
    }

    FOR_EACH_DIRECTION(dir)
    {
        size_t i;
        bladerf_channel ch;

        FOR_EACH_CHANNEL(dir, 1, i, ch)
        {
            struct bladerf_range const *range;
            bladerf_sample_rate min, max;

            PRINT("%s: Testing %s...\n", __FUNCTION__, direction2str(dir));

            status = bladerf_get_sample_rate_range(dev, ch, &range);
            if (status < 0) {
                PR_ERROR("Failed to get %s sample rate range: %s\n",
                         direction2str(dir), bladerf_strerror(status));
                return status;
            };

            min = (bladerf_sample_rate)(range->min * range->scale);
            max = (bladerf_sample_rate)(range->max * range->scale);

            PRINT("%s: %s range: %u to %u\n", __FUNCTION__, direction2str(dir),
                  min, max);

            PRINT("%s: Sweeping %s sample rates...\n", __FUNCTION__,
                  direction2str(dir));
            failures += sweep_samplerate(dev, p, ch, quiet, min, max);

            PRINT("%s: Applying random %s sample rates...\n", __FUNCTION__,
                  direction2str(dir));
            failures += random_samplerates(dev, p, ch, quiet, min, max);

            PRINT("%s: Applying random %s rational sample rates...\n",
                  __FUNCTION__, direction2str(dir));
            failures +=
                random_rational_samplerates(dev, p, ch, quiet, min, max);
        }
    }

restore:
    /* Restore the device back to a sane default sample rate, as not to
     * interfere with later tests */
    FOR_EACH_DIRECTION(dir)
    {
        size_t i;
        bladerf_channel ch;

        FOR_EACH_CHANNEL(dir, 1, i, ch)
        {
            failures += set_and_check(dev, ch, DEFAULT_SAMPLERATE);
        }
    }

    return failures;
}
