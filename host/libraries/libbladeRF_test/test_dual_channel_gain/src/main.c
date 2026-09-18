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

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <libbladeRF.h>

#include "host_config.h"
#include "thread.h"

#define FREQUENCY UINT64_C(5000000000)
#define SAMPLE_RATE 2000000
#define STREAM_BUFFER_SIZE 8192
#define RX_NUM_SAMPLES (1 << 17)
#define TX_NUM_SAMPLES 1000000
#define SETTLING_SAMPLES (1 << 14)
#define NUM_CHANNELS 2
#define NUM_COMPONENTS 2
#define TONE_SAMPLE 2047
#define MINIMUM_POWER_DBFS (-50.0)
#define MAXIMUM_POWER_DELTA_DB 3.0
#define STREAM_TIMEOUT_MS 3500
#define TX_TIMEOUT_MS 10000

#define CHECK_STATUS(operation)                            \
    do {                                                   \
        status = (operation);                              \
        if (status != 0) {                                 \
            fprintf(stderr, "%s failed: %s\n", #operation, \
                    bladerf_strerror(status));             \
            goto out;                                      \
        }                                                  \
    } while (0)

struct tx_context {
    struct bladerf *device;
    int16_t *samples;
    int status;
};

#ifdef _WIN32
static DWORD WINAPI transmit(void *context)
#else
static void *transmit(void *context)
#endif
{
    struct tx_context *tx = context;

    tx->status = bladerf_sync_tx(tx->device, tx->samples,
                                 TX_NUM_SAMPLES * NUM_CHANNELS, NULL,
                                 TX_TIMEOUT_MS);
    return 0;
}

