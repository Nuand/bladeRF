/*
 * bladeRF FX3 endpoint reset test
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
#include <stdlib.h>
#include "cyu3utils.h"

#define main firmware_main
#include "../src/bladeRF.c"
#undef main

CyU3PReturnStatus_t NuandRFLinkResetEndpoint(uint8_t endpoint);

enum step { PAUSE, WAIT, RESET_DMA, FLUSH, RESET_EP, REARM, RESUME, DONE };
static enum step next, fail;
static uint8_t endpoint;
static CyU3PDmaChannel *channel;
static CyU3PUSBSpeed_t speed;
static bool waiting_for_erdy;
static CyU3PReturnStatus_t erdy_status = CY_U3P_SUCCESS;

static CyU3PReturnStatus_t perform(enum step step)
{
    if (step != next) {
        fprintf(stderr, "endpoint %02x expected step %u, got %u\n",
                endpoint, next, step);
        abort();
    }
    next++;
    if (step == fail) {
        if (step == PAUSE) {
            next = DONE;
        } else if (step != RESUME) {
            next = RESUME;
        }
        return CY_U3P_ERROR_FAILURE;
    }
    return CY_U3P_SUCCESS;
}

CyU3PReturnStatus_t CyU3PUsbSetEpNak(uint8_t ep, CyBool_t nak)
{
    assert(ep == endpoint);
    if (nak) {
        return perform(PAUSE);
    }
    return perform(RESUME);
}

void CyU3PBusyWait(uint16_t us)
{
    assert(us >= 125);
    perform(WAIT);
}

CyU3PReturnStatus_t CyU3PDmaChannelReset(CyU3PDmaChannel *handle)
{
    assert(handle);
    channel = handle;
    return perform(RESET_DMA);
}

CyU3PReturnStatus_t CyU3PUsbFlushEp(uint8_t ep)
{
    assert(ep == endpoint);
    return perform(FLUSH);
}

CyU3PReturnStatus_t CyU3PUsbResetEp(uint8_t ep)
{
    assert(ep == endpoint);
    return perform(RESET_EP);
}

CyU3PReturnStatus_t CyU3PDmaChannelSetXfer(CyU3PDmaChannel *handle, uint32_t count)
{
    assert(handle == channel && count == 0);
    return perform(REARM);
}

CyU3PUSBSpeed_t CyU3PUsbGetSpeed(void)
{
    return speed;
}

CyU3PReturnStatus_t CyU3PUsbSendErdy(uint8_t ep, uint16_t stream)
{
    assert(next == DONE && fail == DONE);
    assert(ep == endpoint && stream == 0 && waiting_for_erdy);
    waiting_for_erdy = false;
    return erdy_status;
}

bool logger_record(uint8_t file_id, uint16_t line, uint16_t data)
{
    return true;
}

static void test_endpoints(CyU3PUSBSpeed_t usb_speed)
{
    speed = usb_speed;
    const uint8_t endpoints[] = { BLADE_RF_SAMPLE_EP_CONSUMER,
                                  BLADE_RF_SAMPLE_EP_PRODUCER,
                                  BLADE_UART_EP_CONSUMER,
                                  BLADE_UART_EP_PRODUCER };

    for (unsigned i = 0; i < sizeof(endpoints); i++) {
        endpoint = endpoints[i];
        const enum step cases[] = { DONE, PAUSE, RESET_DMA, FLUSH,
                                    RESET_EP, REARM, RESUME };
        for (unsigned j = 0; j < sizeof(cases) / sizeof(cases[0]); j++) {
            next = PAUSE;
            fail = cases[j];
            waiting_for_erdy = speed == CY_U3P_SUPER_SPEED &&
                               endpoint == BLADE_RF_SAMPLE_EP_CONSUMER;
            CyU3PReturnStatus_t status = NuandRFLinkResetEndpoint(endpoint);
            assert(next == DONE);
            if (fail == DONE) {
                assert(status == CY_U3P_SUCCESS);
                assert(!waiting_for_erdy);
            } else {
                assert(status == CY_U3P_ERROR_FAILURE);
            }
        }
    }
}

int main(void)
{
    test_endpoints(CY_U3P_HIGH_SPEED);
    test_endpoints(CY_U3P_SUPER_SPEED);

    speed = CY_U3P_SUPER_SPEED;
    endpoint = BLADE_RF_SAMPLE_EP_CONSUMER;
    next = PAUSE;
    fail = DONE;
    waiting_for_erdy = true;
    erdy_status = CY_U3P_ERROR_FAILURE;
    CyU3PReturnStatus_t status = NuandRFLinkResetEndpoint(endpoint);
    assert(status == CY_U3P_ERROR_FAILURE && !waiting_for_erdy);
    return 0;
}
