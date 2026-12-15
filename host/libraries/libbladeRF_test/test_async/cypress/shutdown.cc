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

#include "backend/usb/cyapi.c"
#include <stdio.h>
extern "C" {
#include "streaming/sync.h"
#include "streaming/sync_worker.h"
}

int bladerf_devinfo_list_init(struct bladerf_devinfo_list *)
{
    return BLADERF_ERR_UNSUPPORTED;
}

int bladerf_devinfo_list_add(struct bladerf_devinfo_list *,
                             struct bladerf_devinfo *)
{
    return BLADERF_ERR_UNSUPPORTED;
}

struct fixture {
    struct bladerf_stream stream;
    bladerf_cyapi driver;
    CCyBulkEndPoint ep;
    HANDLE ready;
    unsigned int callbacks, initial;
};

static int submit(fixture &f, void *buf, unsigned int timeout = 0)
{
    size_t len = 4;
    MUTEX_LOCK(&f.stream.lock);
    int status = cyapi_submit_stream_buffer(&f.driver, &f.stream, buf, &len,
                                            timeout, false);
    MUTEX_UNLOCK(&f.stream.lock);
    return status;
}

int main()
{
    fixture f = {};
    stream_data queue = {};
    unsigned int sample = 0;
    queue.num_transfers = 2;
    queue.ep = &f.ep;
    f.stream.backend_data = &queue;
    f.stream.state = STREAM_RUNNING;
    MUTEX_INIT(&f.stream.lock);
    COND_INIT(&f.stream.can_submit_buffer);

    fprintf(stderr, "Submitting to a full endpoint with a 30 ms timeout\n");
    DWORD start = GetTickCount();
    int status = submit(f, &sample, 30);
    DWORD elapsed = GetTickCount() - start;
    MUTEX_DESTROY(&f.stream.lock);
    fprintf(stderr, "Submission returned %d after %lu ms\n", status, elapsed);
    return status != BLADERF_ERR_TIMEOUT || elapsed > 1000;
}
