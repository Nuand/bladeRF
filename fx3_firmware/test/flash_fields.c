/*
 * bladeRF FX3 flash field test
 *
 * Copyright (c) 2026 Nuand LLC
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

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "src/flash.h"

int main(void)
{
    char serial[33];
    memset(serial, '5', 32);
    serial[32] = 0;
    const struct {
        char *key;
        char *value;
        size_t width;
        uint16_t crc;
    } fields[] = {
        { "LEN", "2632660", 10, 0x8156 },
        { "S", serial, 32, 0xf708 },
        { "FMT", "LZMA", 4, 0x9862 },
        { "ULEN", "3639656", 10, 0x9651 },
        { "CLEN", "1234567", 10, 0x717e },
    };
    uint8_t page[256];
    size_t offset = 0;
    unsigned failed = 0;

    memset(page, 0xff, sizeof(page));
    for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++) {
        size_t key = strlen(fields[i].key);
        size_t value = strlen(fields[i].value);
        uint8_t *record = page + offset;
        record[0] = key + value;
        memcpy(record + 1, fields[i].key, key);
        memcpy(record + 1 + key, fields[i].value, value);
        record[1 + record[0]] = fields[i].crc;
        record[2 + record[0]] = fields[i].crc >> 8;
        offset += record[0] + 3;

        size_t width = fields[i].width;
        char output[33] = { 0 };
        output[width] = '!';
        int status = NuandExtractField((char *)page, sizeof(page),
                                       fields[i].key, output, width);
        int match = strncmp(output, fields[i].value, width) == 0;
        if (status || !match || output[width] != '!') {
            fprintf(stderr, "%s width=%zu status=%d match=%d next=%d\n",
                    fields[i].key, width, status, match, output[width] == '!');
            failed++;
        }

        record[record[0] + 1] ^= 1;
        if (!NuandExtractField((char *)page, sizeof(page), fields[i].key,
                               output, width)) {
            fprintf(stderr, "Accepted %s with a bad checksum\n", fields[i].key);
            failed++;
        }
        record[record[0] + 1] ^= 1;
    }

    return failed != 0;
}
