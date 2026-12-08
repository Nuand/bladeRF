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

#include <unistd.h>
#include "streaming/sync.c"
#include "streaming/sync_worker.c"

int main(int argc, char **argv)
{
    if (argc == 2 && (strcmp(argv[1], "--rx-status") == 0 ||
                      strcmp(argv[1], "--rx-seek") == 0 ||
                      strcmp(argv[1], "--rx-hardware") == 0)) {
        const bool hardware = strcmp(argv[1], "--rx-hardware") == 0;
        const bool seek = strcmp(argv[1], "--rx-seek") == 0;
        unsigned int failures = 0;
        if (seek) {
            alarm(5);
        }
        for (unsigned int channels = 1; channels <= 2; ++channels) {
            for (size_t bytes = 2; bytes <= 4; bytes += 2) {
                uint8_t storage[4][4096] = { { 0 } };
                uint8_t output[4096] = { 0 };
                void *buffers[] = { storage[0], storage[1],
                                    storage[2], storage[3] };
                sync_buffer_status states[] = {
                    SYNC_BUFFER_IN_FLIGHT, SYNC_BUFFER_IN_FLIGHT,
                    SYNC_BUFFER_PARTIAL, SYNC_BUFFER_FULL,
                };
                struct sync_worker worker = { .stream = NULL };
                struct bladerf_sync sync = { .dev = NULL };
                struct bladerf_metadata meta = {
                    .flags = BLADERF_META_FLAG_RX_NOW,
                };
                const unsigned int count = (2048 - METADATA_HEADER_SIZE) / bytes;
                MUTEX_INIT(&sync.lock);
                MUTEX_INIT(&sync.buf_mgmt.lock);
                MUTEX_INIT(&worker.request_lock);
                sync.initialized = true;
                sync.state = SYNC_STATE_USING_BUFFER_META;
                sync.worker = &worker;
                sync.stream_config.layout = BLADERF_RX_X1;
                sync.stream_config.format = BLADERF_FORMAT_SC16_Q11_META;
                if (channels == 2) {
                    sync.stream_config.layout = BLADERF_RX_X2;
                }
                if (bytes == 2) {
                    sync.stream_config.format = BLADERF_FORMAT_SC8_Q7_META;
                }
                sync.stream_config.samples_per_buffer = 4096 / bytes;
                sync.stream_config.bytes_per_sample = bytes;
                sync.stream_config.num_xfers = 2;
                sync.buf_mgmt.buffers = buffers;
                sync.buf_mgmt.status = states;
                sync.buf_mgmt.num_buffers = ARRAY_SIZE(buffers);
                sync.buf_mgmt.cons_i = sync.buf_mgmt.prod_i = 2;
                sync.meta.state = SYNC_META_STATE_HEADER;
                sync.meta.msg_size = 2048;
                sync.meta.msg_per_buf = 2;
                sync.meta.samples_per_msg = count;
                sync.meta.samples_per_ts = channels;
                uint64_t second = 2000;
                uint32_t flags = 0;
                if (hardware) {
                    flags = (1u << 0) | (1u << 16) | (1u << 17);
                }
                if (hardware || seek) {
                    second = 1000 + count / channels;
                }
                metadata_set(storage[2], 1000, flags);
                metadata_set(storage[2] + 2048, second, 0);
                metadata_set(storage[3], second + count / channels, 0);
                memset(storage[2] + METADATA_HEADER_SIZE, 42,
                       2048 - METADATA_HEADER_SIZE);
                memset(storage[2] + 2048 + METADATA_HEADER_SIZE, 43,
                       2048 - METADATA_HEADER_SIZE);
                memset(storage[3] + METADATA_HEADER_SIZE, 44,
                       2048 - METADATA_HEADER_SIZE);
                if (!hardware && !seek &&
                    rx_callback(NULL, NULL, NULL, storage[0],
                                             4096 / bytes, &sync) != storage[0]) {
                    fprintf(stderr, "Did not reach RX overrun recovery\n");
                    ++failures;
                }
                for (unsigned int read = 0; read < 3; ++read) {
                    unsigned int requested = count;
                    if (seek) {
                        requested = 4 * channels;
                        if (read != 0) {
                            meta.flags = 0;
                            meta.timestamp = 1000 + read * count / channels + 2;
                        }
                    }
                    const int status = sync_rx(&sync, output, requested,
                                                &meta, 100);
                    uint32_t expected = 0;
                    if (hardware && read == 0) {
                        expected = (1u << 2) | (1u << 16) | (1u << 17);
                    } else if (!hardware && !seek && read < 2) {
                        expected = BLADERF_META_STATUS_OVERRUN;
                    }
                    if (status != 0 || meta.actual_count != requested ||
                        meta.status != expected || (read == 0 && output[0] != 42) ||
                        (seek && output[0] != 42 + read)) {
                        fprintf(stderr, "X%u bytes=%zu read=%u: status=%d "
                                "flags=%x count=%u\n", channels, bytes, read,
                                status, meta.status, meta.actual_count);
                        ++failures;
                    }
                }
                MUTEX_DESTROY(&worker.request_lock);
                MUTEX_DESTROY(&sync.buf_mgmt.lock);
                MUTEX_DESTROY(&sync.lock);
            }
        }
        return failures != 0;
    }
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
