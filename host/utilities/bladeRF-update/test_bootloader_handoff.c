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

#include <libusb.h>
#include <stdarg.h>

static int mock_port_numbers(libusb_device *dev, uint8_t *ports, int capacity);

#define libusb_get_port_numbers mock_port_numbers
#define main updater_main
#include "bladeRF-update.c"
#undef main

static char mixed[] =
    "{\"libbladeRF\":{\"latest\":\"v2.7.0\"},"
    "\"firmware\":{\"latest\":\"v2.6.1\",\"versions\":{\"v2.6.1\":"
    "{\"filename\":\"fw.img\",\"md5\":\"a\",\"sha256\":\"b\"}}},"
    "\"fpga\":{\"latest\":\"v0.16.1\",\"versions\":{\"v0.16.1\":{\"files\":{"
    "\"hostedx40\":{\"version\":\"v0.16.0\",\"md5\":\"a\",\"sha256\":\"b\"},"
    "\"hostedxA4\":{\"md5\":\"c\",\"sha256\":\"d\"}}}}}}";

static struct bladerf_devinfo boot = {
    .backend = BLADERF_BACKEND_LIBUSB, .usb_bus = 1, .usb_addr = 4,
};
static struct bladerf_devinfo normal[] = {
    { .backend = BLADERF_BACKEND_LIBUSB, .usb_bus = 1, .usb_addr = 5,
      .serial = "abcd" },
    { .backend = BLADERF_BACKEND_LIBUSB, .usb_bus = 1, .usb_addr = 6,
      .serial = "1234", .instance = 1 },
};
static unsigned int polls, target_after;
static int boot_count = 1;
static bool topology_available, reopen_other;
static int loads, opens, closes, opened_addr;
static bool fail_open;
static int boot_queries;
static struct MemoryStruct *response;

CURLcode __wrap_curl_easy_setopt(CURL *curl, CURLoption option, ...)
{
    if (option == CURLOPT_WRITEDATA) {
        va_list args;
        va_start(args, option);
        response = va_arg(args, struct MemoryStruct *);
        va_end(args);
    }
    return CURLE_OK;
}

CURLcode __wrap_curl_easy_perform(CURL *curl)
{
    size_t size = strlen(mixed);
    if (!response || write_callback(mixed, 1, size, response) != size) {
        return CURLE_WRITE_ERROR;
    }
    response = NULL;
    return CURLE_OK;
}

int bladerf_get_bootloader_list(struct bladerf_devinfo **list)
{
    ++boot_queries;
    *list = &boot;
    return boot_count;
}

int bladerf_get_device_list(struct bladerf_devinfo **list)
{
    *list = normal;
    ++polls;
    return target_after && polls >= target_after ? 2 : 1;
}

void bladerf_free_device_list(struct bladerf_devinfo *list)
{
}

int bladerf_load_fw_from_bootloader(const char *id, bladerf_backend backend,
                                    uint8_t bus, uint8_t addr, const char *file)
{
    ++loads;
    if (backend != boot.backend || bus != boot.usb_bus || addr != boot.usb_addr) {
        return BLADERF_ERR_INVAL;
    }
    return 0;
}

int bladerf_open_with_devinfo(struct bladerf **dev, struct bladerf_devinfo *info)
{
    struct bladerf_devinfo accessible = normal[1];
    accessible.instance = 0;
    ++opens;
    opened_addr = info->usb_addr;
    if (fail_open || info->backend != accessible.backend ||
        info->usb_bus != accessible.usb_bus || info->usb_addr != accessible.usb_addr ||
        strcmp(info->serial, accessible.serial) ||
        !bladerf_devinfo_matches(&accessible, info)) {
        return BLADERF_ERR_NODEV;
    }
    *dev = (struct bladerf *)&normal[0];
    if (!reopen_other && info->usb_addr == normal[1].usb_addr) {
        *dev = (struct bladerf *)&normal[1];
    }
    return 0;
}

int bladerf_get_devinfo(struct bladerf *dev, struct bladerf_devinfo *info)
{
    *info = *(struct bladerf_devinfo *)dev;
    return 0;
}

void bladerf_close(struct bladerf *dev)
{
    ++closes;
}

int libusb_init(libusb_context **ctx)
{
    *ctx = (libusb_context *)&boot;
    return 0;
}

void libusb_exit(libusb_context *ctx)
{
}

