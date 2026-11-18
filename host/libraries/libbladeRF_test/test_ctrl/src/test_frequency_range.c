/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2026 Nuand LLC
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

#include "board/bladerf1/bladerf1.c"

#define MOCK_EXPANSION(name) \
    int name(struct bladerf *dev) { (void)dev; return 0; }
#define MOCK_ENABLE(name) \
    int name(struct bladerf *dev, bool enable) \
    { (void)dev; (void)enable; return 0; }
MOCK_EXPANSION(xb100_attach)
MOCK_EXPANSION(xb100_init)
MOCK_ENABLE(xb100_enable)
MOCK_EXPANSION(xb200_attach)
MOCK_EXPANSION(xb200_init)
MOCK_ENABLE(xb200_enable)
MOCK_EXPANSION(xb300_attach)
MOCK_EXPANSION(xb300_init)
MOCK_ENABLE(xb300_enable)

static void *attach_expansion(void *argument)
{
    struct bladerf *dev = argument;
    for (unsigned int i = 0; i < 1000; ++i) {
        if (bladerf_expansion_attach(dev, BLADERF_XB_200) != 0) {
            return argument;
        }
    }
    return NULL;
}

int main(void)
{
    const struct board_fns board = {
        .get_frequency_range = bladerf1_get_frequency_range,
        .expansion_attach = bladerf1_expansion_attach,
        .expansion_get_attached = bladerf1_expansion_get_attached,
    };
    struct bladerf1_board_data data = {
        .state = STATE_INITIALIZED, .capabilities = BLADERF_CAP_XB200,
    };
    struct bladerf dev = {
        .board = &board, .board_data = &data, .xb = BLADERF_XB_NONE,
    };
    MUTEX_INIT(&dev.lock);
    pthread_t thread;
    if (pthread_create(&thread, NULL, attach_expansion, &dev) != 0) {
        return 1;
    }
    unsigned int failures = 0;
    for (unsigned int i = 0; i < 1000; ++i) {
        const struct bladerf_range *range;
        int status = bladerf_get_frequency_range(&dev, BLADERF_CHANNEL_RX(0),
                                                 &range);
        failures += status != 0 || (range != &bladerf1_frequency_range &&
                                   range != &bladerf1_xb200_frequency_range);
    }
    void *result;
    pthread_join(thread, &result);
    MUTEX_DESTROY(&dev.lock);
    printf("Expansion attachment / frequency range: %u failures\n", failures);
    return failures != 0 || result != NULL;
}
