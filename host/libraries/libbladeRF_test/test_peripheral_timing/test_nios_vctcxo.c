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

#include "altera_avalon_spi.h"
#include "devices.h"

#include <stdio.h>
#include <string.h>

struct spi_call {
    alt_u32 base, slave, write_length, read_length, flags;
    alt_u8 data[3];
};

static struct spi_call calls[2];
static unsigned int call_count;
static bool read_primed;
static uint16_t register_value;

int alt_avalon_spi_command(alt_u32 base, alt_u32 slave,
                          alt_u32 write_length, const alt_u8 *write_data,
                          alt_u32 read_length, alt_u8 *read_data, alt_u32 flags)
{
    if (call_count >= 2) {
        ++call_count;
        return -1;
    }
    struct spi_call *call = &calls[call_count++];
    call->base = base;
    call->slave = slave;
    call->write_length = write_length;
    call->read_length = read_length;
    call->flags = flags;
    if (write_length != 0 && write_data != NULL) {
        size_t length = write_length;
        if (length > sizeof(call->data)) {
            length = sizeof(call->data);
        }
        memcpy(call->data, write_data, length);
    }
    if (write_length == 3 && call->data[0] == 0x98 &&
        call->data[1] == 0 && call->data[2] == 0 &&
        read_length == 0 && flags == 0) {
        read_primed = true;
    }
    if (read_length == 2 && read_data != NULL) {
        uint16_t value = register_value ^ 0xffff;
        if (read_primed) {
            value = register_value;
        }
        read_data[0] = value >> 8;
        read_data[1] = value & 0xff;
        read_primed = false;
    }
    return 0;
}

int main(void)
{
    const uint16_t values[] = {0, 1, 0x00ff, 0xff00, 0x1234, 0xffff};
    unsigned int passed = 0;
    const unsigned int count = sizeof(values) / sizeof(values[0]);

    for (unsigned int i = 0; i < count; ++i) {
        uint16_t value = 0;
        memset(calls, 0, sizeof(calls));
        call_count = 0;
        read_primed = false;
        register_value = values[i];
        vctcxo_trim_dac_value = 0xa55a;
        vctcxo_trim_dac_read(0x98, &value);
        bool valid = call_count == 2 &&
            calls[0].base == PERIPHERAL_SPI_BASE && calls[0].slave == 0 &&
            calls[0].write_length == 3 && calls[0].data[0] == 0x98 &&
            calls[0].data[1] == 0 && calls[0].data[2] == 0 &&
            calls[0].read_length == 0 && calls[0].flags == 0 &&
            calls[1].base == PERIPHERAL_SPI_BASE && calls[1].slave == 0 &&
            calls[1].write_length == 1 && calls[1].data[0] == 0x98 &&
            calls[1].read_length == 2 && calls[1].flags == 0 &&
            value == values[i] && vctcxo_trim_dac_value == 0xa55a;
        if (valid) {
            ++passed;
        } else {
            fprintf(stderr, "FAIL: register=%04x read=%04x calls=%u\n",
                    values[i], value, call_count);
        }
    }
    const uint8_t commands[] = {0x08, 0x28};
    for (unsigned int i = 0; i < sizeof(commands); ++i) {
        memset(calls, 0, sizeof(calls));
        call_count = 0;
        vctcxo_trim_dac_write(commands[i], 0x1234);
        bool valid = call_count == 1 && calls[0].base == PERIPHERAL_SPI_BASE &&
            calls[0].slave == 0 && calls[0].write_length == 3 &&
            calls[0].data[0] == commands[i] && calls[0].data[1] == 0x12 &&
            calls[0].data[2] == 0x34 && calls[0].read_length == 0 &&
            calls[0].flags == 0 && vctcxo_trim_dac_value == 0x1234;
        if (valid) {
            ++passed;
        } else {
            fprintf(stderr, "FAIL: write command=%02x\n", commands[i]);
        }
    }
    printf("NIOS DAC readback: %u/%u cases passed\n", passed, count + 2);
    return passed != count + 2;
}
