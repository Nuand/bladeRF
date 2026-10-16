/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2015 Nuand LLC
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

#include <getopt.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <signal.h>
#include <libbladeRF.h>
#include "conversions.h"
#include "host_config.h"

#define VERBOSITY BLADERF_LOG_LEVEL_INFO

#define BUF_LEN    4096
#define TIMEOUT_MS 2500

#define ITERATIONS 10000

/* Dwell time at each frequency (us) */
#define DWELL_TIME_US 0

typedef struct {
    bladerf_frequency f;
    struct bladerf_quick_tune qt;
} freq;

/* Pick the frequency around which each hop frequency will be computed
 * Select this to ensure hops cross a high/low band boundary */
#define BLADERF1_CENTER_FREQ ((bladerf_frequency) 1.500e9)
#define BLADERF2_CENTER_FREQ ((bladerf_frequency) 3.000e9)

/* Number of hop frequencies to generate */
#define NUM_FREQS            16

#define BLADERF2_QUICK_TUNE_PROFILES 256

#define CHECK_STATUS(fn)                                                   \
    do {                                                                   \
        status = (fn);                                                     \
        if (status != 0) {                                                 \
            fprintf(stderr, "%s failed: %s\n", #fn,                      \
                    bladerf_strerror(status));                             \
            goto out;                                                      \
        }                                                                  \
    } while (0)

#define CHECK_EXPECTED_STATUS(fn, expected)                                \
    do {                                                                   \
        status = (fn);                                                     \
        if (status != (expected)) {                                        \
            fprintf(stderr, "%s returned %s instead of %s\n", #fn,       \
                    bladerf_strerror(status), bladerf_strerror(expected)); \
            status = BLADERF_ERR_UNEXPECTED;                               \
            goto out;                                                      \
        }                                                                  \
    } while (0)

/* Spacing between hop frequencies */
#define FREQ_INCREMENT       ((bladerf_frequency) 0.500e6)

bool is_running = true;

void sig_handler(int signo)
{
    if (signo == SIGINT) {
        fprintf(stderr, "received SIGINT\n");
        if (!is_running) {
            fprintf(stderr, "received another SIGINT, aborting\n");
            abort();
        }
        is_running = false;
    }
}

