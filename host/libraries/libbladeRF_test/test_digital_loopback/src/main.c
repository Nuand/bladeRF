/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2017-2018 Nuand LLC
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
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "conversions.h"
#include "log.h"
#include "test_common.h"
#include <libbladeRF.h>
#include "async.h"
#include "thread.h"
#include "helpers/timeout.h"

/******************************************************************************
 * Type definitions
 ******************************************************************************/

enum data_mode { DATA_CONSTANT, DATA_COUNTING, DATA_RANDOM };
enum loopback_mode { LOOPBACK_FW, LOOPBACK_FPGA, LOOPBACK_RFIC };

struct tx_buffer_state {
    struct bladerf_stream *rx_stream;
    bool awaiting_rx_enable;
    void **buffers;
    unsigned int idx;
    unsigned int num;
    uint64_t rand_state;
    int16_t i_count, q_count;
    enum data_mode mode;
    enum loopback_mode lb_mode;
};

struct rx_buffer_state {
    bool tx_thread_ready;
    void **buffers;
    unsigned int idx;
    unsigned int num;
    uint64_t rand_state;
    int16_t i_count, q_count;
    enum data_mode mode;
    enum loopback_mode lb_mode;
    size_t max_count;
    bool aligned;
};

/******************************************************************************
 * Constants
 ******************************************************************************/

static uint16_t CONSTANT_PATTERN_I = 0x2ee;
static uint16_t CONSTANT_PATTERN_Q = 0x2cc;

static int16_t const SAMPLE_MAX = 2047;

static size_t const NUM_BUFFERS = 256;
static size_t const BUFFER_SIZE = 32 * 1024;
static size_t const MAX_ERRORS  = 16;

static unsigned int const NUM_TRANSFERS = 32;

static struct option const long_options[] = {
    { "device", required_argument, NULL, 'd' },
    { "loopback", required_argument, NULL, 'l' },
    { "samplerate", required_argument, 0, 's' },
    { "bitmode", required_argument, NULL, 'b' },
    { "count", required_argument, 0, 'c' },
    { "data", required_argument, NULL, 'D' },
    { "help", no_argument, NULL, 'h' },
    { "verbosity", required_argument, 0, 1 },
    { "lib-verbosity", required_argument, 0, 2 },
    { NULL, 0, NULL, 0 },
};

static struct numeric_suffix const count_suffixes[] = {
    { "K", 1000 }, { "M", 1000000 }, { "G", 1000000000 },
};

static size_t const num_count_suffixes =
    sizeof(count_suffixes) / sizeof(count_suffixes[0]);

/******************************************************************************
 * Globals
 ******************************************************************************/

static bool do_shutdown    = false;
static uint64_t good_count = 0;
static uint64_t bad_count  = 0;
static int tx_status = 0;
static int rx_status = 0;

/******************************************************************************
 * TX Sample Generation
 ******************************************************************************/

void *tx_callback(struct bladerf *dev,
                  struct bladerf_stream *stream,
                  struct bladerf_metadata *meta,
                  void *samples,
                  size_t num_samples,
                  void *user_data)
{
    struct tx_buffer_state *state = user_data;

    uint16_t *buf;
    uint64_t value;
    uint16_t i_val = 0;
    uint16_t q_val = 0;
    size_t i;

    if (meta->status &
        (BLADERF_META_STATUS_OVERRUN | BLADERF_META_STATUS_UNDERRUN)) {
        log_critical("TX over/under flow detected, stopping.\n");
        return BLADERF_STREAM_SHUTDOWN;
    }

    if (samples != NULL && state->awaiting_rx_enable) {
        MUTEX_LOCK(&state->rx_stream->lock);
        state->awaiting_rx_enable = false;
        COND_BROADCAST(&state->rx_stream->stream_started);
        MUTEX_UNLOCK(&state->rx_stream->lock);
    }

    buf = samples;
    if (buf == NULL) {
        buf = state->buffers[state->idx];
        state->idx = (state->idx + 1) % state->num;
    }

    /* The AD9361 tends to swap channels when loopbacking */
    size_t skip_by = (LOOPBACK_RFIC == state->lb_mode) ? 4 : 2;
    int16_t sample_max = SAMPLE_MAX;
    if (stream->format == BLADERF_FORMAT_SC8_Q7) {
        sample_max = INT8_MAX;
    }

    for (i = 0; i < 2 * num_samples; i += skip_by) {
        switch (state->mode) {
            case DATA_CONSTANT:
                i_val = CONSTANT_PATTERN_I;
                q_val = CONSTANT_PATTERN_Q;
                break;

            case DATA_RANDOM:
                value = randval_update(&state->rand_state);
                i_val = (value >> 32) & 0x3ff;
                q_val = value & 0x3ff;
                break;

            case DATA_COUNTING:
                i_val = state->i_count++;
                q_val = state->q_count--;

                if (state->i_count > sample_max) {
                    state->i_count = -sample_max;
                }

                if (state->q_count < -sample_max) {
                    state->q_count = sample_max;
                }

                break;
        }

        if (stream->format == BLADERF_FORMAT_SC8_Q7) {
            ((int8_t *)buf)[i]     = i_val;
            ((int8_t *)buf)[i + 1] = q_val;

            if (skip_by == 4) {
                ((int8_t *)buf)[i + 2] = i_val;
                ((int8_t *)buf)[i + 3] = q_val;
            }

        } else {
            buf[i]     = i_val;
            buf[i + 1] = q_val;

            if (skip_by == 4) {
                buf[i + 2] = i_val;
                buf[i + 3] = q_val;
            }
        }
    }

    if (do_shutdown) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    return buf;
}