ssize_t libusb_get_device_list(libusb_context *ctx, libusb_device ***list)
{
    static libusb_device *devices[] = {
        (libusb_device *)&boot, (libusb_device *)&normal[0],
        (libusb_device *)&normal[1], NULL,
    };
    *list = devices;
    return 3;
}

void libusb_free_device_list(libusb_device **list, int unref)
{
}

uint8_t libusb_get_bus_number(libusb_device *dev)
{
    return ((struct bladerf_devinfo *)dev)->usb_bus;
}

uint8_t libusb_get_device_address(libusb_device *dev)
{
    return ((struct bladerf_devinfo *)dev)->usb_addr;
}

static int mock_port_numbers(libusb_device *dev, uint8_t *ports, int capacity)
{
    if (!topology_available || capacity < 2) {
        return LIBUSB_ERROR_NOT_SUPPORTED;
    }
    ports[0] = dev == (libusb_device *)&normal[0] ? 3 : 2;
    ports[1] = 1;
    return 2;
}

unsigned int __wrap_sleep(unsigned int seconds)
{
    return 0;
}

int __wrap_mkdir(const char *path, mode_t mode)
{
    errno = EEXIST;
    return -1;
}

static const struct bladerf_version installed = { 2, 10, 12, "2.10.12-git" };

static bool fail_fw_read;

void bladerf_version(struct bladerf_version *version)
{
    *version = installed;
}

int bladerf_fw_version(struct bladerf *dev, struct bladerf_version *version)
{
    if (fail_fw_read) {
        return BLADERF_ERR_IO;
    }
    *version = installed;
    return 0;
}

static bladerf_fpga_size fpga_size;

int bladerf_get_fpga_size(struct bladerf *dev, bladerf_fpga_size *size)
{
    *size = fpga_size;
    return 0;
}

int bladerf_fpga_version(struct bladerf *dev, struct bladerf_version *version)
{
    *version = installed;
    if (fpga_size != BLADERF_FPGA_UNKNOWN) {
        *version = (struct bladerf_version){ 0, 16, 0, "0.16.0" };
    }
    return 0;
}

