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

#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

struct init_resource {
    void *token;
    unsigned int releases;
    bool allocation;
};

static struct {
    init_resource slots[5];
    unsigned int fail_at, attempts, unexpected;
} init_factory;

static init_resource *acquire_slot()
{
    unsigned int i = init_factory.attempts++;
    if (i >= 5) {
        ++init_factory.unexpected;
        return NULL;
    }
    if (i + 1 == init_factory.fail_at) {
        return NULL;
    }
    return &init_factory.slots[i];
}

static void *stream_calloc(size_t n, size_t size)
{
    if (!init_factory.fail_at) {
        return calloc(n, size);
    }
    init_resource *slot = acquire_slot();
    if (slot) {
        slot->allocation = true;
        slot->token      = calloc(n, size);
        return slot->token;
    }
    return NULL;
}

static HANDLE stream_event(LPSECURITY_ATTRIBUTES security,
                           BOOL manual,
                           BOOL signaled,
                           LPCTSTR name)
{
    if (!init_factory.fail_at) {
        return CreateEvent(security, manual, signaled, name);
    }
    init_resource *slot = acquire_slot();
    if (slot) {
        slot->token = slot;
    }
    return slot;
}

static void record_release(void *token, bool allocation)
{
    for (auto &slot : init_factory.slots) {
        if (slot.token == token && slot.allocation == allocation) {
            ++slot.releases;
            return;
        }
    }
    ++init_factory.unexpected;
}

static void stream_free(void *ptr)
{
    if (!init_factory.fail_at) {
        free(ptr);
    } else if (ptr) {
        record_release(ptr, true);
    }
}

static BOOL stream_close(HANDLE handle)
{
    if (!init_factory.fail_at) {
        return CloseHandle(handle);
    }
    if (handle) {
        record_release(handle, false);
    } else {
        ++init_factory.unexpected;
    }
    return TRUE;
}

#pragma push_macro("CreateEvent")
#undef CreateEvent
#define CreateEvent stream_event
#define CloseHandle stream_close
#define calloc stream_calloc
#define free stream_free
#include "backend/usb/cyapi.c"
#undef free
#undef calloc
#undef CloseHandle
#pragma pop_macro("CreateEvent")

static int init_ownership()
{
    bool passed = true;
    for (unsigned int step = 1; step <= 6; ++step) {
        init_factory                 = {};
        init_factory.fail_at         = step;
        struct bladerf_stream stream = {};
        MUTEX_INIT(&stream.lock);
        int status = cyapi_init_stream(NULL, &stream, 2);
        bool ok    = status == (step == 6 ? 0 : BLADERF_ERR_MEM) &&
                     (stream.backend_data != NULL) == (step == 6);
        if (stream.backend_data) {
            for (auto &slot : init_factory.slots) {
                ok &= slot.releases == 0;
            }
            cyapi_deinit_stream(NULL, &stream);
        }
        for (unsigned int i = 0; i < 5; ++i) {
            const init_resource &slot = init_factory.slots[i];
            bool acquired             = i + 1 < step;
            ok &= (slot.token != NULL) == acquired && slot.releases == acquired;
            if (slot.allocation) {
                free(slot.token);
            }
        }
        ok &= !stream.backend_data && !init_factory.unexpected &&
              init_factory.attempts == (step < 6 ? step : 5);
        MUTEX_DESTROY(&stream.lock);
        printf("CyAPI init step=%u status=%d %s\n", step, status,
               ok ? "pass" : "fail");
        passed &= ok;
    }
    init_factory = {};
    return !passed;
}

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

static void *CALL_CONV callback(bladerf *,
                                struct bladerf_stream *s,
                                bladerf_metadata *,
                                void *buffer,
                                size_t,
                                void *ctx)
{
    fixture *f     = static_cast<fixture *>(ctx);
    unsigned int i = f->callbacks++;
    SetEvent(f->ready);
    if (!buffer && i < f->initial) {
        return s->buffers[i];
    }
    return BLADERF_STREAM_NO_DATA;
}

static DWORD WINAPI run(void *ctx)
{
    fixture *f = static_cast<fixture *>(ctx);
    return cyapi_stream(&f->driver, &f->stream, f->stream.layout);
}