static int wait_for_start_signal(struct bladerf_stream *stream,
                                 const struct timespec *deadline)
{
    unsigned int remaining;
    int status = remaining_timeout_ms(deadline, &remaining);
    if (status == 0) {
        status = COND_TIMED_WAIT(&stream->stream_started, &stream->lock,
                                 remaining);
    }
    if (status > 0) {
        status = remaining_timeout_ms(deadline, &remaining);
        if (status == 0) {
            status = BLADERF_ERR_UNEXPECTED;
        }
    }
    return status;
}

void *tx_streamer(void *context)
{
    struct bladerf_stream *tx_stream = context;
    struct tx_buffer_state *state = tx_stream->user_data;
    struct bladerf_stream *rx_stream = state->rx_stream;
    struct timespec deadline;
    int status = populate_abs_timeout(&deadline, 1000);

    MUTEX_LOCK(&rx_stream->lock);
    while (rx_stream->state == STREAM_IDLE && status == 0) {
        status = wait_for_start_signal(rx_stream, &deadline);
    }
    if (rx_stream->state != STREAM_RUNNING) {
        if (rx_stream->error_code != 0) {
            status = rx_stream->error_code;
        } else if (status == 0) {
            status = BLADERF_ERR_TIMEOUT;
        }
    }
    if (status != 0) {
        tx_status = status;
        do_shutdown = true;
        COND_BROADCAST(&rx_stream->stream_started);
    }
    MUTEX_UNLOCK(&rx_stream->lock);
    if (status != 0) {
        return NULL;
    }

    status = bladerf_stream(tx_stream, BLADERF_TX_X1);
    tx_status = status;
    if (status < 0) {
        log_error("tx bladerf_stream(): %s\n", bladerf_strerror(status));
        MUTEX_LOCK(&rx_stream->lock);
        do_shutdown = true;
        COND_BROADCAST(&rx_stream->stream_started);
        MUTEX_UNLOCK(&rx_stream->lock);
        return NULL;
    }

    log_info("TX stream exited.\n");

    return NULL;
}

/******************************************************************************
 * RX Sample Processing
 ******************************************************************************/

bool check_rx(uint16_t *buf, size_t i, uint16_t expected_i, uint16_t expected_q, bladerf_format fmt)
{
    static size_t error_dump    = 0;
    static bool error_throttled = false;
    uint16_t actual_i;
    uint16_t actual_q;
    if (fmt == BLADERF_FORMAT_SC8_Q7) {
        actual_i = ((uint8_t *)buf)[i];
        actual_q = ((uint8_t *)buf)[i + 1];
        expected_i = (uint8_t)expected_i;
        expected_q = (uint8_t)expected_q;
    } else {
        actual_i = buf[i];
        actual_q = buf[i + 1];
    }

    // Reset error throttling
    if (0 == i) {
        error_throttled = false;
        error_dump      = 0;
    }

    log_verbose("checking: sample %6d expect %04x,%04x got "
                "%04x,%04x\n",
                i / 2, expected_i, expected_q, actual_i, actual_q);

    if (actual_i == expected_i && actual_q == expected_q) {
        return true;
    } else {
        if (!error_throttled) {
            if (error_dump < MAX_ERRORS) {
                log_debug("MISMATCH: sample %6d expected %04x,%04x got "
                          "%04x,%04x\n",
                          i / 2, expected_i, expected_q, actual_i, actual_q);
                ++error_dump;
            } else {
                log_debug("Throttling future mismatch prints...\n");
                error_throttled = true;
            }
        }
        return false;
    }
}

