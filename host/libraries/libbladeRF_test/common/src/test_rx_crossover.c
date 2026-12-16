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

#include "board/board.h"
#ifdef BUILD_AD936X
#include "board/bladerf2/common.h"
#endif
#include "test_rx_crossover.h"

int test_rx_crossover(struct bladerf *dev, bladerf_frequency *crossover)
{
    bladerf_tuning_mode mode;
    uint32_t modes;
    int status = bladerf_get_tuning_mode(dev, &mode);

    if (status != 0) {
        return status;
    }
    *crossover = 2538000000ULL;
#ifdef BUILD_AD936X
    if (mode == BLADERF_TUNING_MODE_HOST) {
        MUTEX_LOCK(&dev->lock);
        const struct bladerf2_board_data *data = dev->board_data;
        if (data->rx_switchover_hz) {
            *crossover = data->rx_switchover_hz;
        }
        MUTEX_UNLOCK(&dev->lock);
    }
#endif
    if (mode == BLADERF_TUNING_MODE_FPGA) {
        MUTEX_LOCK(&dev->lock);
        status = dev->backend->get_tuning_modes(dev, &modes);
        MUTEX_UNLOCK(&dev->lock);
        if (status == BLADERF_ERR_UNSUPPORTED) {
            *crossover = 3000000000ULL;
            return 0;
        }
    }
    return status;
}