int main(int argc, char *argv[])
{
    struct bladerf *rx = NULL;
    struct bladerf *tx = NULL;
    struct tx_context tx_context;
    THREAD tx_thread = 0;
    int16_t *rx_samples                    = NULL;
    int16_t *tx_samples                    = NULL;
    double accumulated_power[NUM_CHANNELS] = { 0.0, 0.0 };
    double power_dbfs[NUM_CHANNELS];
    double power_delta_db;
    unsigned int channel;
    unsigned int i;
    int cleanup_status;
    int status             = EXIT_FAILURE;
    bool rx_enabled        = false;
    bool tx_enabled        = false;
    bool tx_thread_started = false;

    if (argc != 3) {
        fprintf(stderr, "Usage: %s <receiver> <transmitter>\n", argv[0]);
        return EXIT_FAILURE;
    }

    rx_samples = calloc(RX_NUM_SAMPLES * NUM_CHANNELS * NUM_COMPONENTS,
                        sizeof(rx_samples[0]));
    tx_samples = malloc(TX_NUM_SAMPLES * NUM_CHANNELS * NUM_COMPONENTS *
                        sizeof(tx_samples[0]));
    if (rx_samples == NULL || tx_samples == NULL) {
        perror("malloc");
        goto out;
    }

    for (i = 0; i < TX_NUM_SAMPLES * NUM_CHANNELS * NUM_COMPONENTS; ++i) {
        tx_samples[i] = TONE_SAMPLE;
    }

    CHECK_STATUS(bladerf_open(&rx, argv[1]));
    CHECK_STATUS(bladerf_open(&tx, argv[2]));

    for (channel = 0; channel < NUM_CHANNELS; ++channel) {
        CHECK_STATUS(
            bladerf_set_frequency(rx, BLADERF_CHANNEL_RX(channel), FREQUENCY));
        CHECK_STATUS(bladerf_set_sample_rate(rx, BLADERF_CHANNEL_RX(channel),
                                             SAMPLE_RATE, NULL));
        CHECK_STATUS(bladerf_set_bandwidth(rx, BLADERF_CHANNEL_RX(channel),
                                           SAMPLE_RATE, NULL));
        CHECK_STATUS(bladerf_set_gain_mode(rx, BLADERF_CHANNEL_RX(channel),
                                           BLADERF_GAIN_MGC));
        CHECK_STATUS(bladerf_set_gain(rx, BLADERF_CHANNEL_RX(channel), 30));

        CHECK_STATUS(
            bladerf_set_frequency(tx, BLADERF_CHANNEL_TX(channel), FREQUENCY));
        CHECK_STATUS(bladerf_set_sample_rate(tx, BLADERF_CHANNEL_TX(channel),
                                             SAMPLE_RATE, NULL));
        CHECK_STATUS(bladerf_set_bandwidth(tx, BLADERF_CHANNEL_TX(channel),
                                           SAMPLE_RATE, NULL));
        CHECK_STATUS(bladerf_set_gain(tx, BLADERF_CHANNEL_TX(channel), 0));
    }

    CHECK_STATUS(bladerf_sync_config(rx, BLADERF_RX_X2, BLADERF_FORMAT_SC16_Q11,
                                     16, STREAM_BUFFER_SIZE, 8,
                                     STREAM_TIMEOUT_MS));
    CHECK_STATUS(bladerf_sync_config(tx, BLADERF_TX_X2, BLADERF_FORMAT_SC16_Q11,
                                     16, STREAM_BUFFER_SIZE, 8,
                                     STREAM_TIMEOUT_MS));
    CHECK_STATUS(bladerf_enable_module(tx, BLADERF_CHANNEL_TX(0), true));
    tx_enabled = true;
    CHECK_STATUS(bladerf_enable_module(tx, BLADERF_CHANNEL_TX(1), true));

    tx_context.device  = tx;
    tx_context.samples = tx_samples;
    tx_context.status  = 0;
    status = THREAD_CREATE(&tx_thread, transmit, &tx_context);
    if (status != 0) {
        fprintf(stderr, "TX thread creation failed (%d)\n", status);
        status = EXIT_FAILURE;
        goto out;
    }
    tx_thread_started = true;

    usleep(100000);
    CHECK_STATUS(bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
    rx_enabled = true;
    CHECK_STATUS(bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
    CHECK_STATUS(bladerf_sync_rx(rx, rx_samples,
                                 RX_NUM_SAMPLES * NUM_CHANNELS, NULL,
                                 STREAM_TIMEOUT_MS));

    status            = THREAD_JOIN(tx_thread, NULL);
    tx_thread_started = false;
    if (status != 0) {
        fprintf(stderr, "TX thread join failed (%d)\n", status);
        status = EXIT_FAILURE;
        goto out;
    }
    if (tx_context.status != 0) {
        fprintf(stderr, "bladerf_sync_tx failed: %s\n",
                bladerf_strerror(tx_context.status));
        status = tx_context.status;
        goto out;
    }

    for (i = SETTLING_SAMPLES; i < RX_NUM_SAMPLES; ++i) {
        for (channel = 0; channel < NUM_CHANNELS; ++channel) {
            size_t offset     = NUM_COMPONENTS * (NUM_CHANNELS * i + channel);
            double in_phase   = rx_samples[offset];
            double quadrature = rx_samples[offset + 1];

            accumulated_power[channel] +=
                in_phase * in_phase + quadrature * quadrature;
        }
    }

    for (channel = 0; channel < NUM_CHANNELS; ++channel) {
        double mean_square =
            accumulated_power[channel] /
            ((RX_NUM_SAMPLES - SETTLING_SAMPLES) * NUM_COMPONENTS);

        if (mean_square < 1.0) {
            mean_square = 1.0;
        }
        power_dbfs[channel] =
            10.0 * log10(mean_square / (TONE_SAMPLE * TONE_SAMPLE));
    }

    power_delta_db = fabs(power_dbfs[0] - power_dbfs[1]);
    printf("RX1 average power=%.2f dBFS; RX2 average power=%.2f dBFS; "
           "delta=%.2f dB\n",
           power_dbfs[0], power_dbfs[1], power_delta_db);
    fflush(stdout);

    status = EXIT_SUCCESS;
    if (power_dbfs[0] < MINIMUM_POWER_DBFS ||
        power_dbfs[1] < MINIMUM_POWER_DBFS) {
        fprintf(stderr, "Tones were not detected on both RX channels\n");
        status = EXIT_FAILURE;
    } else if (power_delta_db > MAXIMUM_POWER_DELTA_DB) {
        fprintf(stderr, "RX channel average powers differ by more than 3 dB\n");
        status = EXIT_FAILURE;
    }

out:
    if (tx_thread_started) {
        cleanup_status = THREAD_JOIN(tx_thread, NULL);
        if (cleanup_status != 0) {
            fprintf(stderr, "TX thread join failed (%d)\n", cleanup_status);
            status = EXIT_FAILURE;
        }
    }
#ifdef _WIN32
    if (tx_thread != NULL) {
        CloseHandle(tx_thread);
    }
#endif
    if (rx_enabled) {
        cleanup_status =
            bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), false);
        if (cleanup_status != 0) {
            fprintf(stderr, "Failed to disable RX: %s\n",
                    bladerf_strerror(cleanup_status));
            status = EXIT_FAILURE;
        }
    }
    if (tx_enabled) {
        cleanup_status =
            bladerf_enable_module(tx, BLADERF_CHANNEL_TX(0), false);
        if (cleanup_status != 0) {
            fprintf(stderr, "Failed to disable TX: %s\n",
                    bladerf_strerror(cleanup_status));
            status = EXIT_FAILURE;
        }
    }
    bladerf_close(tx);
    bladerf_close(rx);
    free(tx_samples);
    free(rx_samples);
    return status;
}