void *rx_callback(struct bladerf *dev,
                  struct bladerf_stream *stream,
                  struct bladerf_metadata *meta,
                  void *samples,
                  size_t num_samples,
                  void *user_data)
{
    struct rx_buffer_state *state = user_data;
    uint16_t *buf                 = samples;
    bool match                    = true;

    uint16_t expected_i, expected_q;
    uint64_t value;
    size_t i;

    static uint64_t last_status_print = 0;
    static size_t block_count         = 0;

    /* The AD9361 tends to swap channels when loopbacking */
    size_t skip_by = (LOOPBACK_RFIC == state->lb_mode) ? 4 : 2;
    int16_t sample_max = SAMPLE_MAX;
    if (stream->format == BLADERF_FORMAT_SC8_Q7) {
        sample_max = INT8_MAX;
    }

    if (meta->status &
        (BLADERF_META_STATUS_OVERRUN | BLADERF_META_STATUS_UNDERRUN)) {
        log_error("RX over/under flow detected, stopping.\n");
        return BLADERF_STREAM_SHUTDOWN;
    }

    if (do_shutdown) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    if (num_samples == 0) {
        return samples;
    }

    if (!state->aligned) {
        if (state->mode == DATA_COUNTING) {
            if (stream->format == BLADERF_FORMAT_SC8_Q7) {
                state->i_count = ((int8_t *)buf)[0];
                state->q_count = ((int8_t *)buf)[1];
            } else {
                state->i_count = (int16_t)buf[0];
                state->q_count = (int16_t)buf[1];
            }
        } else if (state->mode == DATA_RANDOM) {
            if (num_samples < skip_by / 2 + 1) {
                log_error("RX capture is too short for random alignment.\n");
                ++bad_count;
                do_shutdown = true;
                return BLADERF_STREAM_SHUTDOWN;
            }
            bool found = false;
            for (size_t offset = 0; offset < NUM_BUFFERS * BUFFER_SIZE; ++offset) {
                uint64_t candidate = state->rand_state;
                const uint64_t first = randval_update(&candidate);
                const uint64_t next = randval_update(&candidate);
                const int16_t expected[] = {
                    (first >> 32) & 0x3ff, first & 0x3ff,
                    (next >> 32) & 0x3ff, next & 0x3ff,
                };
                if (stream->format == BLADERF_FORMAT_SC8_Q7) {
                    const int8_t packed[] = {
                        expected[0], expected[1], expected[2], expected[3],
                    };
                    found = memcmp(buf, packed, 2) == 0 &&
                        memcmp((int8_t *)buf + skip_by, packed + 2, 2) == 0;
                } else {
                    found = memcmp(buf, expected, 4) == 0 &&
                        memcmp(buf + skip_by, expected + 2, 4) == 0;
                }
                if (found) {
                    break;
                }
                randval_update(&state->rand_state);
            }
            if (!found) {
                ++bad_count;
                do_shutdown = true;
                return BLADERF_STREAM_SHUTDOWN;
            }
        }
        state->aligned = true;
    }

    for (i = 0; i < 2 * num_samples; i += skip_by) {
        switch (state->mode) {
            case DATA_CONSTANT:
                expected_i = CONSTANT_PATTERN_I;
                expected_q = CONSTANT_PATTERN_Q;

                if (check_rx(buf, i, expected_i, expected_q, stream->format)) {
                    ++good_count;
                } else {
                    match = false;
                    ++bad_count;
                }
                break;

            case DATA_RANDOM:
                value      = randval_update(&state->rand_state);
                expected_i = (value >> 32) & 0x3ff;
                expected_q = value & 0x3ff;

                if (check_rx(buf, i, expected_i, expected_q, stream->format)) {
                    ++good_count;
                } else {
                    match = false;
                    ++bad_count;
                }
                break;

            case DATA_COUNTING:
                expected_i = state->i_count++;
                expected_q = state->q_count--;

                if (check_rx(buf, i, expected_i, expected_q, stream->format)) {
                    ++good_count;
                } else {
                    match = false;
                    ++bad_count;

                    // resync...
                    if (stream->format == BLADERF_FORMAT_SC8_Q7) {
                        state->i_count = ((int8_t *)buf)[i] + 1;
                        state->q_count = ((int8_t *)buf)[i + 1] - 1;
                    } else {
                        state->i_count = (int16_t)buf[i] + 1;
                        state->q_count = (int16_t)buf[i + 1] - 1;
                    }
                }

                if (state->i_count > sample_max) {
                    state->i_count = -sample_max;
                }
                if (state->q_count < -sample_max) {
                    state->q_count = sample_max;
                }
        }
    }

    if (!match) {
        log_warning("RX Mismatch detected in block %d\n", block_count);
#if 0
        for (i = 0; i < 2*128; i++) {
            printf("%02x ", buf[i]);
        }
        printf("\n\n");
#endif
    }

    if ((good_count + bad_count - last_status_print) > 100000000) {
        log_info("IQ Matches: %zu / %zu (%.1f%%), %d blocks\n", good_count,
                 good_count + bad_count,
                 100.0 * ((double)good_count) /
                     ((double)(good_count + bad_count)),
                 block_count);
        last_status_print = good_count;
    }

    ++block_count;

    if ((state->max_count > 0) &&
        ((good_count + bad_count) > state->max_count)) {
        do_shutdown = true;
    }

    return buf;
}

