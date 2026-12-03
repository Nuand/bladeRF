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

/* Run the production NIOS packet handler with and without RFIC support.
 * Peripheral/controller stubs abort if metadata discovery touches hardware. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "devices.h"
#include "pkt_16x64.h"

#define REQUIRE(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

uint64_t adi_spi_read(uint16_t addr) { (void)addr; abort(); }
void adi_spi_write(uint16_t addr, uint64_t data)
{ (void)addr; (void)data; abort(); }
#ifdef BLADERF_NIOS_LIBAD936X
bool rfic_command_read(uint16_t addr, uint64_t *data)
{ (void)addr; (void)data; abort(); }
bool rfic_command_write(uint16_t addr, uint64_t data)
{ (void)addr; (void)data; abort(); }
void rfic_command_init(void) { abort(); }
void rfic_command_work(void) { abort(); }
#endif

static void check(uint8_t target, bool write, uint16_t addr,
                  bool expected_success, uint64_t expected_data)
{
    struct pkt_buf packet = {
        .req = { NIOS_PKT_16x64_MAGIC, target,
                 write ? NIOS_PKT_16x64_FLAG_WRITE : 0, 0,
                 (uint8_t)addr, (uint8_t)(addr >> 8) }
    };
    uint8_t expected[NIOS_PKT_LEN];
    pkt_16x64(&packet);
    nios_pkt_16x64_resp_pack(expected, target, write, addr, expected_data,
                            expected_success);
    REQUIRE(memcmp(packet.resp, expected, sizeof(expected)) == 0);
}

int main(void)
{
    const uint8_t tuning_target = 0x02;
    const uint16_t tuning_address = 0;
    uint32_t modes = 1;
#ifdef BLADERF_NIOS_LIBAD936X
    modes |= 2;
#endif
    check(tuning_target, false,
          tuning_address, true,
          modes);
    check(tuning_target, true,
          tuning_address, false, 0);
    check(tuning_target, false, 1, false, 0);
    check(0x7f, false, 0, false, 0);
    printf("PASS: NIOS modes=0x%x; read-only metadata, invalid address/target, no RFIC access\n", modes);
    return 0;
}
