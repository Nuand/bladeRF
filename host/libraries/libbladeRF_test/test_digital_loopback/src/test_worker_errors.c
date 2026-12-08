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

static bladerf_loopback saved_loopback = BLADERF_LB_FIRMWARE;
static bladerf_rx_mux saved_mux        = BLADERF_RX_MUX_32BIT_COUNTER;
static bool ran_rx;

int bladerf_open(struct bladerf **dev, const char *selector)
{
    *dev = (struct bladerf *)&saved_mux;
    return 0;
}

void bladerf_close(struct bladerf *dev) {}
void bladerf_deinit_stream(struct bladerf_stream *stream)
{
    if (stream != NULL) {
        pthread_cond_destroy(&stream->stream_started);
        pthread_mutex_destroy(&stream->lock);
        free(stream);
    }
}

int bladerf_init_stream(struct bladerf_stream **stream,
                        struct bladerf *dev,
                        bladerf_stream_cb callback,
                        void ***buffers,
                        size_t count,
                        bladerf_format format,
                        size_t size,
                        size_t transfers,
                        void *context)
{
    *stream = calloc(1, sizeof(**stream));
    if (*stream == NULL) {
        return BLADERF_ERR_MEM;
    }
    pthread_mutex_init(&(*stream)->lock, NULL);
    pthread_cond_init(&(*stream)->stream_started, NULL);
    (*stream)->user_data = context;
    *buffers             = NULL;
    return 0;
}

int bladerf_enable_module(struct bladerf *dev, bladerf_channel ch, bool enable)
{
    return 0;
}

int bladerf_set_frequency(struct bladerf *dev,
                          bladerf_channel ch,
                          bladerf_frequency frequency)
{
    return 0;
}

int bladerf_set_sample_rate(struct bladerf *dev,
                            bladerf_channel ch,
                            bladerf_sample_rate rate,
                            bladerf_sample_rate *actual)
{
    if (actual != NULL) {
        *actual = rate;
    }
    return 0;
}

int bladerf_set_bandwidth(struct bladerf *dev,
                          bladerf_channel ch,
                          bladerf_bandwidth bandwidth,
                          bladerf_bandwidth *actual)
{
    if (actual != NULL) {
        *actual = bandwidth;
    }
    return 0;
}

int bladerf_set_rx_mux(struct bladerf *dev, bladerf_rx_mux mux)
{
    saved_mux = mux;
    return 0;
}

int bladerf_get_rx_mux(struct bladerf *dev, bladerf_rx_mux *mux)
{
    *mux = saved_mux;
    return 0;
}

int bladerf_set_loopback(struct bladerf *dev, bladerf_loopback mode)
{
    saved_loopback = mode;
    return 0;
}

int bladerf_get_loopback(struct bladerf *dev, bladerf_loopback *mode)
{
    *mode = saved_loopback;
    return 0;
}

int bladerf_stream(struct bladerf_stream *stream, bladerf_channel_layout layout)
{
    if (layout == BLADERF_RX_X1) {
        ran_rx = true;
        pthread_mutex_lock(&stream->lock);
        stream->state      = STREAM_DONE;
        stream->error_code = BLADERF_ERR_IO;
        pthread_cond_broadcast(&stream->stream_started);
        pthread_mutex_unlock(&stream->lock);
        return BLADERF_ERR_IO;
    }
    return 0;
}

int main(void)
{
    char *argv[]  = { "loopback", "-l", "fpga", "-c", "64", NULL };
    int status    = digital_loopback_main(5, argv);
    bool restored = saved_mux == BLADERF_RX_MUX_32BIT_COUNTER &&
                    saved_loopback == BLADERF_LB_FIRMWARE;
    printf("RX error injected=%d, exit=%d, routing restored=%d\n", ran_rx,
           status, restored);
    return !ran_rx || status == 0 || !restored;
}
