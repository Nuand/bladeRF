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

#include "ad936x_helpers.h"

#include <stdio.h>
#include <stdlib.h>

static unsigned int rx_port_writes;
static unsigned int tx_port_writes;
static uint32_t rx_port;
static uint32_t tx_port;

int32_t ad9361_set_rx_rf_port_input(struct ad9361_rf_phy *phy, uint32_t mode)
{
    (void)phy;
    rx_port_writes++;
    rx_port = mode;
    return 0;
}

int32_t ad9361_set_tx_rf_port_output(struct ad9361_rf_phy *phy, uint32_t mode)
{
    (void)phy;
    tx_port_writes++;
    tx_port = mode;
    return 0;
}

int32_t ad9361_get_tx_attenuation(struct ad9361_rf_phy *phy,
                                  uint8_t channel,
                                  uint32_t *attenuation)
{
    (void)phy;
    (void)channel;
    (void)attenuation;
    return 0;
}

int32_t ad9361_set_tx_attenuation(struct ad9361_rf_phy *phy,
                                  uint8_t channel,
                                  uint32_t attenuation)
{
    (void)phy;
    (void)channel;
    (void)attenuation;
    return 0;
}

int main(void)
{
    struct ad9361_rf_phy *phy = NULL;
    int status;

    status = set_ad9361_port_by_freq(
        phy, BLADERF_CHANNEL_RX(0), true, 915000000, 0);
    if (status != 0 || rx_port_writes != 1 ||
        rx_port != AD936X_B_BALANCED) {
        fprintf(stderr, "RX enable did not select B_BALANCED\n");
        return EXIT_FAILURE;
    }

    status = set_ad9361_port_by_freq(
        phy, BLADERF_CHANNEL_RX(0), false, 915000000, 0);
    if (status != 0 || rx_port_writes != 1) {
        fprintf(stderr,
                "RX disable changed the RFIC port: writes=%u port=%u\n",
                rx_port_writes,
                rx_port);
        return EXIT_FAILURE;
    }

    status = set_ad9361_port_by_freq(
        phy, BLADERF_CHANNEL_TX(0), true, 3500000000ULL, 0);
    if (status != 0 || tx_port_writes != 1 || tx_port != AD936X_TXA) {
        fprintf(stderr, "TX enable did not select TXA\n");
        return EXIT_FAILURE;
    }

    status = set_ad9361_port_by_freq(
        phy, BLADERF_CHANNEL_TX(0), false, 3500000000ULL, 0);
    if (status != 0 || tx_port_writes != 1) {
        fprintf(stderr,
                "TX disable changed the RFIC port: writes=%u port=%u\n",
                tx_port_writes,
                tx_port);
        return EXIT_FAILURE;
    }

    puts("RFIC ports are preserved while RX and TX are disabled");
    return EXIT_SUCCESS;
}
