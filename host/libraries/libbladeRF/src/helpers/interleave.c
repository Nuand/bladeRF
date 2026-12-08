/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2017 Nuand LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include <string.h>

#include <libbladeRF.h>

#include "helpers/interleave.h"

size_t _interleave_calc_num_channels(bladerf_channel_layout layout)
{
    switch (layout) {
        case BLADERF_RX_X1:
        case BLADERF_TX_X1:
            return 1;
        case BLADERF_RX_X2:
        case BLADERF_TX_X2:
            return 2;
    }

    return 0;
}

size_t _interleave_calc_bytes_per_sample(bladerf_format format)
{
    switch (format) {
        case BLADERF_FORMAT_SC8_Q7:
        case BLADERF_FORMAT_SC8_Q7_META:
            return 2;

        case BLADERF_FORMAT_SC16_Q11_PACKED:
        case BLADERF_FORMAT_SC16_Q11:
        case BLADERF_FORMAT_SC16_Q11_META:
        case BLADERF_FORMAT_PACKET_META:
            return 4;
    }

    return 0;
}

size_t _interleave_calc_metadata_bytes(bladerf_format format)
{
    switch (format) {
        case BLADERF_FORMAT_SC8_Q7_META:
        case BLADERF_FORMAT_SC16_Q11_META:
        case BLADERF_FORMAT_PACKET_META:
            return 0x10;
        case BLADERF_FORMAT_SC8_Q7:
        case BLADERF_FORMAT_SC16_Q11_PACKED:
        case BLADERF_FORMAT_SC16_Q11:
            return 0;
    }

    return 0;
}

bool _interleave_valid_size(size_t count,
                            size_t channels,
                            size_t sample_size,
                            size_t meta_size)
{
    return channels != 0 && sample_size != 0 &&
           count <= SIZE_MAX / sample_size && meta_size % sample_size == 0 &&
           count >= meta_size / sample_size &&
           (count - meta_size / sample_size) % channels == 0;
}

static int interleave_buf(bladerf_channel_layout layout,
                          bladerf_format format,
                          unsigned int buffer_size,
                          void *samples,
                          bool interleave)
{
    const size_t channels    = _interleave_calc_num_channels(layout);
    const size_t sample_size = _interleave_calc_bytes_per_sample(format);
    const size_t meta_size   = _interleave_calc_metadata_bytes(format);

    if (!_interleave_valid_size(buffer_size, channels, sample_size,
                                meta_size) ||
        (samples == NULL && buffer_size != 0)) {
        return BLADERF_ERR_INVAL;
    }

    const size_t samples_per_ch =
        (buffer_size - meta_size / sample_size) / channels;
    if (channels == 1 || samples_per_ch <= 1) {
        return 0;
    }

    const size_t bytes = buffer_size * sample_size - meta_size;
    uint8_t *payload   = (uint8_t *)samples + meta_size;
    uint8_t *source    = malloc(bytes);
    if (source == NULL) {
        return BLADERF_ERR_MEM;
    }
    memcpy(source, payload, bytes);

    for (size_t ch = 0; ch < channels; ++ch) {
        for (size_t sample = 0; sample < samples_per_ch; ++sample) {
            const size_t planar = (ch * samples_per_ch + sample) * sample_size;
            const size_t frame  = (sample * channels + ch) * sample_size;
            if (interleave) {
                memcpy(payload + frame, source + planar, sample_size);
            } else {
                memcpy(payload + planar, source + frame, sample_size);
            }
        }
    }

    free(source);
    return 0;
}

int _interleave_interleave_buf(bladerf_channel_layout layout,
                               bladerf_format format,
                               unsigned int buffer_size,
                               void *samples)
{
    return interleave_buf(layout, format, buffer_size, samples, true);
}

int _interleave_deinterleave_buf(bladerf_channel_layout layout,
                                 bladerf_format format,
                                 unsigned int buffer_size,
                                 void *samples)
{
    return interleave_buf(layout, format, buffer_size, samples, false);
}