void *rx_streamer(void *context)
{
    struct bladerf_stream *rx_stream = context;
    struct rx_buffer_state *state = rx_stream->user_data;
    struct timespec deadline;
    int status = populate_abs_timeout(&deadline, 1000);

    MUTEX_LOCK(&rx_stream->lock);
    while (!state->tx_thread_ready && !do_shutdown && status == 0) {
        status = wait_for_start_signal(rx_stream, &deadline);
    }
    bool start = state->tx_thread_ready && !do_shutdown && status == 0;
    if (status != 0) {
        rx_stream->error_code = status;
        rx_stream->state = STREAM_DONE;
        COND_BROADCAST(&rx_stream->stream_started);
    }
    MUTEX_UNLOCK(&rx_stream->lock);
    if (!start) {
        rx_status = status;
        return NULL;
    }

    status = bladerf_stream(rx_stream, BLADERF_RX_X1);
    rx_status = status;
    if (status < 0) {
        log_error("rx bladerf_stream(): %s\n", bladerf_strerror(status));
        do_shutdown = true;
        return NULL;
    }

    log_info("RX stream exited.\n");

    return NULL;
}

/******************************************************************************
 * Main functions
 ******************************************************************************/

void handler(int signal)
{
    if (signal == SIGTERM || signal == SIGINT) {
        do_shutdown = true;
        log_error("Caught signal, canceling transfers\n");
        fflush(stdout);
    }
}

int configure_module(struct bladerf *dev,
                     bladerf_channel ch,
                     uint32_t sample_rate)
{
    uint64_t const FREQUENCY = 2400000000UL;
    uint32_t const BANDWIDTH = 20000000;

    int status;

    status = bladerf_set_frequency(dev, ch, FREQUENCY);
    if (status != 0) {
        log_error("Failed to set ch %d frequency = %" PRIu64 ": %s\n", ch,
                  FREQUENCY, bladerf_strerror(status));
        return status;
    }

    status = bladerf_set_bandwidth(dev, ch, BANDWIDTH, NULL);
    if (status != 0) {
        log_error("Failed to set ch %d bandwidth = %u: %s\n", ch, BANDWIDTH,
                  bladerf_strerror(status));
        return status;
    }

    status = bladerf_set_sample_rate(dev, ch, sample_rate, NULL);
    if (status != 0) {
        log_error("Failed to set ch %d sample rate = %u: %s\n", ch, sample_rate,
                  bladerf_strerror(status));
        return status;
    }

    return 0;
}

