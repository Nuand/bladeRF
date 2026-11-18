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

#define main digital_loopback_main
#include "main.c"
#undef main

static unsigned int pattern_case(enum data_mode mode, bladerf_format format,
                                 unsigned int offset, unsigned int fault)
{
    const unsigned int count = 128;
    unsigned int bytes = 4;
    if (format == BLADERF_FORMAT_SC8_Q7) {
        bytes = 2;
    }
    void *generated = calloc(offset + count + 1, bytes);
    unsigned char *capture = calloc(count + 1, bytes);
    if (generated == NULL || capture == NULL) {
        free(generated);
        free(capture);
        return 1;
    }
    struct tx_buffer_state tx = {
        .buffers = &generated, .num = 1, .mode = mode,
        .lb_mode = LOOPBACK_FPGA,
    };
    void *rx_buffer = capture;
    struct rx_buffer_state rx = {
        .buffers = &rx_buffer, .num = 1, .mode = mode,
        .lb_mode = LOOPBACK_FPGA,
    };
    struct bladerf_stream stream = { .format = format };
    struct bladerf_metadata metadata = { .timestamp = 0 };
    randval_init(&tx.rand_state, 0);
    randval_init(&rx.rand_state, 0);
    do_shutdown = false;
    good_count = bad_count = 0;
    uint64_t initial_random = rx.rand_state;
    void *empty_result = rx_callback(NULL, &stream, &metadata, capture, 0, &rx);
    bool empty_valid = empty_result == capture && !rx.aligned &&
        rx.rand_state == initial_random && rx.i_count == 0 && rx.q_count == 0 &&
        good_count == 0 && bad_count == 0 && !do_shutdown;
    tx_callback(NULL, &stream, &metadata, NULL, offset + count + 1, &tx);
    bool generated_valid = true;
    if (mode == DATA_COUNTING) {
        for (unsigned int i = 0; i < offset + count + 1; ++i) {
            int16_t in_phase;
            int16_t quadrature;
            if (bytes == 2) {
                in_phase = ((int8_t *)generated)[i * 2];
                quadrature = ((int8_t *)generated)[i * 2 + 1];
            } else {
                in_phase = ((int16_t *)generated)[i * 2];
                quadrature = ((int16_t *)generated)[i * 2 + 1];
            }
            generated_valid &= in_phase == -quadrature;
        }
    }
    memcpy(capture, (unsigned char *)generated + offset * bytes,
           (count + 1) * bytes);
    if (fault == 1) {
        capture[96 * bytes] ^= 1;
    } else if (fault == 2) {
        memmove(capture + 97 * bytes, capture + 96 * bytes, 31 * bytes);
    } else if (fault == 3) {
        memmove(capture + 96 * bytes, capture + 97 * bytes, 32 * bytes);
    }
    rx_callback(NULL, &stream, &metadata, capture, count / 2, &rx);
    rx_callback(NULL, &stream, &metadata, capture + count / 2 * bytes,
                count / 2, &rx);
    bool passed = bad_count == 0 && good_count == count;
    if (fault != 0) {
        passed = bad_count != 0;
    }
    passed &= generated_valid && empty_valid;
    printf("pattern mode=%d format=%d offset=%u fault=%u good=%" PRIu64
           " bad=%" PRIu64 " passed=%u\n", mode, format, offset, fault,
           good_count, bad_count, passed);
    free(capture);
    free(generated);
    return !passed;
}

int main(void)
{
    const bladerf_format formats[] = {
        BLADERF_FORMAT_SC16_Q11, BLADERF_FORMAT_SC8_Q7,
    };
    const unsigned int offsets[] = {0, 1, 17, 4096};
    unsigned int failures = 0;
    log_set_verbosity(BLADERF_LOG_LEVEL_CRITICAL);
    for (unsigned int f = 0; f < ARRAY_SIZE(formats); ++f) {
        for (int mode = DATA_CONSTANT; mode <= DATA_RANDOM; ++mode) {
            for (unsigned int o = 0; o < ARRAY_SIZE(offsets); ++o) {
                for (unsigned int fault = 0; fault < 4; ++fault) {
                    if (mode == DATA_CONSTANT && fault > 1) {
                        continue;
                    }
                    failures += pattern_case(mode, formats[f], offsets[o],
                                              fault);
                }
            }
        }
        for (int loopback = LOOPBACK_FPGA; loopback <= LOOPBACK_RFIC;
             ++loopback) {
            unsigned int required = 2;
            if (loopback == LOOPBACK_RFIC) {
                required = 3;
            }
            for (unsigned int count = 1; count < required; ++count) {
                unsigned int bytes = 4;
                if (formats[f] == BLADERF_FORMAT_SC8_Q7) {
                    bytes = 2;
                }
                void *capture = calloc(count, bytes);
                if (capture == NULL) {
                    return 1;
                }
                struct rx_buffer_state rx = {
                    .buffers = &capture, .num = 1, .mode = DATA_RANDOM,
                    .lb_mode = loopback,
                };
                struct bladerf_stream stream = { .format = formats[f] };
                struct bladerf_metadata metadata = { .timestamp = 0 };
                randval_init(&rx.rand_state, 0);
                uint64_t initial_random = rx.rand_state;
                uint64_t candidate = initial_random;
                uint64_t first = randval_update(&candidate);
                if (bytes == 2) {
                    ((int8_t *)capture)[0] = (first >> 32) & 0x3ff;
                    ((int8_t *)capture)[1] = first & 0x3ff;
                } else {
                    ((int16_t *)capture)[0] = (first >> 32) & 0x3ff;
                    ((int16_t *)capture)[1] = first & 0x3ff;
                }
                do_shutdown = false;
                good_count = bad_count = 0;
                void *result = rx_callback(NULL, &stream, &metadata, capture,
                                           count, &rx);
                bool passed = result == BLADERF_STREAM_SHUTDOWN &&
                    do_shutdown && bad_count == 1 && good_count == 0 &&
                    !rx.aligned && rx.rand_state == initial_random;
                printf("short random format=%d loopback=%d count=%u passed=%u\n",
                       formats[f], loopback, count, passed);
                failures += !passed;
                free(capture);
            }
        }
    }
    return failures != 0;
}
