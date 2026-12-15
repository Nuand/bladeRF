/*
 * bladeRF FX3 FPGA DMA allocation test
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
#include <cyu3gpio.h>
#include <cyu3os.h>
#include <cyu3usb.h>
#include <cyu3spi.h>
#include "src/bladeRF.h"
#include "src/gpif.h"
#include "src/spi_flash_lib.h"

static unsigned allocations, starts, stops, spi_calls;
uint32_t glAppMode;

#define CyU3PMemSet memset
#define CyU3PUsbGetSpeed() CY_U3P_NOT_CONNECTED
#define NuandAllowSuspend(allow) ((void)0)
#define NuandGPIOReconfigure(...) ((void)0)
#define NuandConfigureGpif(config) CY_U3P_SUCCESS
#define CyU3PSetEpConfig(...) CY_U3P_SUCCESS
#define CyU3PUsbFlushEp(ep) ((void)0)
#define CyU3PDmaChannelCreate(...) (++starts, CY_U3P_SUCCESS)
#define CyU3PDmaChannelSetXfer(...) CY_U3P_SUCCESS
#define CyU3PDmaChannelReset(handle) ((void)0)
#define CyU3PDmaChannelDestroy(handle) (++stops)
#define CyU3PDmaBufferAlloc(size) (++allocations, NULL)
#define CyU3PDmaBufferFree(ptr) ((void)0)
#define CyU3PGpioSetValue(...) CY_U3P_ERROR_FAILURE
#define CyFxSpiInit(size) (++spi_calls, CY_U3P_SUCCESS)
#define CyFxSpiFastRead(enable) ((void)0)
#define CyU3PSpiSetClock(rate) CY_U3P_SUCCESS
#define CyU3PSpiDeInit() ((void)0)

#include "../src/fpga.c"

int main(void)
{
    CyBool_t loaded = NuandLoadFromFlash(2632660);
    if (loaded || allocations != 1 || starts != 1 || stops != 1 ||
        glAppMode != MODE_NO_CONFIG || spi_calls) {
        fprintf(stderr, "DMA allocation failure: starts=%u stops=%u SPI=%u\n",
                starts, stops, spi_calls);
        return 1;
    }
    return 0;
}
