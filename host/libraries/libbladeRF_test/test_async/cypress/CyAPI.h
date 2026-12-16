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

#pragma once
#include <windows.h>

/* Only the asynchronous bulk endpoint has a transport in this fixture. */
enum {
    XMODE_DIRECT,
    DIR_FROM_DEVICE,
    DIR_TO_DEVICE,
    REQ_CLASS,
    REQ_STD,
    REQ_VENDOR,
    TGT_DEVICE,
    TGT_ENDPT,
    TGT_INTFC,
    TGT_OTHER
};

struct CCyBulkEndPoint {
    int Address, XferMode;
    HANDLE submitted;
    OVERLAPPED *pending[2];
    unsigned int finishes, canceled, premature;
    LONG completed_bytes = 4;
    bool fail;

    PUCHAR BeginDataXfer(PUCHAR buf, LONG, OVERLAPPED *ov)
    {
        for (auto &slot : pending) {
            if (slot == NULL) {
                slot = ov;
                ResetEvent(ov->hEvent);
                SetEvent(submitted);
                return buf;
            }
        }
        return NULL;
    }

    bool WaitForXfer(OVERLAPPED *ov, ULONG ms)
    {
        /* Bound a legacy backend waiting here for shutdown. */
        return WaitForSingleObject(ov->hEvent, ms == INFINITE ? 1000 : ms) ==
               WAIT_OBJECT_0;
    }

    bool FinishDataXfer(PUCHAR, LONG &len, OVERLAPPED *ov, PUCHAR handle)
    {
        for (auto &slot : pending) {
            if (slot == ov && handle && WaitForXfer(ov, 0)) {
                slot = NULL;
                ++finishes;
                len = completed_bytes;
                return !fail;
            }
        }
        ++premature;
        return false;
    }

    bool Abort()
    {
        for (auto slot : pending) {
            if (slot && !WaitForXfer(slot, 0)) {
                ++canceled;
                SetEvent(slot->hEvent);
            }
        }
        return true;
    }

    bool Reset()
    {
        return true;
    }
    bool XferData(PUCHAR, LONG &)
    {
        return false;
    }
};

struct CCyUSBDevice {
    struct {
        int Direction, ReqType, Target, MaxPktSize, ReqCode, Index, Value;
        ULONG TimeOut;
        bool XferData(PUCHAR, LONG &)
        {
            return false;
        }
    } *ControlEndPt;
    CCyBulkEndPoint *EndPoints[2];
    int VendorID, ProductID, USBAddress;
    bool bHighSpeed, bSuperSpeed;
    wchar_t SerialNumber[1];
    CCyUSBDevice(HANDLE, GUID) {}
    int DeviceCount()
    {
        return 0;
    }
    int EndPointCount()
    {
        return 2;
    }
    bool Open(int)
    {
        return false;
    }
    void Close() {}
    bool SetAltIntfc(int)
    {
        return false;
    }
};