static int submit(fixture &f, void *buf, unsigned int timeout = 0)
{
    size_t len = 4;
    MUTEX_LOCK(&f.stream.lock);
    int status = cyapi_submit_stream_buffer(&f.driver, &f.stream, buf, &len,
                                            timeout, false);
    MUTEX_UNLOCK(&f.stream.lock);
    return status;
}

struct sync_start {
    bladerf_cyapi driver;
    struct bladerf_sync sync;
    HANDLE allow_start;
    unsigned int hold_ms;
    uint32_t samples[4096];
};

static int sync_version(bladerf *, struct bladerf_version *version)
{
    version->major = 2;
    version->minor = 6;
    return 0;
}

static int init_sync_stream(struct bladerf_stream *stream, size_t transfers)
{
    sync_start *f = static_cast<sync_start *>(stream->dev->backend_data);
    return cyapi_init_stream(&f->driver, stream, transfers);
}

static void deinit_sync_stream(struct bladerf_stream *stream)
{
    sync_start *f = static_cast<sync_start *>(stream->dev->backend_data);
    cyapi_deinit_stream(&f->driver, stream);
}

static int run_sync_stream(struct bladerf_stream *stream,
                           bladerf_channel_layout layout)
{
    sync_start *f = static_cast<sync_start *>(stream->dev->backend_data);
    DWORD wait    = WaitForSingleObject(f->allow_start, f->hold_ms);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_TIMEOUT) {
        return BLADERF_ERR_UNEXPECTED;
    }
    return cyapi_stream(&f->driver, stream, layout);
}

static int submit_sync_stream(struct bladerf_stream *stream,
                              void *buffer,
                              size_t *length,
                              unsigned int timeout,
                              bool nonblock)
{
    return cyapi_submit_stream_buffer(stream->dev->backend_data, stream, buffer,
                                      length, timeout, nonblock);
}

