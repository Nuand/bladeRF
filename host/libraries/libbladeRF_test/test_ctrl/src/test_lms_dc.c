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
#include "board/bladerf1/calibration.h"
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

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--calibration") == 0) {
        struct dc_cal_entry entries[] = {
            { 300000000, -128, 96, -64, 48, 32, -24, 16, -12 },
            { 301000000, -128, 96, -64, 48, 32, -24, 16, -12 },
            { 302000000, 100, -60, 50, -30, -25, 15, -10, 6 },
            { 303000000, 100, -60, 50, -30, -25, 15, -10, 6 },
        };
        const struct dc_cal_entry expected[] = {
            { 299000000, -128, 96, -64, 48, 32, -24, 16, -12 },
            { 300000000, -128, 96, -64, 48, 32, -24, 16, -12 },
            { 300500000, -128, 96, -64, 48, 32, -24, 16, -12 },
            { 301500000, -14, 18, -7, 9, 3, -4, 3, -3 },
            { 301750000, 43, -21, 21, -10, -10, 5, -3, 1 },
            { 302000000, 100, -60, 50, -30, -25, 15, -10, 6 },
            { 302500000, 100, -60, 50, -30, -25, 15, -10, 6 },
            { 304000000, 100, -60, 50, -30, -25, 15, -10, 6 },
        };
        struct dc_cal_tbl tbl = {
            .version = 2,
            .n_entries = ARRAY_SIZE(entries),
            .entries = entries,
        };
        unsigned int failures = 0;
        for (size_t n = ARRAY_SIZE(entries); n != 0; n /= 4) {
            tbl.n_entries = n;
            for (tbl.curr_idx = 0; tbl.curr_idx < n; ++tbl.curr_idx) {
                for (size_t i = 0; i < ARRAY_SIZE(expected); ++i) {
                    struct dc_cal_entry actual = { .freq = 0 };
                    const struct dc_cal_entry *want = &expected[i];
                    if (n == 1) {
                        want = &entries[0];
                    }
                    dc_cal_tbl_entry(&tbl, expected[i].freq, &actual);
#define CHECK_FIELD(field)                                                   \
    if (actual.field != want->field) {                                       \
        fprintf(stderr, "%u Hz %s: got %d, expected %d\n",                    \
                expected[i].freq, #field, actual.field, want->field);         \
        ++failures;                                                         \
    }
                    CHECK_FIELD(dc_i);
                    CHECK_FIELD(dc_q);
                    CHECK_FIELD(max_dc_i);
                    CHECK_FIELD(max_dc_q);
                    CHECK_FIELD(mid_dc_i);
                    CHECK_FIELD(mid_dc_q);
                    CHECK_FIELD(min_dc_i);
                    CHECK_FIELD(min_dc_q);
#undef CHECK_FIELD
                }
            }
        }
        entries[0].freq = 3800000000U;
        entries[1].freq = 3800000002U;
        entries[0].dc_i = INT16_MIN;
        entries[1].dc_i = INT16_MAX;
        tbl.n_entries = 2;
        tbl.curr_idx = 0;
        struct dc_cal_entry actual = { .freq = 0 };
        dc_cal_tbl_entry(&tbl, 3800000001U, &actual);
        if (actual.dc_i != 0) {
            fprintf(stderr, "High-frequency midpoint: got %d, expected 0\n",
                    actual.dc_i);
            ++failures;
        }
        return failures != 0;
    }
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
