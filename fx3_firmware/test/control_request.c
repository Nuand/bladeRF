/*
 * bladeRF FX3 control request test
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

#include <assert.h>
#include <stdio.h>
#include "cyu3usb.h"

static inline __attribute__((always_inline))
CyBool_t NuandHandleVendorRequest(uint8_t, uint16_t, uint16_t, uint16_t);
#define main firmware_main
#include "../src/bladeRF.c"
#undef main

static unsigned stalls, reads, writes;

CyU3PReturnStatus_t CyU3PUsbStall(uint8_t ep, CyBool_t stall, CyBool_t toggle)
{
    assert(stall && !toggle);
    stalls++;
    return CY_U3P_SUCCESS;
}

CyU3PReturnStatus_t CyU3PUsbSendEP0Data(uint16_t count, uint8_t *buffer)
{
    reads++;
    return CY_U3P_SUCCESS;
}

CyU3PReturnStatus_t CyU3PUsbGetEP0Data(uint16_t count, uint8_t *buffer,
                                       uint16_t *actual)
{
    *actual = count;
    writes++;
    return CY_U3P_SUCCESS;
}

int main(void)
{
    glDeviceReady = CyTrue;
    glCalCacheValid = CyFalse;
    NuandHandleVendorRequest(BLADE_USB_CMD_READ_CAL_CACHE, 0, 0, 1);
    glCalCacheValid = CyTrue;
    NuandHandleVendorRequest(BLADE_USB_CMD_READ_CAL_CACHE, 0, sizeof(glCal), 1);
    NuandHandleVendorRequest(BLADE_USB_CMD_READ_PAGE_BUFFER, 0,
                             sizeof(glPageBuffer), 1);
    NuandHandleVendorRequest(BLADE_USB_CMD_WRITE_PAGE_BUFFER, 0,
                             sizeof(glPageBuffer), 1);
    if (stalls != 4 || reads || writes) {
        fprintf(stderr, "Rejected requests: stalls=%u reads=%u writes=%u\n",
                stalls, reads, writes);
        return 1;
    }

    NuandHandleVendorRequest(BLADE_USB_CMD_READ_CAL_CACHE, 0, 0, 1);
    NuandHandleVendorRequest(BLADE_USB_CMD_READ_PAGE_BUFFER, 0,
                             sizeof(glPageBuffer) - 1, 1);
    NuandHandleVendorRequest(BLADE_USB_CMD_WRITE_PAGE_BUFFER, 0,
                             sizeof(glPageBuffer) - 1, 1);
    return stalls != 4 || reads != 2 || writes != 1;
}