int main(int argc, char *argv[])
{
    uint32_t sample_rate                  = 7680000;
    enum loopback_mode test_loopback_mode = LOOPBACK_FW;
    bladerf_format bitmode                = BLADERF_FORMAT_SC16_Q11;
    enum data_mode test_data_mode         = DATA_CONSTANT;
    char *devstr                          = NULL;
    size_t max_count                      = 0;

    struct bladerf *dev;
    bool restore_routes = false;
    bool tx_enabled = false, rx_enabled = false;
    bladerf_loopback loopback;
    bladerf_rx_mux rx_mux;
    struct rx_buffer_state rx_state;
    struct tx_buffer_state tx_state;
    struct bladerf_stream *rx_stream = NULL, *tx_stream = NULL;
    THREAD rx_thread, tx_thread;
    bladerf_log_level level;
    int status;
    bool ok;

    log_set_verbosity(BLADERF_LOG_LEVEL_INFO);
    bladerf_log_set_verbosity(BLADERF_LOG_LEVEL_INFO);

    int opt     = 0;
    int opt_ind = 0;

    while (opt != -1) {
        opt = getopt_long(argc, argv, "d:l:b:c:D:s:h", long_options, &opt_ind);

        switch (opt) {
            case 'd':
                devstr = optarg;
                break;

            case 'l':
                if (strcmp(optarg, "fw") == 0) {
                    test_loopback_mode = LOOPBACK_FW;
                } else if (strcmp(optarg, "fpga") == 0) {
                    test_loopback_mode = LOOPBACK_FPGA;
                } else if (strcmp(optarg, "rfic") == 0) {
                    test_loopback_mode = LOOPBACK_RFIC;
                } else {
                    log_error("Unknown loopback mode: %s\n", optarg);
                    return -1;
                }
                break;

            case 'b':
                if (strcmp(optarg, "16bit") == 0 || strcmp(optarg, "16") == 0) {
                    bitmode = BLADERF_FORMAT_SC16_Q11;
                } else if (strcmp(optarg, "8bit") == 0 || strcmp(optarg, "8") == 0) {
                    bitmode = BLADERF_FORMAT_SC8_Q7;
                    CONSTANT_PATTERN_I -= 0x200;
                    CONSTANT_PATTERN_Q -= 0x200;
                } else {
                    log_error("Unknown bitmode: %s\n", optarg);
                    return -1;
                }
                break;

            case 's':
                sample_rate = str2bladerf_frequency(optarg, 0, 61440000, &ok);
                if (!ok) {
                    log_error("Invalid sample rate: %s\n", optarg);
                    return -1;
                }
                break;

            case 'c':
                max_count =
                    str2uint_suffix(optarg, 0, UINT32_MAX, count_suffixes,
                                    num_count_suffixes, &ok);
                if (!ok) {
                    log_error("Invalid count: %s\n", optarg);
                    return -1;
                }
                break;

            case 'D':
                if (strcmp(optarg, "constant") == 0) {
                    test_data_mode = DATA_CONSTANT;
                } else if (strcmp(optarg, "counting") == 0) {
                    test_data_mode = DATA_COUNTING;
                } else if (strcmp(optarg, "random") == 0) {
                    test_data_mode = DATA_RANDOM;
                } else {
                    log_error("Unknown test mode: %s\n", optarg);
                    return -1;
                }
                break;

            case 1:
                level = str2loglevel(optarg, &ok);
                if (!ok) {
                    log_error("Invalid log level provided: %s\n", optarg);
                    return -1;
                } else {
                    log_set_verbosity(level);
                }
                break;

            case 2:
                level = str2loglevel(optarg, &ok);
                if (!ok) {
                    log_error("Invalid log level provided: %s\n", optarg);
                    return -1;
                } else {
                    bladerf_log_set_verbosity(level);
                }
                break;

            case 'h':
                printf("Usage: %s [options]\n", argv[0]);
                printf("  -d, --device <str>       Specify device to open.\n");
                printf("  -l, --loopback <mode>    Specify loopback.\n");
                printf("                             fw (default)\n");
                printf("                             fpga\n");
                printf("                             rfic\n");
                printf("  -s, --samplerate <sps>   Specify sample rate.\n");
                printf("  -b, --bitmode <mode>     Specify 16bit or 8bit mode\n");
                printf("                             16bit or 16 (default)\n");
                printf("                             8bit or 8\n");
                printf("  -c, --count <num>        Specify number of samples "
                       "to test (0 = unlimited).\n");
                printf("  -D, --data <mode>        Specify data.\n");
                printf("                             constant (default)\n");
                printf("                             counting\n");
                printf("                             random\n");
                printf("  --verbosity <level>      Set test verbosity "
                       "(Default: info)\n");
                printf("  --lib-verbosity <level>  Set libbladeRF "
                       "verbosity (Default: info)\n");
                printf("  -h, --help               Show this text.\n");
                return 0;

            default:
                break;
        }
    }

    status = bladerf_open(&dev, devstr);
    if (status < 0) {
        log_error("bladerf_open(): %s\n", bladerf_strerror(status));
        return 1;
    }

    CHECK_STATUS(bladerf_get_loopback(dev, &loopback));
    CHECK_STATUS(bladerf_get_rx_mux(dev, &rx_mux));

    /******************************************************************************
    * RX init & config
    ******************************************************************************/

    rx_state.tx_thread_ready = false;
    rx_state.idx       = 0;
    rx_state.num       = NUM_TRANSFERS;
    rx_state.i_count   = 0;
    rx_state.q_count   = 0;
    rx_state.mode      = test_data_mode;
    rx_state.lb_mode   = test_loopback_mode;
    rx_state.max_count = max_count;
    rx_state.aligned   = false;
    randval_init(&rx_state.rand_state, 0);

    status = bladerf_init_stream(
        &rx_stream, dev, rx_callback, &rx_state.buffers, NUM_BUFFERS,
        bitmode, BUFFER_SIZE, NUM_TRANSFERS, &rx_state);
    if (status < 0) {
        log_error("bladerf_init_stream(): %s\n", bladerf_strerror(status));
        goto error;
    }

    status = configure_module(dev, BLADERF_RX, sample_rate);
    if (status < 0) {
        log_error("configure_module(BLADERF_RX): %s\n",
                  bladerf_strerror(status));
        goto error;
    }

    /******************************************************************************
    * TX init & config
    ******************************************************************************/

    tx_state.rx_stream = rx_stream;
    tx_state.idx     = 0;
    tx_state.num     = NUM_TRANSFERS;
    tx_state.i_count = 0;
    tx_state.q_count = 0;
    tx_state.mode    = test_data_mode;
    tx_state.lb_mode = test_loopback_mode;
    randval_init(&tx_state.rand_state, 0);

    status = bladerf_init_stream(
        &tx_stream, dev, tx_callback, &tx_state.buffers, NUM_BUFFERS,
        bitmode, BUFFER_SIZE, NUM_TRANSFERS, &tx_state);
    if (status < 0) {
        log_error("bladerf_init_stream(): %s\n", bladerf_strerror(status));
        goto error;
    }

    status = configure_module(dev, BLADERF_TX, sample_rate);
    if (status < 0) {
        log_error("configure_module(BLADERF_TX): %s\n",
                  bladerf_strerror(status));
        goto error;
    }

    /******************************************************************************
    * Loopback configuration
    ******************************************************************************/

    restore_routes = true;
    // Default: disable loopback mode
    status = bladerf_set_loopback(dev, BLADERF_LB_NONE);
    if (status < 0) {
        log_error("bladerf_set_loopback(): %s\n", bladerf_strerror(status));
        goto error;
    }

    // Default: baseband mux
    status = bladerf_set_rx_mux(dev, BLADERF_RX_MUX_BASEBAND);
    if (status < 0) {
        log_error("bladerf_set_rx_mux(): %s\n", bladerf_strerror(status));
        goto error;
    }

    switch (test_loopback_mode) {
        case LOOPBACK_FW:
            status = bladerf_set_loopback(dev, BLADERF_LB_FIRMWARE);
            if (status < 0) {
                log_error("bladerf_set_loopback(): %s\n",
                          bladerf_strerror(status));
                goto error;
            }
            break;

        case LOOPBACK_FPGA:
            status = bladerf_set_rx_mux(dev, BLADERF_RX_MUX_DIGITAL_LOOPBACK);
            if (status < 0) {
                log_error("bladerf_set_rx_mux(): %s\n",
                          bladerf_strerror(status));
                goto error;
            }
            break;

        case LOOPBACK_RFIC:
            status = bladerf_set_loopback(dev, BLADERF_LB_RFIC_BIST);
            if (status < 0) {
                log_error("bladerf_set_loopback(): %s\n",
                          bladerf_strerror(status));
                goto error;
            }
            break;
    }

    if (signal(SIGINT, handler) == SIG_ERR) {
        perror("signal()");
        status = 1;
        goto error;
    }

    if (signal(SIGTERM, handler) == SIG_ERR) {
        perror("signal()");
        status = 1;
        goto error;
    }

    /******************************************************************************
    * Enable RX and TX streams
    ******************************************************************************/

    status = bladerf_enable_module(dev, BLADERF_CHANNEL_TX(0), true);
    if (status < 0) {
        log_error("bladerf_enable_module(TX): %s\n", bladerf_strerror(status));
        goto error;
    }

    tx_enabled = true;
    tx_state.awaiting_rx_enable = tx_state.lb_mode == LOOPBACK_RFIC;
    if (!tx_state.awaiting_rx_enable) {
        status = bladerf_enable_module(dev, BLADERF_CHANNEL_RX(0), true);
        if (status < 0) {
            log_error("bladerf_enable_module(RX): %s\n", bladerf_strerror(status));
            goto error;
        }
        rx_enabled = true;
    }

    status = THREAD_CREATE(&rx_thread, rx_streamer, rx_stream);
    if (status != THREAD_SUCCESS) {
        log_error("THREAD_CREATE(RX): %s\n", strerror(status));
        goto error;
    }

    status = THREAD_CREATE(&tx_thread, tx_streamer, tx_stream);
    if (status != THREAD_SUCCESS) {
        log_error("THREAD_CREATE(TX): %s\n", strerror(status));
        MUTEX_LOCK(&rx_stream->lock);
        do_shutdown = true;
        COND_BROADCAST(&rx_stream->stream_started);
        MUTEX_UNLOCK(&rx_stream->lock);
        THREAD_JOIN(rx_thread, NULL);
        goto error;
    }

    MUTEX_LOCK(&rx_stream->lock);
    rx_state.tx_thread_ready = true;
    COND_BROADCAST(&rx_stream->stream_started);
    MUTEX_UNLOCK(&rx_stream->lock);

    if (tx_state.lb_mode == LOOPBACK_RFIC) {
        struct timespec deadline;
        status = populate_abs_timeout(&deadline, 1000);
        MUTEX_LOCK(&rx_stream->lock);
        while (tx_state.awaiting_rx_enable && !do_shutdown && status == 0) {
            status = wait_for_start_signal(rx_stream, &deadline);
        }
        if (status == 0 && tx_state.awaiting_rx_enable) {
            status = BLADERF_ERR_UNEXPECTED;
        }
        MUTEX_UNLOCK(&rx_stream->lock);

        if (status == 0) {
            status = bladerf_enable_module(dev, BLADERF_CHANNEL_RX(0), true);
            rx_enabled = status == 0;
        }
        if (status != 0) {
            log_error("Starting RFIC loopback RX: %s\n", bladerf_strerror(status));
            do_shutdown = true;
            bladerf_submit_stream_buffer_nb(tx_stream, BLADERF_STREAM_SHUTDOWN);
            bladerf_submit_stream_buffer_nb(rx_stream, BLADERF_STREAM_SHUTDOWN);
        }
    }

    log_info("Loopback test running. Press Ctrl-C to exit...\n");

    THREAD_JOIN(tx_thread, NULL);
    THREAD_JOIN(rx_thread, NULL);

    log_info("IQ Matches: %zu / %zu (%.1f%%)\n", good_count,
             good_count + bad_count,
             100.0 * ((double)good_count) / ((double)(good_count + bad_count)));

    status = status != 0 || tx_status != 0 || rx_status != 0 || bad_count != 0 ||
             good_count == 0 || (max_count > 0 && good_count < max_count);

error:
    bladerf_deinit_stream(tx_stream);
    bladerf_deinit_stream(rx_stream);
    if (tx_enabled && bladerf_enable_module(dev, BLADERF_CHANNEL_TX(0), false) != 0) {
        log_error("Failed to disable TX during cleanup\n");
        status = 1;
    }
    if (rx_enabled && bladerf_enable_module(dev, BLADERF_CHANNEL_RX(0), false) != 0) {
        log_error("Failed to disable RX during cleanup\n");
        status = 1;
    }
    if (restore_routes) {
        if (bladerf_set_loopback(dev, loopback) != 0) {
            log_error("Failed to restore the loopback mode\n");
            status = 1;
        }
        if (bladerf_set_rx_mux(dev, rx_mux) != 0) {
            log_error("Failed to restore the RX mux\n");
            status = 1;
        }
    }
    bladerf_close(dev);
    return status != 0;
}