int run_test(struct bladerf *dev, uint32_t iterations, bool test_update)
{
    const char *board_name;
    int status;
    freq freqs[NUM_FREQS];
    //int hopseq[] = {7, 2, 14, 1, 11, 15, 3, 5, 12, 13, 0, 4, 6, 8, 9, 10};
    int hopseq[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    int16_t *samples = NULL;
    int16_t tone[] = { 2047, 0, 0, 2047, -2047, 0, 0, -2047 };
    unsigned int i, f;
    bladerf_frequency center_freq;

    samples = malloc(2 * BUF_LEN * sizeof(samples[0]));
    if (samples == NULL) {
        perror("malloc");
        return BLADERF_ERR_MEM;
    }

    /* Send a carrier tone at one quarter of the sample rate */
    for (i = 0; i < (2 * BUF_LEN); i++) {
        samples[i] = tone[i % ARRAY_SIZE(tone)];
    }

    status = bladerf_sync_config(dev, BLADERF_TX_X1,
                                 BLADERF_FORMAT_SC16_Q11,
                                 16, 4096, 8, TIMEOUT_MS);
    if (status != 0) {
        fprintf(stderr, "Failed to initialize sync i/f: %s\n",
                bladerf_strerror(status));
        goto out;
    }

    board_name = bladerf_get_board_name(dev);

    if (strcmp(board_name, "bladerf1") == 0) {
        center_freq = BLADERF1_CENTER_FREQ;
    } else if (strcmp(board_name, "bladerf2") == 0) {
        center_freq = BLADERF2_CENTER_FREQ;
    } else {
        fprintf(stderr, "Unknown board name: %s\n", board_name);
        goto out;
    }

    /* Calculate the hop frequencies */
    printf("Hop Set:\n");
    for( f = 0; f < NUM_FREQS; f++ ) {
        if( f < (NUM_FREQS/2) ) {
            freqs[f].f = center_freq - ((NUM_FREQS/2)*FREQ_INCREMENT) +
                (f*FREQ_INCREMENT);
        } else {
            freqs[f].f = center_freq + ((f-(NUM_FREQS/2)+1)*FREQ_INCREMENT);
        }
        printf("freq[%2u]=%" PRIu64 "\n", f, freqs[f].f);
    }

    /* Get the quick tune data */
    for( f = 0; f < NUM_FREQS; f++ ) {
        if (!is_running) {
            fprintf(stderr, "Stopping test...\n");
            status = 0;
            goto out;
        }

        status = bladerf_set_frequency(dev, BLADERF_CHANNEL_TX(0), freqs[f].f);
        if (status != 0) {
            fprintf(stderr, "Failed to set frequency to %" PRIu64 ": %s\n",
                    freqs[f].f, bladerf_strerror(status));
            goto out;
        }

        status = bladerf_get_quick_tune(dev, BLADERF_CHANNEL_TX(0),
                                        &freqs[f].qt);
        if (status != 0) {
            fprintf(stderr, "Failed to get quick tune %u: %s\n",
                    f, bladerf_strerror(status));
            goto out;
        }
    }

    if (test_update) {
#if LIBBLADERF_API_VERSION >= 0x02070000
        struct bladerf_quick_tune original = freqs[0].qt;
        struct bladerf_quick_tune other = freqs[1].qt;
        struct bladerf_quick_tune invalid;
        struct bladerf_quick_tune extra;
        struct bladerf_quick_tune rx_profile;
        bladerf_timestamp timestamp;
        unsigned int actual;

        if (strcmp(board_name, "bladerf2") != 0) {
            fprintf(stderr, "Quick-tune update test requires bladeRF 2.\n");
            status = BLADERF_ERR_UNSUPPORTED;
            goto out;
        }

        CHECK_STATUS(bladerf_set_sample_rate(dev, BLADERF_CHANNEL_TX(0),
                                             2000000, &actual));
        CHECK_STATUS(bladerf_set_gain(dev, BLADERF_CHANNEL_TX(0), 30));
        CHECK_STATUS(bladerf_set_frequency(dev, BLADERF_CHANNEL_TX(0),
                                           freqs[NUM_FREQS - 1].f));
        CHECK_STATUS(bladerf_update_quick_tune(dev, BLADERF_CHANNEL_TX(0),
                                               &freqs[0].qt));

        if (freqs[0].qt.nios_profile != original.nios_profile ||
            freqs[0].qt.rffe_profile != original.rffe_profile ||
            (freqs[0].qt.port == original.port &&
             freqs[0].qt.spdt == original.spdt)) {
            fprintf(stderr, "Quick-tune update did not preserve its index "
                            "and refresh its RF path.\n");
            status = BLADERF_ERR_UNEXPECTED;
            goto out;
        }

        CHECK_STATUS(bladerf_set_frequency(dev, BLADERF_CHANNEL_TX(0),
                                           freqs[0].f));
        CHECK_STATUS(bladerf_update_quick_tune(dev, BLADERF_CHANNEL_TX(0),
                                               &freqs[0].qt));
        CHECK_STATUS(bladerf_schedule_retune(dev, BLADERF_CHANNEL_TX(0),
                                             BLADERF_RETUNE_NOW, 0,
                                             &freqs[0].qt));
        CHECK_STATUS(bladerf_schedule_retune(dev, BLADERF_CHANNEL_TX(0),
                                             BLADERF_RETUNE_NOW, 0, &other));
        CHECK_STATUS(bladerf_get_timestamp(dev, BLADERF_TX, &timestamp));
        CHECK_STATUS(bladerf_schedule_retune(dev, BLADERF_CHANNEL_TX(0),
                                             timestamp + 200000, 0,
                                             &freqs[0].qt));
        CHECK_STATUS(bladerf_schedule_retune(dev, BLADERF_CHANNEL_TX(0),
                                             timestamp + 400000, 0, &other));
        CHECK_STATUS(bladerf_cancel_scheduled_retunes(
            dev, BLADERF_CHANNEL_TX(0)));

        for (f = NUM_FREQS; f < BLADERF2_QUICK_TUNE_PROFILES; f++) {
            CHECK_STATUS(bladerf_get_quick_tune(dev, BLADERF_CHANNEL_TX(0),
                                                &extra));
        }

        CHECK_EXPECTED_STATUS(
            bladerf_update_quick_tune(dev, BLADERF_CHANNEL_TX(0), &freqs[0].qt),
            BLADERF_ERR_INVAL);
        CHECK_STATUS(bladerf_set_frequency(dev, BLADERF_CHANNEL_TX(0),
                                           freqs[0].f));
        CHECK_STATUS(bladerf_update_quick_tune(dev, BLADERF_CHANNEL_TX(0),
                                               &freqs[0].qt));
        CHECK_EXPECTED_STATUS(
            bladerf_get_quick_tune(dev, BLADERF_CHANNEL_TX(0), &extra),
            BLADERF_ERR_UNEXPECTED);

        invalid = freqs[0].qt;
        invalid.nios_profile = BLADERF2_QUICK_TUNE_PROFILES;
        CHECK_EXPECTED_STATUS(
            bladerf_update_quick_tune(dev, BLADERF_CHANNEL_TX(0), &invalid),
            BLADERF_ERR_INVAL);

        invalid = freqs[0].qt;
        invalid.rffe_profile++;
        CHECK_EXPECTED_STATUS(
            bladerf_update_quick_tune(dev, BLADERF_CHANNEL_TX(0), &invalid),
            BLADERF_ERR_INVAL);

        CHECK_STATUS(bladerf_get_quick_tune(dev, BLADERF_CHANNEL_RX(0),
                                            &rx_profile));
        CHECK_STATUS(bladerf_update_quick_tune(dev, BLADERF_CHANNEL_RX(0),
                                               &rx_profile));
        CHECK_EXPECTED_STATUS(
            bladerf_update_quick_tune(dev, BLADERF_CHANNEL_RX(0),
                                      &freqs[0].qt),
            BLADERF_ERR_INVAL);
        CHECK_EXPECTED_STATUS(
            bladerf_update_quick_tune(dev, BLADERF_CHANNEL_TX(0), NULL),
            BLADERF_ERR_INVAL);

        if (iterations > 0) {
            CHECK_STATUS(bladerf_set_frequency(dev, BLADERF_CHANNEL_TX(0),
                                               freqs[NUM_FREQS - 1].f));
            CHECK_STATUS(bladerf_update_quick_tune(
                dev, BLADERF_CHANNEL_TX(0), &freqs[0].qt));
        }

        printf("Quick-tune update checks passed.\n");
        status = 0;
#else
        fprintf(stderr, "Quick-tune profile refresh is unavailable.\n");
        status = BLADERF_ERR_UNSUPPORTED;
        goto out;
#endif
    }

    /* Enable and run! */

    status = bladerf_enable_module(dev, BLADERF_CHANNEL_TX(0), true);
    if (status != 0) {
        fprintf(stderr, "Failed to enable module: %s\n",
                bladerf_strerror(status));
        goto out;
    }

    for (i = 0; i < iterations; i++) {
        for( f = 0; f < NUM_FREQS; f++ ) {
            unsigned int profile = hopseq[f];

            if (test_update) {
                profile = 0;
            }

            if (!is_running) {
                fprintf(stderr, "Stopping test...\n");
                status = 0;
                goto out;
            }

            if( DWELL_TIME_US > 999999 ) {
                printf("hopseq[%u] = %u\n", f, profile);

                if (strcmp(board_name, "bladerf2") == 0) {
                    printf("nios_profile = %u, rffe_profile = %u\n",
                           freqs[profile].qt.nios_profile,
                           freqs[profile].qt.rffe_profile);
                }
            }

            status = bladerf_schedule_retune(dev, BLADERF_CHANNEL_TX(0),
                                             BLADERF_RETUNE_NOW, 0,
                                             &freqs[profile].qt);

            if (status != 0) {
                fprintf(stderr, "Failed to perform quick tune to index %u: "
                        "%s\n", profile, bladerf_strerror(status));
                goto out;
            }

            status = bladerf_sync_tx(dev, samples, BUF_LEN, NULL, 3500);
            if (status != 0) {
                fprintf(stderr, "Failed to TX data: %s\n",
                        bladerf_strerror(status));
                goto out;
            }

            usleep(DWELL_TIME_US);
        }
    }

out:
    free(samples);
    bladerf_enable_module(dev, BLADERF_CHANNEL_TX(0), false);
    return status;
}

#define OPTARG "i:d:v:uh"
static struct option long_options[] = {
    { "iterations", required_argument,  NULL,   'i' },
    { "device",     required_argument,  NULL,   'd' },
    { "verbosity",  required_argument,  NULL,   'v' },
    { "test-update", no_argument,        NULL,   'u' },
    { "help",       no_argument,        NULL,   'h' },
    { NULL,         0,                  NULL,   0   },
};

int main(int argc, char *argv[])
{
    int status;
    int opt = 0;
    int opt_ind = 0;
    uint32_t iterations = ITERATIONS;
    bool ok;
    struct bladerf *dev = NULL;
    bladerf_log_level log_level;
    const char *devstr = NULL;
    bool test_update = false;

    while (opt != -1) {
        opt = getopt_long(argc, argv, OPTARG, long_options, &opt_ind);

        switch (opt) {
            case 'i':
                iterations = str2uint(optarg, 0, UINT32_MAX, &ok);
                if (!ok) {
                    fprintf(stderr, "Iterations arg invalid: %s\n", optarg);
                    return EXIT_FAILURE;
                }
                break;

            case 'd':
                devstr = optarg;
                printf("devstr: %s\n", devstr);
                break;

            case 'v':
                log_level = str2loglevel(optarg, &ok);
                if (!ok) {
                    fprintf(stderr, "Invalid log level: %s\n", optarg);
                    return EXIT_FAILURE;
                }
                bladerf_log_set_verbosity(log_level);
                break;

            case 'u':
                test_update = true;
                break;

            case 'h':
                printf("TX a tone across %d frequencies.\n", NUM_FREQS);
                printf("  -d, --device <str>    Specify device to open.\n");
                printf("  -v, --verbosity <l>   Set libbladeRF verbosity level.\n");
                printf("  -u, --test-update     Test in-place profile updates.\n");
                printf("  -h, --help            Show this text.\n");
                printf("\n");
                return EXIT_SUCCESS;

            default:
                break;
        }
    }

    if (signal(SIGINT, sig_handler) == SIG_ERR) {
        fprintf(stderr, "Unable to catch SIGINT signals\n");
    }

    bladerf_log_set_verbosity(VERBOSITY);

    status = bladerf_open(&dev, devstr);
    if (status != 0) {
        fprintf(stderr, "Unable to open device: %s\n",
                bladerf_strerror(status));
        return status;
    }

    printf("Iterations: %d\n", iterations);
    status = run_test(dev, iterations, test_update);

    bladerf_close(dev);
    return status;
}
