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

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backend/backend.h"
#include "board/board.h"
#include "lms.h"

static uint8_t registers[256];

static int lms_read(struct bladerf *dev, uint8_t address, uint8_t *value)
{
    (void)dev;
    *value = registers[address];
    return 0;
}

static int lms_write(struct bladerf *dev, uint8_t address, uint8_t value)
{
    (void)dev;
    registers[address] = value;
    return 0;
}

int main(void)
{
    static const struct backend_fns backend = {
        .lms_read = lms_read,
        .lms_write = lms_write,
    };
    static const struct {
        int16_t requested;
        int16_t expected;
    } cases[] = {
        { 0, 0 },
        { 15, 0 },
        { 16, 16 },
        { 32, 32 },
        { -1, -16 },
        { -16, -16 },
        { -17, -32 },
        { -2048, -2048 },
        { 2047, 2032 },
    };
    struct bladerf dev;
    int16_t actual;
    size_t i;
    int status;

    memset(&dev, 0, sizeof(dev));
    dev.backend = &backend;

    for (i = 0; i < ARRAY_SIZE(cases); i++) {
        status = lms_set_dc_offset_i(
            &dev, BLADERF_MODULE_TX, cases[i].requested);
        if (status == 0) {
            status = lms_get_dc_offset_i(
                &dev, BLADERF_MODULE_TX, &actual);
        }
        if (status != 0 || actual != cases[i].expected) {
            printf("I requested=%d expected=%d actual=%d status=%d\n",
                   cases[i].requested, cases[i].expected, actual, status);
            return 1;
        }

        status = lms_set_dc_offset_q(
            &dev, BLADERF_MODULE_TX, cases[i].requested);
        if (status == 0) {
            status = lms_get_dc_offset_q(
                &dev, BLADERF_MODULE_TX, &actual);
        }
        if (status != 0 || actual != cases[i].expected) {
            printf("Q requested=%d expected=%d actual=%d status=%d\n",
                   cases[i].requested, cases[i].expected, actual, status);
            return 1;
        }
    }

    printf("PASS: bladeRF1 TX DC correction readback\n");
    return 0;
}