static int check_versions(void)
{
    const struct {
        const char *release;
        bool valid, current;
    } cases[] = {
        { "v1.99.99", true, true }, { "v2.9.99", true, true },
        { "v2.10.9", true, true },  { "v2.10.12", true, true },
        { "v2.10.13", true, false }, { "v2.11.0", true, false },
        { "v3.0.0", true, false },  { "v2.10", false, false },
        { "v2.65536.0", false, false },
    };
    int failures = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char manifest[512];
        const char *v = cases[i].release;
        UpdateInfo info = { 0 };
        snprintf(manifest, sizeof(manifest),
                 "{\"libbladeRF\":{\"latest\":\"%s\"},"
                 "\"firmware\":{\"latest\":\"%s\",\"versions\":{\"%s\":"
                 "{\"filename\":\"fw.img\",\"md5\":\"a\",\"sha256\":\"b\"}}},"
                 "\"fpga\":{\"latest\":\"%s\",\"versions\":{\"%s\":{\"files\":{"
                 "\"hostedxA4\":{\"md5\":\"a\",\"sha256\":\"b\"}}}}}}",
                 v, v, v, v, v);
        bool valid = parse_json(manifest, &info);
        bool passed = valid == cases[i].valid;
        if (valid) {
            bool lib = check_libbladerf_version(&info);
            bool fw = check_fx3_version(&info, NULL);
            bool fpga = check_fpga_version(&info, NULL);
            passed = passed && lib == cases[i].current &&
                     fw == cases[i].current && fpga == cases[i].current;
            fail_fw_read = true;
            int fw_status = check_fx3_version(&info, NULL);
            fail_fw_read = false;
            if (fw_status != BLADERF_ERR_IO) {
                passed = false;
            }
            for (int j = 0; j < info.num_fpga_versions; ++j) {
                free(info.fpga_versions[j].files);
            }
            free(info.fpga_versions);
        }
        if (!passed) {
            fprintf(stderr, "Incorrect update decision for %s\n", v);
            ++failures;
        }
    }
    UpdateInfo info = { 0 };
    if (!parse_json(mixed, &info)) {
        return 1;
    }
    fpga_size = BLADERF_FPGA_40KLE;
    bool classic_current = check_fpga_version(&info, NULL);
    fpga_size = BLADERF_FPGA_A4;
    bool micro_current = check_fpga_version(&info, NULL);
    free(info.fpga_versions[0].files);
    free(info.fpga_versions);
    if (!classic_current || micro_current) {
        fprintf(stderr, "Incorrect hosted version for x40 or xA4 at v0.16.0\n");
        ++failures;
    }
    return failures != 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--versions") == 0) {
        return check_versions();
    }
    const UpdateInfo update = { .firmware.filename = "null" };
    const struct {
        const char *name;
        unsigned int after;
        bool topology;
        bool other_bus;
        bool reopen_other;
        bool expect_target;
    } cases[] = {
        { "absent", 0, true, false, false, false },
        { "delayed", 2, true, false, false, true },
        { "changed address", 1, true, false, false, true },
        { "same path on another bus", 1, true, true, false, false },
        { "unavailable topology", 1, false, false, false, false },
        { "open returned another port", 1, true, false, true, false },
    };
    int failures = 0;

    if (setenv("BLADERF_SEARCH_DIR", "/dev", 1)) {
        return EXIT_FAILURE;
    }
    char *args[] = { "bladeRF-update", "-d", "libusb:instance=0", NULL };
    fail_open = true;
    int result = updater_main(3, args);
    fail_open = false;
    if (!result || opens != 1 || opened_addr != normal[0].usb_addr ||
        boot_queries || loads) {
        fprintf(stderr, "Selected radio open failed: exit=%d opens=%d boot queries=%d\n",
                result, opens, boot_queries);
        ++failures;
    }
    opens = 0;
    target_after = 1;
    topology_available = true;
    args[2] = "libusb:instance=1";
    result = updater_main(3, args);
    if (result || opens != 1 || opened_addr != normal[1].usb_addr ||
        closes != 1 || boot_queries || loads) {
        fprintf(stderr, "Renumbered radio: exit=%d opens=%d closes=%d\n",
                result, opens, closes);
        ++failures;
    }
    opens = closes = 0;
    const char *unmatched[] = { "*:serial=abcd", "cypress:device=1:4" };
    for (size_t i = 0; i < sizeof(unmatched) / sizeof(unmatched[0]); ++i) {
        struct bladerf *dev = NULL;
        loads = opens = 0;
        int status = check_and_load_bootloader(&update, &dev, true, unmatched[i]);
        if (status != BLADERF_ERR_NODEV || dev || loads || opens) {
            fprintf(stderr, "Unmatched bootloader: status=%d loads=%d opens=%d\n",
                    status, loads, opens);
            ++failures;
        }
    }
    struct bladerf_devinfo selected;
    if (select_device("*:serial=ab", false, &selected) != 0 ||
        selected.usb_addr != normal[0].usb_addr) {
        fprintf(stderr, "Serial prefix matched the wrong device\n");
        ++failures;
    }
    target_after = 0;
    if (select_device("*:serial=abcdef", false, &selected) != BLADERF_ERR_NODEV) {
        fprintf(stderr, "Truncated device serial matched a longer selector\n");
        ++failures;
    }
    boot_count = 0;
    struct bladerf *missing = NULL;
    if (check_and_load_bootloader(&update, &missing, true, NULL) != 0 ||
        check_and_load_bootloader(&update, &missing, true, "*:serial=ab") !=
            BLADERF_ERR_NODEV ||
        select_device("invalid", true, &selected) != BLADERF_ERR_INVAL ||
        missing || opens || loads) {
        fprintf(stderr, "Unexpected selection result with no bootloader\n");
        ++failures;
    }
    boot_count = 1;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        struct bladerf *dev = NULL;
        target_after = cases[i].after;
        topology_available = cases[i].topology;
        normal[1].usb_bus = cases[i].other_bus ? 2 : boot.usb_bus;
        reopen_other = cases[i].reopen_other;
        polls = opens = closes = opened_addr = 0;
        int status = check_and_load_bootloader(&update, &dev, true,
                                               "libusb:device=1:4");
        bool passed = status < 0 && !dev && opens == 0;
        if (reopen_other) {
            passed = status < 0 && !dev && opens == 1 && closes == 1;
        }
        if (cases[i].expect_target) {
            passed = status == 1 && dev && opens == 1 &&
                     opened_addr == normal[1].usb_addr && closes == 0;
        }
        if (!passed) {
            fprintf(stderr, "%s: status=%d opens=%d closes=%d address=%d\n",
                    cases[i].name, status, opens, closes, opened_addr);
            ++failures;
        }
    }
    return failures != 0;
}
