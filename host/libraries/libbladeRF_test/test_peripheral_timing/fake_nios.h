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

#ifndef TEST_NIOS_HAL_H_
#define TEST_NIOS_HAL_H_

#include <stdint.h>

typedef uint8_t alt_u8;
typedef uint32_t alt_u32;

#define COMMAND_UART_BASE 0
#define COMMAND_UART_IRQ 0
#define COMMAND_UART_IRQ_INTERRUPT_CONTROLLER_ID 0
#define CONTROL_BASE 0
#define OPENCORES_I2C_BASE 0
#define PERIPHERAL_SPI_BASE 0x1000
#define RAM_SPAN 65536
#define RFFE_SPI_BASE 0x2000
#define RX_TAMER_BASE 0
#define RX_TRIGGER_CTL_BASE 0
#define TX_TAMER_BASE 0
#define TX_TRIGGER_CTL_BASE 0
#define VCTCXO_TAMER_0_BASE 0
#define VCTCXO_TAMER_0_IRQ 0
#define VCTCXO_TAMER_0_IRQ_INTERRUPT_CONTROLLER_ID 0
#define XB_GPIO_BASE 0
#define XB_GPIO_DIR_BASE 0

#define IORD_8DIRECT(base, offset) 0
#define IORD_32DIRECT(base, offset) 0
#define IOWR_8DIRECT(base, offset, value) do { } while (0)
#define IOWR_16DIRECT(base, offset, value) do { } while (0)
#ifdef BLADERF_TEST_FOXHUNT
#define TONE_GENERATOR_0_BASE 0x9220
#define IOWR_32DIRECT(base, offset, value) foxhunt_write(base, offset, value)
void foxhunt_write(uint32_t base, uint32_t offset, uint32_t value);
uint64_t alt_nticks(void);
uint32_t alt_ticks_per_second(void);
#else
#define IOWR_32DIRECT(base, offset, value) do { } while (0)
#endif

#define IORD_ALTERA_AVALON_PIO_DATA(base) 0
#define IOWR_ALTERA_AVALON_PIO_DATA(base, value) do { } while (0)

#include "alt_types.h"

#define ALT_AVALON_SPI_COMMAND_MERGE 0x01

int alt_avalon_spi_command(alt_u32 base,
                           alt_u32 slave,
                           alt_u32 write_length,
                           const alt_u8 *write_data,
                           alt_u32 read_length,
                           alt_u8 *read_data,
                           alt_u32 flags);

static inline int alt_ic_isr_register(unsigned int controller,
                                      unsigned int irq,
                                      void (*isr)(void *),
                                      void *context,
                                      void *flags)
{
    return 0;
}

static inline int alt_ic_irq_enable(unsigned int controller, unsigned int irq)
{
    return 0;
}

#endif