static int test_sync_start()
{
    CCyUSBDevice usb(NULL, driver_guid);
    CCyBulkEndPoint ep           = {};
    sync_start f                 = {};
    struct board_fns board       = {};
    struct backend_fns backend   = {};
    struct bladerf dev           = {};
    board.get_fw_version         = sync_version;
    backend.init_stream          = init_sync_stream;
    backend.deinit_stream        = deinit_sync_stream;
    backend.stream               = run_sync_stream;
    backend.submit_stream_buffer = submit_sync_stream;
    dev.board                    = &board;
    dev.backend                  = &backend;
    dev.backend_data             = &f;
    f.driver.dev                 = &usb;
    usb.EndPoints[1]             = &ep;
    ep.Address                   = SAMPLE_EP_OUT;
    ep.submitted                 = CreateEvent(NULL, TRUE, FALSE, NULL);
    f.allow_start                = CreateEvent(NULL, TRUE, FALSE, NULL);
    for (size_t i = 0; i < 4096; ++i) {
        f.samples[i] = (uint32_t)i + 1;
    }

    bool ok = true;
    for (unsigned int expire = 0; expire <= 1; ++expire) {
        ResetEvent(ep.submitted);
        ResetEvent(f.allow_start);
        ep.finishes = ep.canceled = ep.premature = 0;
        f.hold_ms                                = expire ? 1500 : 200;
        if (sync_init(&f.sync, &dev, BLADERF_TX_X1, BLADERF_FORMAT_SC16_Q11, 4,
                      4096, USB_MSG_SIZE_SS, 2, 1000) != 0) {
            ok = false;
            break;
        }
        int status =
            sync_tx(&f.sync, f.samples, 4096, NULL, expire ? 100 : 2000);
        SetEvent(f.allow_start);
        bool submitted =
            WaitForSingleObject(ep.submitted, 200) == WAIT_OBJECT_0;
        struct bladerf_stream *stream = f.sync.worker->stream;
        bool payload                  = false;
        MUTEX_LOCK(&stream->lock);
        if (submitted && ep.pending[0]) {
            struct transfer *slot = &get_stream_data(stream)->transfers[0];
            payload = memcmp(slot->buffer, f.samples, sizeof(f.samples)) == 0;
            SetEvent(ep.pending[0]->hEvent);
        }
        MUTEX_UNLOCK(&stream->lock);
        int stopped =
            submitted ? sync_retire_tx(&f.sync, true) : sync_deinit(&f.sync);
        bool passed = !stopped && !ep.canceled && !ep.premature;
        if (expire) {
            passed &=
                status == BLADERF_ERR_TIMEOUT && !submitted && !ep.finishes;
        } else {
            passed &= status == 0 && payload && ep.finishes == 1;
        }
        printf(
            "sync startup expire=%d status=%d submitted=%d completed=%u %s\n",
            expire, status, submitted, ep.finishes, passed ? "pass" : "fail");
        ok &= passed;
    }
    for (unsigned int delivered = 0; delivered <= 1; ++delivered) {
        ResetEvent(ep.submitted);
        ep.completed_bytes = delivered ? USB_MSG_SIZE_SS : 0;
        ep.finishes = ep.canceled = ep.premature = 0;
        if (sync_init(&f.sync, &dev, BLADERF_TX_X1, BLADERF_FORMAT_SC16_Q11_META,
                      4, 2048, USB_MSG_SIZE_SS, 1, 0) != 0) {
            ok = false;
            break;
        }
        struct bladerf_metadata meta = {};
        meta.flags = BLADERF_META_FLAG_TX_BURST_START | BLADERF_META_FLAG_TX_BURST_END;
        meta.timestamp = 1000000;
        struct bladerf_stream *tx = f.sync.worker->stream;
        int status = sync_tx(&f.sync, f.samples, 1, &meta, 1000);
        bool submitted = WaitForSingleObject(ep.submitted, 200) == WAIT_OBJECT_0;
        MUTEX_LOCK(&tx->lock);
        tx->retiring = true;
        int stop = submit_sync_stream(tx, BLADERF_STREAM_SHUTDOWN, NULL, 0, false);
        if (delivered && ep.pending[0]) {
            SetEvent(ep.pending[0]->hEvent);
        }
        MUTEX_UNLOCK(&tx->lock);
        const int retired = sync_retire_tx(&f.sync, true);
        const uint64_t expected = delivered ? 1002044 : 0;
        printf("Late TX delivered=%u end=%llu expected=%llu\n", delivered,
               (unsigned long long)f.sync.meta.last_burst_end,
               (unsigned long long)expected);
        ok &= !status && submitted && !stop && !retired && ep.finishes == 1 &&
              ep.canceled == 1 - delivered && !ep.premature &&
              f.sync.meta.last_burst_end == expected;
    }
    CloseHandle(f.allow_start);
    CloseHandle(ep.submitted);
    return !ok;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--sync-start") == 0) {
        return test_sync_start();
    }
    if (argc == 2 && strcmp(argv[1], "--init-ownership") == 0) {
        return init_ownership();
    }
    CCyUSBDevice dev(NULL, driver_guid);
    fixture f                   = {};
    f.driver.dev                = &dev;
    dev.EndPoints[1]            = &f.ep;
    unsigned int samples[2]     = {};
    void *buffers[]             = { &samples[0], &samples[1] };
    f.stream.buffers            = buffers;
    f.stream.samples_per_buffer = 1;
    f.stream.num_buffers             = 2;
    f.stream.cb                      = callback;
    f.stream.user_data               = &f;
    struct backend_fns raw_backend   = {};
    struct bladerf raw_dev           = {};
    raw_backend.submit_stream_buffer = submit_sync_stream;
    raw_dev.backend                  = &raw_backend;
    raw_dev.backend_data             = &f.driver;
    f.stream.dev                     = &raw_dev;
    COND_INIT(&f.stream.stream_started);
    MUTEX_INIT(&f.stream.lock);
    COND_INIT(&f.stream.can_submit_buffer);
    f.ready        = CreateEvent(NULL, TRUE, FALSE, NULL);
    f.ep.submitted = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (cyapi_init_stream(&f.driver, &f.stream, 2)) {
        return 1;
    }

    const char *names[] = {
        "pending RX",  "idle TX",        "finite TX drain",
        "USB failure", "finite timeout", "startup stop",
        "external TX", "submit timeout", "finite TX drain timeout"
    };
    enum {
        pending_rx,
        idle_tx,
        drain_tx,
        usb_failure,
        transfer_timeout,
        startup_stop,
        external_tx,
        submit_timeout,
        drain_timeout
    };
    bool failed = false;
    for (unsigned int n = 0; n < sizeof(names) / sizeof(names[0]); ++n) {
        if (argc > 1 && strcmp(names[n], argv[1]) != 0) {
            continue;
        }
        const bool tx    = n == idle_tx || n == drain_tx || n == external_tx ||
                           n == drain_timeout;
        const bool drain = n == drain_tx || n == drain_timeout;
        f.stream.state   = STREAM_IDLE;
        submit(f, BLADERF_STREAM_SHUTDOWN);
        f.stream.state             = STREAM_RUNNING;
        f.stream.error_code        = 0;
        f.stream.layout            = tx ? BLADERF_TX_X1 : BLADERF_RX_X1;
        f.stream.drain_on_shutdown = drain;
        f.stream.transfer_timeout =
            (n == transfer_timeout || n == drain_timeout) ? 100
                                                          : (drain ? 1000 : 0);
        f.ep.Address  = tx ? SAMPLE_EP_OUT : SAMPLE_EP_IN;
        f.ep.finishes = f.ep.canceled = f.ep.premature = f.callbacks = 0;
        f.initial = drain ? 2 : 0;
        f.ep.fail = n == usb_failure;
        ResetEvent(f.ready);
        ResetEvent(f.ep.submitted);
        if (n == startup_stop) {
            submit(f, BLADERF_STREAM_SHUTDOWN);
        }
        if (n == external_tx) {
            size_t length = sizeof(samples[0]);
            failed |= async_submit_stream_buffer(&f.stream, buffers[0], &length,
                                                 0, true, false) !=
                      BLADERF_ERR_WOULD_BLOCK;
        }
        HANDLE thread = CreateThread(NULL, 0, run, &f, 0, NULL);
        bool ok       = thread != NULL;
        if (ok && n != startup_stop) {
            ok = WaitForSingleObject(tx ? f.ready : f.ep.submitted, 1500) ==
                 WAIT_OBJECT_0;
            if (n == external_tx) {
                ok = ok && submit(f, buffers[0]) == 0;
            }
            if (n == submit_timeout) {
                ok = ok && submit(f, buffers[0], 30) == BLADERF_ERR_TIMEOUT;
            }
            if (n != usb_failure && n != transfer_timeout) {
                ok = ok && submit(f, BLADERF_STREAM_SHUTDOWN) == 0;
                ok = ok && submit(f, BLADERF_STREAM_SHUTDOWN) == 0;
            }
            if (n == drain_tx || n == usb_failure) {
                MUTEX_LOCK(&f.stream.lock);
                for (auto slot : f.ep.pending) {
                    if (slot) {
                        SetEvent(slot->hEvent);
                    }
                }
                MUTEX_UNLOCK(&f.stream.lock);
            }
        }
        bool joined =
            thread && WaitForSingleObject(thread, 1500) == WAIT_OBJECT_0;
        if (!joined && thread) {
            /* Release actual pending transfers and idle waiters on failure. */
            MUTEX_LOCK(&f.stream.lock);
            f.stream.drain_on_shutdown = false;
            f.stream.state             = STREAM_SHUTTING_DOWN;
            f.ep.fail                  = true;
            f.ep.Abort();
            COND_BROADCAST(&f.stream.can_submit_buffer);
            MUTEX_UNLOCK(&f.stream.lock);
            WaitForSingleObject(thread, INFINITE);
        }
        if (thread) {
            CloseHandle(thread);
        }
        int error = n == usb_failure
                        ? BLADERF_ERR_IO
                        : ((n == transfer_timeout || n == drain_timeout)
                               ? BLADERF_ERR_TIMEOUT
                               : 0);
        ok = ok && joined && f.stream.state == STREAM_DONE &&
             f.stream.error_code == error && !f.ep.premature &&
             (n != drain_tx ||
              (f.ep.finishes == 2 && !f.ep.canceled && f.callbacks == 2)) &&
             (n != startup_stop || !f.ep.finishes) &&
             (n != external_tx || f.ep.finishes == 1);
        printf("%s: %s (error=%d finished=%u canceled=%u premature=%u)\n",
               names[n], ok ? "pass" : "fail", f.stream.error_code,
               f.ep.finishes, f.ep.canceled, f.ep.premature);
        failed |= !ok;
    }
    cyapi_deinit_stream(&f.driver, &f.stream);
    CloseHandle(f.ep.submitted);
    CloseHandle(f.ready);
    MUTEX_DESTROY(&f.stream.lock);
    return failed;
}
