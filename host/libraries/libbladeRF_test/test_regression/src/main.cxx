/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2023 Nuand LLC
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

#include "board/board.h"
#include "conversions.h"
#include "iterators.h"
#include "log.h"
#include "streaming/sync.h"
#include "test_rx_crossover.h"
#include <cstdlib>
#include <getopt.h>
#include <gtest/gtest.h>
#include <gtest/gtest-spi.h>
#include <libbladeRF.h>
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <memory>
#include <numeric>
#include <fstream>
#include <iterator>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <filesystem>
#include <sstream>
#include <string>
#include <thread>
#include <bladeRF2.h>
#include <algorithm>
#include <cctype>
#include <vector>
#ifdef __linux__
#include <sys/wait.h>
#include <unistd.h>
#endif

#define TEST_CLI cli
#define TEST_LIBBLADERF libbladeRF
#define TEST_XB200 xb200
#define BLADERF_QUARTUS_CI_DIR "bladeRF/hdl/quartus/"
#define BLADERF_QUARTUS_DIR "../../hdl/quartus/"
#define BLADERF_MODELSIM_DIR "../../hdl/fpga/platforms/bladerf-micro/modelsim/"
int status = 0;

static std::string shell_quote(const std::string &value) {
    std::string out = "'";
    for (char c : value) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out += c;
        }
    }
    return out + "'";
}

#define TEST_HDL_COMPILE(test_name) \
    TEST_F(hdl, compile_##test_name) { \
        status = std::system("vsim -c -do \"do test.do " #test_name ".do\""); \
        EXPECT_EQ(status, 0); \
    }

#define TEST_HDL_VERIFY(test_name, test_id, tb_args, run_time_us) \
    TEST_F(hdl, verify_##test_name##_##test_id) { \
        status = std::system( \
            "vsim -c -do \"do test.do vsim nuand." #test_name " " #tb_args " " #run_time_us "\""); \
        EXPECT_EQ(status, 0); \
    }

#ifdef BLADERF_TEST_POWER_STREAM
TEST(TEST_CLI, power_stream_controls)
{
    const std::string command =
        "TERM=xterm LINES=40 COLUMNS=100 " +
        shell_quote(BLADERF_TEST_POWER_STREAM) +
        " --tx --channel 1 --gain 6 --load fixture.csv -f 915M"
        " -i 900M --wave fs4 ";
    for (const std::string mode : { "default", "packed", "packed-odd", "old" }) {
        SCOPED_TRACE(mode);
        std::string args = "-d " + mode;
        args += (mode == "packed-odd") ? " -s 1M" : " -s 2M";
        if (mode != "default") {
            args += " --packed";
        }
        FILE *child = popen((command + args + " </dev/null 2>&1").c_str(), "r");
        ASSERT_NE(nullptr, child);
        char line[512];
        std::string output;
        while (fgets(line, sizeof(line), child)) {
            output += line;
        }
        int status   = pclose(child);
        int expected = 0;
        if (mode == "old") {
            expected = static_cast<unsigned char>(BLADERF_ERR_UNSUPPORTED);
            EXPECT_NE(output.npos,
                      output.find("Packed streaming requires FPGA"));
        }
        ASSERT_NE(-1, status);
        ASSERT_TRUE(WIFEXITED(status)) << output;
        EXPECT_EQ(expected, WEXITSTATUS(status)) << output;
        EXPECT_NE(output.npos, output.find("Power stream checks complete"))
            << output;
    }
}
#endif

#ifdef BLADERF_TEST_POWER
TEST(TEST_CLI, power_verbosity_option)
{
    const std::string power = shell_quote(BLADERF_TEST_POWER);
    for (const char *args : { "-v debug", "--verbosity debug", "--verbosity=debug" }) {
        EXPECT_EQ(0, std::system((power + " " + args + " --help >/dev/null").c_str()))
            << args;
    }
}

TEST(TEST_CLI, power_frequency_options)
{
    const std::string power = shell_quote(BLADERF_TEST_POWER);
    for (const char *args : { "--frequency 915MHz", "--sample-rate 2MHz",
                              "--increment 1Hz" }) {
        EXPECT_EQ(0, std::system((power + " " + args + " --help >/dev/null").c_str()))
            << args;
    }
    for (const char *args : { "--frequency bad", "--frequency 0",
                              "--sample-rate 5GHz", "--sample-rate 0",
                              "--increment 0" }) {
        EXPECT_EQ(0, std::system((power + " " + args +
                                  " --help >/dev/null; test $? -eq 255").c_str()))
            << args;
    }
}
#endif

#ifdef BLADERF_CLI_TEST_INPUT
TEST(TEST_CLI, echo) {
    FILE *output = popen("\"" BLADERF_CLI_TEST_INPUT
                         "\" exec 'echo \"Hello World\"' quit", "r");
    ASSERT_NE(nullptr, output);
    char line[sizeof("Hello World\n")] = {};
    EXPECT_NE(nullptr, fgets(line, sizeof(line), output));
    EXPECT_STREQ("Hello World\n", line);
    EXPECT_EQ(EOF, fgetc(output));
    status = pclose(output);
    ASSERT_EQ(0, status);
}

TEST(TEST_CLI, script_error_lines)
{
    ASSERT_EQ(0,
              std::system("bash \"" BLADERF_CLI_TEST_COMMENTS
                          "\" --error-lines \"" BLADERF_CLI_TEST_INPUT "\""));
}

TEST(TEST_CLI, comments) {
    status = std::system("bash \"" BLADERF_CLI_TEST_COMMENTS "\" \""
                         BLADERF_CLI_TEST_INPUT "\"");
    ASSERT_EQ(0, status);
}



TEST(TEST_CLI, stream_errors) {
    status = std::system("\"" BLADERF_CLI_TEST_WAIT "\"");
    ASSERT_EQ(0, status);
}



#ifndef _WIN32
#if defined(__linux__)
TEST(TEST_CLI, rate_transfers)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_CLI_TEST_WAIT "\" --rate-transfers"));
}

TEST(TEST_CLI, trigger_timeout)
{
    ASSERT_EQ(0,
              std::system("\"" BLADERF_CLI_TEST_WAIT "\" --trigger-timeout"));
}
#endif

TEST(TEST_CLI, idle_requests) {
    ASSERT_EQ(0, std::system("\"" BLADERF_CLI_TEST_WAIT "\" --idle-requests"));
}
#endif

TEST(TEST_CLI, flash_image_serial) {
    status = std::system("bash \"" BLADERF_CLI_TEST_FLASH_SERIAL "\" \""
                         BLADERF_CLI_TEST_INPUT "\"");
    ASSERT_EQ(0, status);
}

TEST(TEST_CLI, libedit_script) {
#ifdef BLADERF_CLI_TEST_EDITLINE
    status = std::system("\"" BLADERF_CLI_TEST_EDITLINE "\"");
    ASSERT_EQ(0, status);
#else
    GTEST_SKIP() << "libedit is unavailable";
#endif
}

TEST(TEST_CLI, component_build) {
    status = std::system("BLADERF_TEST_REGRESSION=ON "
                         "BLADERF_TEST_GTEST=\"" BLADERF_TEST_GTEST_SOURCE
                         "\" sh \"" BLADERF_HOST_TEST_COMPONENT "\"");
    ASSERT_EQ(0, status);
}

TEST(TEST_CLI, input_selection) {
    status = std::system("bash \"" BLADERF_CLI_TEST_SELECTION "\"");
    ASSERT_EQ(0, status);
}
#endif


size_t phase_slips(const std::vector<int16_t> &samples, int lane,
                   unsigned channels = 2) {
    const size_t stride = channels * 2;
    double energy = 0;
    for (size_t frame = 0; frame < samples.size() / stride; ++frame) {
        const std::complex<double> value(
            samples[frame * stride + lane * 2],
            samples[frame * stride + lane * 2 + 1]);
        energy += std::norm(value);
    }
    energy /= samples.size() / stride;
    std::complex<double> previous(samples[lane * 2], samples[lane * 2 + 1]);
    size_t errors = 0;
    for (size_t frame = 1; frame < samples.size() / stride; ++frame) {
        const std::complex<double> current(
            samples[frame * stride + lane * 2],
            samples[frame * stride + lane * 2 + 1]);
        const double error = std::arg(current * std::conj(previous) *
                                      std::complex<double>(0, -1));
        if (std::abs(error) > std::acos(-1) / 4 ||
            std::norm(current) < energy / 4) {
            ++errors;
        }
        previous = current;
    }
    return errors;
}

std::vector<std::pair<size_t, size_t>> burst_edges(
    const std::vector<int16_t> &samples, int lane) {
    const size_t frames = samples.size() / 4;
    std::vector<double> envelope(frames);
    double total = 0;
    for (size_t frame = 0; frame < frames; ++frame) {
        const double i = samples[frame * 4 + lane * 2];
        const double q = samples[frame * 4 + lane * 2 + 1];
        total += i * i + q * q;
        if (frame >= 16) {
            const double old_i = samples[(frame - 16) * 4 + lane * 2];
            const double old_q = samples[(frame - 16) * 4 + lane * 2 + 1];
            total -= old_i * old_i + old_q * old_q;
        }
        envelope[frame] = total / 16;
    }
    auto sorted = envelope;
    const size_t quantile = frames * 999 / 1000;
    std::nth_element(sorted.begin(), sorted.begin() + quantile, sorted.end());
    const double threshold = std::max(sorted[quantile] / 2,
                                      2048.0 * 2048 * 1e-6 / 2);
    std::vector<std::pair<size_t, size_t>> edges;
    size_t start = 0;
    bool active = false;
    for (size_t frame = 0; frame <= frames; ++frame) {
        const bool on = frame < frames && envelope[frame] > threshold;
        if (on && !active) {
            start = frame;
        }
        if (!on && active && frame - start >= 32) {
            edges.emplace_back(start, frame);
        }
        active = on;
    }
    return edges;
}

TEST(hil_capture, burst_fault_controls) {
    std::vector<int16_t> samples(2048 * 4);
    const int16_t tone[8] = {200, 0, 0, 200, -200, 0, 0, -200};
    for (size_t frame = 0; frame < 2048; ++frame) {
        if (frame >= 256 && frame < 1344 && (frame - 256) % 512 < 64) {
            samples[frame * 4] = tone[(frame % 4) * 2];
            samples[frame * 4 + 1] = tone[(frame % 4) * 2 + 1];
        }
    }
    const auto edges = burst_edges(samples, 0);
    ASSERT_EQ(3u, edges.size());
    for (const auto &edge : edges) {
        EXPECT_NEAR(64, edge.second - edge.first, 1);
    }
    std::fill(samples.begin() + 768 * 4, samples.begin() + 832 * 4, 0);
    EXPECT_EQ(2u, burst_edges(samples, 0).size());
    std::copy(samples.begin() + 256 * 4, samples.begin() + 320 * 4,
              samples.begin() + 1536 * 4);
    const auto displaced = burst_edges(samples, 0);
    ASSERT_EQ(3u, displaced.size());
    EXPECT_NE(512u, displaced[1].first - displaced[0].first);
    EXPECT_NE(512u, displaced[2].first - displaced[1].first);
    std::copy(samples.begin() + 256 * 4, samples.begin() + 320 * 4,
              samples.begin() + 320 * 4);
    const auto widened = burst_edges(samples, 0);
    ASSERT_EQ(3u, widened.size());
    EXPECT_NEAR(128, widened[0].second - widened[0].first, 1);
}

TEST(hil_capture, phase_fault_controls) {
    std::vector<int16_t> samples(4096 * 4);
    const int16_t tone[8] = {200, 0, 0, 200, -200, 0, 0, -200};
    for (size_t frame = 0; frame < 4096; ++frame) {
        samples[frame * 4] = tone[(frame % 4) * 2];
        samples[frame * 4 + 1] = tone[(frame % 4) * 2 + 1];
    }
    EXPECT_EQ(0u, phase_slips(samples, 0));
    samples[2044 * 4] = samples[2043 * 4];
    samples[2044 * 4 + 1] = samples[2043 * 4 + 1];
    EXPECT_GT(phase_slips(samples, 0), 0u);
    samples[2044 * 4] = tone[0];
    samples[2044 * 4 + 1] = tone[1];
    std::fill(samples.begin() + 2048 * 4, samples.begin() + 2052 * 4, 0);
    EXPECT_GT(phase_slips(samples, 0), 0u);
}

class hil : public ::testing::Test {
protected:
    struct correction_state {
        std::array<uint8_t, 16> values{};
        std::array<uint8_t, 2> forces{};
        uint8_t port = 0;
    };
    static constexpr std::array<uint16_t, 16> correction_registers{
        0x170, 0x171, 0x179, 0x17a, 0x172, 0x173, 0x17b, 0x17c,
        0x08e, 0x08f, 0x096, 0x097, 0x090, 0x091, 0x098, 0x099};
    static constexpr std::array<uint16_t, 2> force_registers{0x182, 0x09f};
    std::array<correction_state, 2> corrections{}, user_corrections{};
    std::array<bool, 2> correction_control_saved{};
    int correction_control = -1;
    unsigned correction_control_fields = 0;

    struct channel_state {
        bladerf_frequency frequency;
        bladerf_sample_rate rate;
        bladerf_bandwidth bandwidth;
        bladerf_gain gain;
        bladerf_gain_mode mode;
        std::string rf_port;
    };
    struct clock_state {
        bladerf_clock_select source;
        bool output, pll;
        uint64_t reference;
        uint16_t trim;
        std::array<uint8_t, 2> triggers;
    };
    std::array<bladerf *, 2> devices{};
    std::array<std::array<channel_state, 4>, 2> saved{};
    std::array<bool, 2> saved_valid{};
    std::array<bladerf_loopback, 2> loopbacks{};
    std::array<bladerf_feature, 2> features{};
    std::array<bladerf_tuning_mode, 2> tuning_modes{};
    std::array<uint32_t, 2> gpios{};
    std::array<uint8_t, 2> data_ports{};
    std::array<uint8_t, 2> rf_ports{};
    std::array<bool, 2> fpga_changed{};
    std::array<clock_state, 2> clocks{};
    std::array<std::string, 2> serials;
    std::string capture_dir = BLADERF_HIL_CAPTURE_DIR;
    const char *fpga_image = nullptr;
    const char *fpga_restore = nullptr;
    std::array<bladerf_format, 2> rx_formats{ BLADERF_FORMAT_SC16_Q11,
                                              BLADERF_FORMAT_SC16_Q11 };
    std::thread transmitter;
    std::atomic<bool> stop{false};
    std::atomic<int> tx_status{0};
    std::vector<int16_t> tx_samples;
    unsigned capture_index = 0;
    bladerf_gain tx_gain = 10, rx_gain = 20;

    void SetUp() override {
        const std::pair<const char *, bladerf_gain *> gain_options[] = {
            {"BLADERF_HIL_TX_GAIN", &tx_gain},
            {"BLADERF_HIL_RX_GAIN", &rx_gain},
        };
        for (const auto &option : gain_options) {
            const char *value = std::getenv(option.first);
            if (value != nullptr) {
                std::istringstream input(value);
                ASSERT_TRUE(input >> *option.second);
                ASSERT_TRUE(input.eof());
                RecordProperty(option.first, std::to_string(*option.second));
            }
        }
        std::string tuning = "host";
        const char *requested_tuning = std::getenv("BLADERF_HIL_TUNING");
        if (requested_tuning != nullptr) {
            tuning = requested_tuning;
        }
        bladerf_tuning_mode mode = BLADERF_TUNING_MODE_HOST;
        if (tuning == "fpga") {
            mode = BLADERF_TUNING_MODE_FPGA;
        } else {
            ASSERT_EQ("host", tuning);
        }
        RecordProperty("tuning", tuning);
        const char *selection = std::getenv("BLADERF_HIL_DEVICES");
        if (selection != nullptr && selection[0] != '\0') {
            std::istringstream input(selection);
            std::string extra;
            ASSERT_TRUE(input >> serials[0] >> serials[1]);
            ASSERT_FALSE(input >> extra) << "Select exactly two devices";
        } else {
            struct bladerf_devinfo *list = nullptr;
            const int count = bladerf_get_device_list(&list);
            if (count >= 2) {
                serials[0] = list[0].serial;
                serials[1] = list[1].serial;
            }
            bladerf_free_device_list(list);
            ASSERT_GE(count, 2) << "At least two bladeRF devices are required";
        }
        for (auto &serial : serials) {
            ASSERT_EQ(32u, serial.size());
            ASSERT_TRUE(std::all_of(serial.begin(), serial.end(),
                        [](unsigned char ch) { return std::isxdigit(ch); }));
            std::transform(serial.begin(), serial.end(), serial.begin(),
                           [](unsigned char ch) { return std::tolower(ch); });
        }
        ASSERT_NE(serials[0], serials[1]);
        fpga_image = std::getenv("BLADERF_HIL_FPGA_IMAGE");
        fpga_restore = std::getenv("BLADERF_HIL_RESTORE_FPGA_IMAGE");
        ASSERT_EQ(fpga_image == nullptr, fpga_restore == nullptr)
            << "Provide both candidate and restore FPGA images";
        if (fpga_image != nullptr) {
            ASSERT_TRUE(std::ifstream(fpga_image, std::ios::binary).good())
                << fpga_image;
            ASSERT_TRUE(std::ifstream(fpga_restore, std::ios::binary).good())
                << fpga_restore;
        }
        RecordProperty("devices", serials[0] + " " + serials[1]);
        struct bladerf_version version{};
        bladerf_version(&version);
        RecordProperty("library", std::string(version.describe));
        const char *directory = std::getenv("BLADERF_HIL_CAPTURE_DIR");
        if (directory != nullptr) {
            capture_dir = directory;
        }
        RecordProperty("captures", capture_dir);
        for (size_t index = 0; index < devices.size(); ++index) {
            const std::string identifier = "*:serial=" + serials[index];
            ASSERT_EQ(0, bladerf_open(&devices[index], identifier.c_str()));
            auto *device = devices[index];
            ASSERT_GE(bladerf_get_channel_count(device, BLADERF_RX), 2u);
            ASSERT_GE(bladerf_get_channel_count(device, BLADERF_TX), 2u);
            ASSERT_EQ(0, bladerf_get_loopback(device, &loopbacks[index]));
            ASSERT_EQ(0, bladerf_get_feature(device, &features[index]));
            ASSERT_EQ(0, bladerf_get_tuning_mode(device, &tuning_modes[index]));
            ASSERT_EQ(0, bladerf_config_gpio_read(device, &gpios[index]));
            auto &correction = corrections[index];
            ASSERT_EQ(0, bladerf_get_rfic_register(device, 0x004, &correction.port));
            for (size_t field = 0; field < force_registers.size(); ++field) {
                ASSERT_EQ(0, bladerf_get_rfic_register(device, force_registers[field],
                                                       &correction.forces[field]));
            }
            for (size_t field = 0; field < correction_registers.size(); ++field) {
                ASSERT_EQ(0, bladerf_get_rfic_register(device, correction_registers[field],
                                                       &correction.values[field]));
            }
            ASSERT_EQ(0, bladerf_get_rfic_register(device, 0x3f6,
                                                   &data_ports[index]));
            ASSERT_EQ(0, bladerf_get_rfic_register(device, 0x004,
                                                   &rf_ports[index]));
            std::ostringstream initial;
            initial << features[index] << " " << tuning_modes[index] << " "
                    << loopbacks[index] << " "
                    << gpios[index] << " " << unsigned(data_ports[index]);
            for (int ch = 0; ch < 4; ++ch) {
                auto &state = saved[index][ch];
                ASSERT_EQ(0, bladerf_get_frequency(device, ch, &state.frequency));
                ASSERT_EQ(0, bladerf_get_sample_rate(device, ch, &state.rate));
                ASSERT_EQ(0, bladerf_get_bandwidth(device, ch, &state.bandwidth));
                ASSERT_EQ(0, bladerf_get_gain(device, ch, &state.gain));
                const char *port = nullptr;
                const int result = bladerf_get_rf_port(device, ch, &port);
                ASSERT_TRUE(result == 0 || result == BLADERF_ERR_UNSUPPORTED);
                if (result == 0) {
                    state.rf_port = port;
                }
                if (!BLADERF_CHANNEL_IS_TX(ch)) {
                    ASSERT_EQ(0, bladerf_get_gain_mode(device, ch, &state.mode));
                }
                initial << "; " << state.frequency << " " << state.rate << " "
                        << state.bandwidth << " " << state.gain << " "
                        << state.mode;
            }
            RecordProperty("initial_" + std::to_string(index), initial.str());
            saved_valid[index] = true;
            struct bladerf_version firmware{}, fpga{};
            ASSERT_EQ(0, bladerf_fw_version(device, &firmware));
            ASSERT_EQ(0, bladerf_fpga_version(device, &fpga));
            RecordProperty("firmware_" + std::to_string(index),
                           std::string(firmware.describe));
            RecordProperty("fpga_" + std::to_string(index),
                           std::string(fpga.describe));
            if (fpga_image != nullptr) {
                auto &clock = clocks[index];
                ASSERT_EQ(0, bladerf_get_clock_select(device, &clock.source));
                ASSERT_EQ(0, bladerf_get_clock_output(device, &clock.output));
                ASSERT_EQ(0, bladerf_get_pll_enable(device, &clock.pll));
                ASSERT_EQ(0, bladerf_get_pll_refclk(device, &clock.reference));
                ASSERT_EQ(0, bladerf_trim_dac_read(device, &clock.trim));
                for (int dir = 0; dir < 2; ++dir) {
                    ASSERT_EQ(0, bladerf_read_trigger(device, dir,
                        BLADERF_TRIGGER_J51_1, &clock.triggers[dir]));
                    ASSERT_EQ(0u, clock.triggers[dir] &
                        (BLADERF_TRIGGER_REG_ARM | BLADERF_TRIGGER_REG_FIRE))
                        << "RAM-image validation requires idle triggers";
                }
                RecordProperty("candidate_fpga", std::string(fpga_image));
                RecordProperty("restore_fpga", std::string(fpga_restore));
                fpga_changed[index] = true;
                ASSERT_EQ(0, bladerf_load_fpga(device, fpga_image));
                bladerf_close(device);
                devices[index] = nullptr;
                ASSERT_EQ(0, bladerf_open(&devices[index], identifier.c_str()));
                device = devices[index];
            }
            ASSERT_EQ(0, bladerf_set_tuning_mode(device, mode));
            ASSERT_EQ(0, bladerf_set_loopback(device, BLADERF_LB_NONE));
            ASSERT_EQ(0, bladerf_enable_feature(device, BLADERF_FEATURE_DEFAULT, true));
            if (correction_control >= 0) {
                user_corrections[index] = corrections[index];
                correction_control_saved[index] = true;
                for (auto &force : corrections[index].forces) {
                    force = (force & ~0x33) | correction_control;
                }
                restore_corrections(index);
            }
            RecordProperty("correction_force_rx_" + std::to_string(index),
                           int(corrections[index].forces[0]));
            RecordProperty("correction_force_tx_" + std::to_string(index),
                           int(corrections[index].forces[1]));
            configure(device, 2000000);
            ASSERT_FALSE(HasFatalFailure());
        }
    }

    void configure(bladerf *device, unsigned rate) {
        for (int ch = 0; ch < 4; ++ch) {
            ASSERT_EQ(0, bladerf_enable_module(device, ch, false));
        }
        for (int ch = 0; ch < 4; ++ch) {
            const bladerf_range *range;
            ASSERT_EQ(0, bladerf_get_frequency_range(device, ch, &range));
            ASSERT_LE(range->min * range->scale, 915000000);
            ASSERT_GE(range->max * range->scale, 915000000);
            ASSERT_EQ(0, bladerf_set_frequency(device, ch, 915000000));
            ASSERT_EQ(0, bladerf_get_sample_rate_range(device, ch, &range));
            ASSERT_LE(range->min * range->scale, rate);
            ASSERT_GE(range->max * range->scale, rate);
            ASSERT_EQ(0, bladerf_set_sample_rate(device, ch, rate, nullptr));
            ASSERT_EQ(0, bladerf_set_bandwidth(device, ch, rate, nullptr));
            if (!BLADERF_CHANNEL_IS_TX(ch)) {
                ASSERT_EQ(0, bladerf_set_gain_mode(device, ch, BLADERF_GAIN_MGC));
            }
            bladerf_gain gain = rx_gain;
            if (BLADERF_CHANNEL_IS_TX(ch)) {
                gain = tx_gain;
            }
            ASSERT_EQ(0, bladerf_set_gain(device, ch, gain));
        }
    }

    void start_tx(size_t sender, int lane,
                  bladerf_format format = BLADERF_FORMAT_SC16_Q11,
                  unsigned channels = 2, bool distinguish_lanes = false) {
        auto *device = devices[sender];
        const size_t stride = channels * 2;
        tx_samples.assign(8192 * stride, 0);
        const int16_t tone[8] = {2047, 0, 0, 2047, -2047, 0, 0, -2047};
        for (size_t frame = 0; frame < 8192; ++frame) {
            for (int ch = 0; ch < int(channels); ++ch) {
                if (channels == 1 || lane < 0 || lane == ch) {
                    tx_samples[frame * stride + ch * 2] = tone[(frame % 4) * 2];
                    int16_t q = tone[(frame % 4) * 2 + 1];
                    if (distinguish_lanes && ch == 1) {
                        q = -q;
                    }
                    tx_samples[frame * stride + ch * 2 + 1] = q;
                }
            }
        }
        bladerf_channel_layout layout = BLADERF_TX_X2;
        if (channels == 1) {
            layout = BLADERF_TX_X1;
        }
        ASSERT_EQ(0, bladerf_sync_config(device, layout,
                                         format, 16, 8192, 8, 3000));
        for (int ch = 0; ch < 2; ++ch) {
            if (channels == 2 || ch == lane) {
                ASSERT_EQ(0, bladerf_enable_module(device,
                             BLADERF_CHANNEL_TX(ch), true));
            }
        }
        stop = false;
        tx_status = 0;
        transmitter = std::thread([this, device, format, channels] {
            std::vector<int8_t> raw;
            const void *buffer = tx_samples.data();
            if (format == BLADERF_FORMAT_SC8_Q7 ||
                format == BLADERF_FORMAT_SC8_Q7_META) {
                raw.resize(tx_samples.size());
                std::transform(tx_samples.begin(), tx_samples.end(), raw.begin(),
                               [](int16_t value) { return int8_t(value / 16); });
                buffer = raw.data();
            }
            bladerf_metadata meta{};
            meta.flags = BLADERF_META_FLAG_TX_NOW | BLADERF_META_FLAG_TX_BURST_START;
            bladerf_metadata *metadata = nullptr;
            if (format == BLADERF_FORMAT_SC16_Q11_META ||
                format == BLADERF_FORMAT_SC8_Q7_META) {
                metadata = &meta;
            }
            while (!stop) {
                int result = bladerf_sync_tx(device, buffer,
                              tx_samples.size() / 2, metadata, 3000);
                meta.flags = 0;
                if (result != 0) {
                    tx_status = result;
                    break;
                }
            }
            if (metadata != nullptr && tx_status == 0) {
                std::array<int16_t, 8> zeros{};
                meta.flags = BLADERF_META_FLAG_TX_BURST_END;
                tx_status = bladerf_sync_tx(device, zeros.data(), channels * 2,
                                            &meta, 3000);
            }
        });
    }

    void stop_tx() {
        stop = true;
        if (transmitter.joinable()) {
            transmitter.join();
            EXPECT_EQ(0, tx_status.load()) << bladerf_strerror(tx_status);
        }
    }

    std::vector<int16_t> capture(size_t receiver, unsigned frames = 32768,
                                 bladerf_metadata *meta = nullptr,
                                 unsigned channels = 2) {
        std::vector<int16_t> samples(frames * channels * 2);
        std::vector<int8_t> raw;
        void *buffer = samples.data();
        if (rx_formats[receiver] == BLADERF_FORMAT_SC8_Q7 ||
            rx_formats[receiver] == BLADERF_FORMAT_SC8_Q7_META) {
            raw.resize(samples.size());
            buffer = raw.data();
        }
        const int result =
            bladerf_sync_rx(devices[receiver], buffer, frames * channels,
                            meta, 3000);
        EXPECT_EQ(0, result) << bladerf_strerror(result);
        if (result != 0) {
            return {};
        }
        if (!raw.empty()) {
            std::transform(raw.begin(), raw.end(), samples.begin(),
                           [](int8_t value) { return int16_t(value) * 16; });
        }
        std::filesystem::create_directories(capture_dir);
        const std::string name = std::string(
            ::testing::UnitTest::GetInstance()->current_test_info()->name()) +
            "-" + serials[receiver] + "-" +
            std::to_string(capture_index++) + ".sc16";
        std::ofstream output(capture_dir + "/" + name, std::ios::binary);
        output.write(reinterpret_cast<const char *>(samples.data()),
                     samples.size() * sizeof(samples[0]));
        EXPECT_TRUE(output.good());
        if (meta != nullptr) {
            EXPECT_EQ(frames * channels, meta->actual_count);
            EXPECT_EQ(0u, meta->status & (BLADERF_META_STATUS_OVERRUN |
                                         BLADERF_META_STATUS_UNDERRUN));
            uint64_t timestamp;
            EXPECT_EQ(0, bladerf_get_timestamp(devices[receiver], BLADERF_RX,
                                               &timestamp));
            EXPECT_LE(meta->timestamp, timestamp);
            std::ofstream metadata(capture_dir + "/" + name + ".meta");
            metadata << meta->timestamp << " " << meta->actual_count << " "
                     << meta->status << " " << timestamp << "\n";
            EXPECT_TRUE(metadata.good());
        }
        return samples;
    }

    double power(const std::vector<int16_t> &samples, int lane,
                 size_t first = 0, size_t count = 0, unsigned channels = 2) {
        const size_t stride = channels * 2;
        if (count == 0) {
            count = samples.size() / stride - first;
        }
        double total = 0;
        double peak = 0;
        std::complex<double> correlation{};
        std::complex<double> period_correlation{};
        std::complex<double> previous{};
        for (size_t frame = first; frame < first + count; ++frame) {
            const double i = samples[frame * stride + lane * 2];
            const double q = samples[frame * stride + lane * 2 + 1];
            const std::complex<double> current(i, q);
            if (frame != first) {
                correlation += current * std::conj(previous);
            }
            if (frame >= first + 4) {
                const std::complex<double> lagged(
                    samples[(frame - 4) * stride + lane * 2],
                    samples[(frame - 4) * stride + lane * 2 + 1]);
                period_correlation += current * std::conj(lagged);
            }
            previous = current;
            total += i * i + q * q;
            peak = std::max(peak, std::max(std::abs(i), std::abs(q)));
        }
        EXPECT_LT(peak, 2047);
        EXPECT_GT(std::abs(period_correlation), total * .5);
        EXPECT_NEAR(.25, std::arg(correlation) / (2 * std::acos(-1)), .125);
        EXPECT_NEAR(0, std::arg(period_correlation) / (8 * std::acos(-1)), .005);
        return 10 * std::log10(std::max(total / count / (2048.0 * 2048), 1e-20));
    }

    void TearDown() override {
        stop_tx();
        for (size_t index = 0; index < devices.size(); ++index) {
            auto *device = devices[index];
            if (device == nullptr) {
                continue;
            }
            if (saved_valid[index]) {
                for (int ch = 0; ch < 4; ++ch) {
                    EXPECT_EQ(0, bladerf_enable_module(device, ch, false));
                }
                if (fpga_changed[index]) {
                    EXPECT_EQ(0, bladerf_load_fpga(device, fpga_restore));
                    bladerf_close(device);
                    devices[index] = nullptr;
                    const std::string identifier = "*:serial=" + serials[index];
                    EXPECT_EQ(0, bladerf_open(&devices[index], identifier.c_str()));
                    device = devices[index];
                    if (device == nullptr) {
                        continue;
                    }
                    const auto &clock = clocks[index];
                    EXPECT_EQ(0, bladerf_set_pll_enable(device, false));
                    EXPECT_EQ(0, bladerf_set_pll_refclk(device, clock.reference));
                    EXPECT_EQ(0, bladerf_trim_dac_write(device, clock.trim));
                    EXPECT_EQ(0, bladerf_set_clock_select(device, clock.source));
                    EXPECT_EQ(0, bladerf_set_clock_output(device, clock.output));
                    EXPECT_EQ(0, bladerf_set_pll_enable(device, clock.pll));
                    for (int dir = 0; dir < 2; ++dir) {
                        EXPECT_EQ(0, bladerf_write_trigger(device, dir,
                            BLADERF_TRIGGER_J51_1, clock.triggers[dir]));
                    }
                    clock_state actual{};
                    EXPECT_EQ(0, bladerf_get_clock_select(device, &actual.source));
                    EXPECT_EQ(clock.source, actual.source);
                    EXPECT_EQ(0, bladerf_get_clock_output(device, &actual.output));
                    EXPECT_EQ(clock.output, actual.output);
                    EXPECT_EQ(0, bladerf_get_pll_enable(device, &actual.pll));
                    EXPECT_EQ(clock.pll, actual.pll);
                    EXPECT_EQ(0, bladerf_get_pll_refclk(device, &actual.reference));
                    EXPECT_EQ(clock.reference, actual.reference);
                    EXPECT_EQ(0, bladerf_trim_dac_read(device, &actual.trim));
                    if (!clock.pll) {
                        EXPECT_EQ(clock.trim, actual.trim);
                    }
                    for (int dir = 0; dir < 2; ++dir) {
                        EXPECT_EQ(0, bladerf_read_trigger(device, dir,
                            BLADERF_TRIGGER_J51_1, &actual.triggers[dir]));
                        EXPECT_EQ(clock.triggers[dir] & ~BLADERF_TRIGGER_REG_LINE,
                            actual.triggers[dir] & ~BLADERF_TRIGGER_REG_LINE);
                    }
                }
                EXPECT_EQ(0, bladerf_set_tuning_mode(device, tuning_modes[index]));
                EXPECT_EQ(0, bladerf_enable_feature(device,
                                                   BLADERF_FEATURE_DEFAULT, true));
                for (int ch = 0; ch < 4; ++ch) {
                    const auto &state = saved[index][ch];
                    EXPECT_EQ(0, bladerf_set_frequency(device, ch, state.frequency));
                    EXPECT_EQ(0, bladerf_set_bandwidth(device, ch, state.bandwidth,
                                                       nullptr));
                    EXPECT_EQ(0, bladerf_set_sample_rate(device, ch, state.rate,
                                                         nullptr));
                    EXPECT_EQ(0, bladerf_set_gain(device, ch, state.gain));
                    if (!BLADERF_CHANNEL_IS_TX(ch)) {
                        EXPECT_EQ(0, bladerf_set_gain_mode(device, ch, state.mode));
                    }
                }
                EXPECT_EQ(0, bladerf_enable_feature(device, features[index], true));
                EXPECT_EQ(0, bladerf_set_loopback(device, loopbacks[index]));
                EXPECT_EQ(0, bladerf_config_gpio_write(device, gpios[index]));
                EXPECT_EQ(0, bladerf_set_rfic_register(device, 0x3f6,
                                                       data_ports[index]));
                EXPECT_EQ(0, bladerf_set_rfic_register(device, 0x004,
                                                       rf_ports[index]));
                for (int ch = 0; ch < 4; ++ch) {
                    channel_state actual{};
                    const auto &state = saved[index][ch];
                    if (!state.rf_port.empty()) {
                        EXPECT_EQ(0, bladerf_set_rf_port(device, ch, state.rf_port.c_str()));
                        const char *port = nullptr;
                        EXPECT_EQ(0, bladerf_get_rf_port(device, ch, &port));
                        if (port != nullptr) {
                            EXPECT_EQ(state.rf_port, std::string(port));
                        }
                    }
                    EXPECT_EQ(0, bladerf_get_frequency(device, ch, &actual.frequency));
                    EXPECT_EQ(state.frequency, actual.frequency);
                    EXPECT_EQ(0, bladerf_get_sample_rate(device, ch, &actual.rate));
                    EXPECT_EQ(state.rate, actual.rate);
                    EXPECT_EQ(0, bladerf_get_bandwidth(device, ch, &actual.bandwidth));
                    EXPECT_EQ(state.bandwidth, actual.bandwidth);
                    EXPECT_EQ(0, bladerf_get_gain(device, ch, &actual.gain));
                    EXPECT_EQ(state.gain, actual.gain);
                    if (!BLADERF_CHANNEL_IS_TX(ch)) {
                        EXPECT_EQ(0, bladerf_get_gain_mode(device, ch, &actual.mode));
                        EXPECT_EQ(state.mode, actual.mode);
                    }
                }
                const auto restored_fields = restore_corrections(index);
                if (correction_control_saved[index]) {
                    EXPECT_EQ(correction_control_fields, restored_fields);
                    corrections[index] = user_corrections[index];
                    restore_corrections(index);
                }
                bladerf_feature feature;
                bladerf_tuning_mode mode;
                bladerf_loopback loopback;
                uint32_t gpio;
                uint8_t data_port;
                EXPECT_EQ(0, bladerf_get_feature(device, &feature));
                EXPECT_EQ(features[index], feature);
                EXPECT_EQ(0, bladerf_get_tuning_mode(device, &mode));
                EXPECT_EQ(tuning_modes[index], mode);
                EXPECT_EQ(0, bladerf_get_loopback(device, &loopback));
                EXPECT_EQ(loopbacks[index], loopback);
                EXPECT_EQ(0, bladerf_config_gpio_read(device, &gpio));
                EXPECT_EQ(gpios[index], gpio);
                EXPECT_EQ(0,
                          bladerf_get_rfic_register(device, 0x3f6, &data_port));
                EXPECT_EQ(data_ports[index], data_port);
                EXPECT_EQ(0, bladerf_get_rfic_register(device, 0x004, &data_port));
                EXPECT_EQ(rf_ports[index], data_port);
            }
            bladerf_close(device);
        }
    }

    void run_cli(const std::string &command) {
        for (size_t index = 0; index < devices.size(); ++index) {
            SCOPED_TRACE("serial=" + serials[index]);
            bladerf_close(devices[index]);
            devices[index] = nullptr;
            const int result = std::system((command +
                " -d '*:serial=" + serials[index] + "'").c_str());
            EXPECT_EQ(0, bladerf_open(&devices[index],
                                     ("*:serial=" + serials[index]).c_str()));
            EXPECT_EQ(0, result);
        }
    }

    unsigned restore_corrections(size_t index) {
        auto *device = devices[index];
        const auto &state = corrections[index];
        for (size_t field = 0; field < force_registers.size(); ++field) {
            uint8_t force = 0;
            const int result = bladerf_get_rfic_register(device, force_registers[field], &force);
            EXPECT_EQ(0, result);
            if (result == 0) {
                EXPECT_EQ(0, bladerf_set_rfic_register(device, force_registers[field],
                                                       force | (state.forces[field] & 0x33)));
            }
        }
        unsigned restored_fields = 0;
        std::array<bool, 16> forced{};
        for (size_t field = 0; field < correction_registers.size(); ++field) {
            const size_t direction = field / 8;
            const size_t lane = (field % 8) / 4;
            const size_t bank = (field % 4) / 2;
            forced[field] = (state.forces[direction] & (1u << (lane + 4 * bank))) != 0;
            if (forced[field]) {
                restored_fields |= 1u << field;
                EXPECT_EQ(0, bladerf_set_rfic_register(device, correction_registers[field],
                                                       state.values[field]));
            }
        }
        EXPECT_EQ(0, bladerf_set_rfic_register(device, 0x004, state.port));
        for (size_t field = 0; field < force_registers.size(); ++field) {
            EXPECT_EQ(0, bladerf_set_rfic_register(device, force_registers[field],
                                                   state.forces[field]));
        }
        uint8_t actual = 0;
        EXPECT_EQ(0, bladerf_get_rfic_register(device, 0x004, &actual));
        EXPECT_EQ(state.port, actual);
        for (size_t field = 0; field < force_registers.size(); ++field) {
            EXPECT_EQ(0, bladerf_get_rfic_register(device, force_registers[field], &actual));
            EXPECT_EQ(state.forces[field], actual);
        }
        for (size_t field = 0; field < correction_registers.size(); ++field) {
            if (forced[field]) {
                EXPECT_EQ(0, bladerf_get_rfic_register(device, correction_registers[field], &actual));
                EXPECT_EQ(state.values[field], actual);
            }
        }
        return restored_fields;
    }

};

TEST_F(hil, calibrated_rx_switchover)
{
    namespace fs = std::filesystem;
    const auto dir =
        fs::temp_directory_path() /
        ("bladerf-rx-route-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(fs::create_directory(dir));
    const auto rx = dir / "rx_sweep.csv";
    const auto tx = dir / "tx_sweep.csv";
    ASSERT_TRUE(fs::copy_file(fs::path("output") / rx.filename(), rx));
    ASSERT_TRUE(fs::copy_file(fs::path("output") / tx.filename(), tx));
    auto exercise = [&](bladerf *device) {
        for (int lane : { 0, 1 }) {
            ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(lane),
                                               true));
        }
        const auto ch = BLADERF_CHANNEL_RX(0);
        bladerf_frequency crossover{};
        ASSERT_EQ(0, test_rx_crossover(device, &crossover));
        ASSERT_EQ(0, bladerf_set_frequency(device, ch, 2700000000ULL));
        bladerf_quick_tune original_profile{};
        ASSERT_EQ(0, bladerf_get_quick_tune(device, ch, &original_profile));
        bladerf_rf_switch_config original;
        ASSERT_EQ(0, bladerf_get_rf_switch_config(device, &original));
        ASSERT_EQ(0, bladerf_load_gain_calibration(
                         device, BLADERF_CHANNEL_TX(1), tx.string().c_str()));
        bladerf_rf_switch_config after_tx;
        ASSERT_EQ(0, bladerf_get_rf_switch_config(device, &after_tx));
        EXPECT_EQ(original.rx1_spdt_port, after_tx.rx1_spdt_port);
        auto check = [&](bool low) {
            bladerf_rf_switch_config switches;
            uint8_t ports;
            ASSERT_EQ(0, bladerf_get_rf_switch_config(device, &switches));
            ASSERT_EQ(0, bladerf_get_rfic_register(device, 0x004, &ports));
            const unsigned spdt  = low ? 2 : 1;
            const unsigned input = low ? 0x0c : 0x03;
            EXPECT_EQ(spdt, switches.rx1_spdt_port);
            EXPECT_EQ(spdt, switches.rx2_spdt_port);
            EXPECT_EQ(input, ports & 0x3fu);
        };
        check(2700000000ULL <= crossover);
        ASSERT_EQ(0, bladerf_set_frequency(device, ch, crossover));
        check(true);
        const bladerf_range *range;
        ASSERT_EQ(0, bladerf_get_frequency_range(device, ch, &range));
        if (crossover < static_cast<bladerf_frequency>(range->max * range->scale)) {
            ASSERT_EQ(0, bladerf_set_frequency(device, ch, crossover + 1));
            check(false);
        }
        ASSERT_EQ(0, bladerf_set_frequency(device, ch, 2700000000ULL));
        ASSERT_EQ(0, bladerf_load_gain_calibration(
                         device, BLADERF_CHANNEL_RX(1), rx.string().c_str()));
        ASSERT_EQ(0, bladerf_enable_module(device, ch, false));
        ASSERT_EQ(0, bladerf_enable_module(device, ch, true));
        ASSERT_EQ(0,
                  bladerf_enable_module(device, BLADERF_CHANNEL_RX(1), true));
        check(true);
        ASSERT_EQ(0, bladerf_enable_gain_calibration(
                         device, BLADERF_CHANNEL_RX(1), false));
        check(original.rx1_spdt_port == 2);
        ASSERT_EQ(0, bladerf_load_gain_calibration(
                         device, BLADERF_CHANNEL_RX(1), rx.string().c_str()));
        check(true);
        ASSERT_EQ(0, bladerf_schedule_retune(device, ch, BLADERF_RETUNE_NOW, 0,
                                             &original_profile));
        check(true);
        ASSERT_EQ(0, bladerf_set_frequency(device, ch, 3100000000ULL));
        check(false);
        ASSERT_EQ(0, bladerf_set_frequency(device, ch, 2800000000ULL));
        check(true);
        ASSERT_EQ(0, bladerf_set_frequency(device, BLADERF_CHANNEL_TX(0),
                                           3100000000ULL));
        check(true);
        bladerf_quick_tune profile{};
        ASSERT_EQ(0, bladerf_get_quick_tune(device, ch, &profile));
        EXPECT_EQ(0x0c, profile.port & 0x3f);
        EXPECT_EQ(0x0a, profile.spdt & 0x0f);
        ASSERT_EQ(
            0, bladerf_load_gain_calibration(device, ch, rx.string().c_str()));
        ASSERT_EQ(0, bladerf_enable_gain_calibration(
                         device, BLADERF_CHANNEL_RX(1), false));
        check(true);
        ASSERT_EQ(0, bladerf_enable_gain_calibration(device, ch, false));
        check(original.rx1_spdt_port == 2);
        ASSERT_EQ(0, bladerf_set_frequency(device, ch, 3100000000ULL));
        check(false);
        ASSERT_EQ(0, bladerf_schedule_retune(device, ch, BLADERF_RETUNE_NOW, 0,
                                             &profile));
        check(2800000000ULL <= crossover);
        ASSERT_EQ(0, bladerf_set_frequency(device, ch, 2700000000ULL));
        ASSERT_EQ(0, bladerf_enable_gain_calibration(
                         device, BLADERF_CHANNEL_RX(1), true));
        check(true);

        const auto out = BLADERF_CHANNEL_TX(0);
        ASSERT_EQ(0, bladerf_set_gain(device, out, tx_gain));
        ASSERT_EQ(0, bladerf_enable_module(device, out, true));
        ASSERT_EQ(0, bladerf_set_frequency(device, out, 3500000000ULL));
        bladerf_quick_tune tx_high{};
        ASSERT_EQ(0, bladerf_get_quick_tune(device, out, &tx_high));
        ASSERT_EQ(0, bladerf_set_frequency(device, out, 2000000000ULL));
        ASSERT_EQ(0, bladerf_schedule_retune(device, out, BLADERF_RETUNE_NOW,
                                             0, &tx_high));
        ASSERT_EQ(0, bladerf_enable_gain_calibration(
                         device, BLADERF_CHANNEL_RX(1), false));
        bladerf_rf_switch_config switches;
        uint8_t ports;
        ASSERT_EQ(0, bladerf_get_rf_switch_config(device, &switches));
        ASSERT_EQ(0, bladerf_get_rfic_register(device, 0x004, &ports));
        EXPECT_EQ(1u, switches.tx1_spdt_port);
        EXPECT_EQ(0u, ports & 0x40u);

        ASSERT_EQ(0, bladerf_set_frequency(device, ch, 2400000000ULL));
        ASSERT_EQ(0, bladerf_schedule_retune(device, ch, BLADERF_RETUNE_NOW, 0,
                                             &original_profile));
        ASSERT_EQ(0, bladerf_set_frequency(device, out, 2000000000ULL));
        check(original.rx1_spdt_port == 2);
        ASSERT_EQ(0, bladerf_set_frequency(device, ch, 2700000000ULL));
    };
    for (size_t i = 0; i < devices.size(); ++i) {
        bladerf_tuning_mode saved_mode;
        ASSERT_EQ(0, bladerf_get_tuning_mode(devices[i], &saved_mode));
        for (auto mode : {BLADERF_TUNING_MODE_HOST, BLADERF_TUNING_MODE_FPGA}) {
            SCOPED_TRACE(::testing::Message() << "device=" << i << " mode=" << mode);
            ASSERT_EQ(0, bladerf_set_tuning_mode(devices[i], mode));
            bladerf_tuning_mode active;
            ASSERT_EQ(0, bladerf_get_tuning_mode(devices[i], &active));
            ASSERT_EQ(mode, active);
            exercise(devices[i]);
            EXPECT_EQ(0, bladerf_enable_module(
                             devices[i], BLADERF_CHANNEL_TX(0), false));
            EXPECT_EQ(0, bladerf_enable_gain_calibration(
                             devices[i], BLADERF_CHANNEL_RX(1), false));
            EXPECT_EQ(0, bladerf_enable_gain_calibration(
                             devices[i], BLADERF_CHANNEL_TX(1), false));
            for (int lane : { 0, 1 }) {
                EXPECT_EQ(0, bladerf_enable_module(
                                 devices[i], BLADERF_CHANNEL_RX(lane), false));
            }
        }
        EXPECT_EQ(0, bladerf_set_tuning_mode(devices[i], saved_mode));
    }
    fs::remove_all(dir);
}

TEST_F(hil, calibrated_rx_queued_retune)
{
    namespace fs = std::filesystem;
    const auto dir =
        fs::temp_directory_path() /
        ("bladerf-rx-queue-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(fs::create_directory(dir));
    const auto rx = dir / "rx_sweep.csv";
    ASSERT_TRUE(fs::copy_file(fs::path("output") / rx.filename(), rx));

    const auto corrected = BLADERF_CHANNEL_RX(1);
    auto exercise = [&](bladerf *dev) {
        ASSERT_EQ(0, bladerf_enable_module(dev, BLADERF_CHANNEL_RX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(dev, corrected, true));
        bladerf_frequency crossover{};
        ASSERT_EQ(0, test_rx_crossover(dev, &crossover));
        ASSERT_EQ(0, bladerf_sync_config(dev, BLADERF_RX_X2,
                                         BLADERF_FORMAT_SC16_Q11_META,
                                         16, 8192, 8, 3000));
        bladerf_quick_tune head{};
        ASSERT_EQ(0, bladerf_set_frequency(dev, corrected, 3100000000ULL));
        ASSERT_EQ(0, bladerf_get_quick_tune(dev, corrected, &head));
        for (auto frequency : {2700000000ULL, 3100000000ULL}) {
            ASSERT_EQ(0, bladerf_set_frequency(dev, corrected, frequency));
            int expected = 0;
            if (frequency > crossover && frequency <= 3000000000ULL) {
                expected = BLADERF_ERR_WOULD_BLOCK;
            }
            for (bool load : { true, false }) {
                const auto ch = load ? BLADERF_CHANNEL_RX(0) : corrected;
                bladerf_quick_tune profile{};
                bladerf_timestamp now;
                ASSERT_EQ(0, bladerf_get_quick_tune(dev, ch, &profile));
                ASSERT_EQ(0, bladerf_get_timestamp(dev, BLADERF_RX, &now));
                ASSERT_EQ(0, bladerf_schedule_retune(dev, ch, now + 100000000,
                                                     0, &profile));
                auto change = [&]() {
                    if (load) {
                        return bladerf_load_gain_calibration(dev, corrected,
                                                             rx.string().c_str());
                    }
                    return bladerf_enable_gain_calibration(dev, corrected, false);
                };
                EXPECT_EQ(expected, change());
                ASSERT_EQ(0, bladerf_cancel_scheduled_retunes(dev, ch));
                if (load && expected == BLADERF_ERR_WOULD_BLOCK) {
                    ASSERT_EQ(0, bladerf_get_timestamp(dev, BLADERF_RX, &now));
                    ASSERT_GT(now, BLADERF_RETUNE_NOW);
                    ASSERT_EQ(0, bladerf_schedule_retune(
                                     dev, ch, now + 100000000, 0, &head));
                    ASSERT_EQ(0, bladerf_schedule_retune(dev, ch, now, 0, &profile));
                    EXPECT_EQ(BLADERF_ERR_WOULD_BLOCK, change());
                    ASSERT_EQ(0, bladerf_cancel_scheduled_retunes(dev, ch));

                    bladerf_sample_rate rate;
                    ASSERT_EQ(0, bladerf_get_sample_rate(dev, ch, &rate));
                    for (bool pending : { true, false }) {
                        ASSERT_EQ(0, bladerf_get_timestamp(dev, BLADERF_RX, &now));
                        const auto deadline = now + rate / 5;
                        ASSERT_EQ(0, bladerf_schedule_retune(dev, ch, deadline,
                                                             0, &profile));
                        if (!pending) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(250));
                            ASSERT_EQ(0, bladerf_get_timestamp(dev, BLADERF_RX, &now));
                            ASSERT_GT(now, deadline);
                        }
                        for (auto format : { BLADERF_FORMAT_SC16_Q11,
                                             BLADERF_FORMAT_SC16_Q11_META }) {
                            ASSERT_EQ(0, bladerf_sync_config(dev, BLADERF_RX_X2,
                                                             format, 16, 8192, 8, 3000));
                        }
                        ASSERT_EQ(0, bladerf_get_timestamp(dev, BLADERF_RX, &now));
                        ASSERT_LT(now, deadline);
                        if (pending) {
                            EXPECT_EQ(BLADERF_ERR_WOULD_BLOCK, change());
                            ASSERT_EQ(0, bladerf_cancel_scheduled_retunes(dev, ch));
                        }
                    }
                    ASSERT_EQ(0, change());
                    ASSERT_GT(now, BLADERF_RETUNE_NOW);
                    ASSERT_EQ(0, bladerf_schedule_retune(dev, ch, now, 0, &profile));
                    ASSERT_EQ(0, bladerf_enable_gain_calibration(dev, corrected, false));
                }
                ASSERT_EQ(0, change());
            }
        }
    };
    for (size_t i = 0; i < devices.size(); ++i) {
        auto *dev = devices[i];
        bladerf_tuning_mode saved_mode;
        ASSERT_EQ(0, bladerf_get_tuning_mode(dev, &saved_mode));
        for (auto mode : {BLADERF_TUNING_MODE_HOST, BLADERF_TUNING_MODE_FPGA}) {
            SCOPED_TRACE(::testing::Message() << "device=" << i << " mode=" << mode);
            ASSERT_EQ(0, bladerf_set_tuning_mode(devices[i], mode));
            bladerf_tuning_mode active;
            ASSERT_EQ(0, bladerf_get_tuning_mode(devices[i], &active));
            ASSERT_EQ(mode, active);
            exercise(dev);
            EXPECT_EQ(0, bladerf_cancel_scheduled_retunes(dev, corrected));
            EXPECT_EQ(0, bladerf_enable_gain_calibration(dev, corrected, false));
            EXPECT_EQ(0, bladerf_enable_module(dev, corrected, false));
            EXPECT_EQ(0, bladerf_enable_module(dev, BLADERF_CHANNEL_RX(0), false));
        }
        EXPECT_EQ(0, bladerf_set_tuning_mode(dev, saved_mode));
    }
    fs::remove_all(dir);
}

class hil_corrections : public hil, public ::testing::WithParamInterface<std::pair<unsigned, unsigned>> {
    void SetUp() override {
        correction_control = GetParam().first;
        correction_control_fields = GetParam().second;
        hil::SetUp();
    }
};

TEST_P(hil_corrections, restore_controls) {
    for (size_t index = 0; index < devices.size(); ++index) {
        for (size_t field = 0; field < correction_registers.size(); ++field) {
            if ((GetParam().second & (1u << field)) != 0) {
                EXPECT_EQ(0, bladerf_set_rfic_register(devices[index], correction_registers[field],
                                                       corrections[index].values[field] ^ 1));
            }
        }
        for (size_t field = 0; field < force_registers.size(); ++field) {
            EXPECT_EQ(0, bladerf_set_rfic_register(devices[index], force_registers[field],
                                                   corrections[index].forces[field] ^ 0x33));
        }
    }
}

INSTANTIATE_TEST_SUITE_P(iq_mode, hil_corrections,
    ::testing::Values(std::make_pair(0x00u, 0x0000u),
                      std::make_pair(0x33u, 0xffffu),
                      std::make_pair(0x21u, 0xc3c3u),
                      std::make_pair(0x12u, 0x3c3cu)));


#ifdef BLADERF_CLI_TEST_COMMANDS
TEST_F(hil, cli_bitmode_format) {
    run_cli("bash \"" BLADERF_CLI_TEST_BITMODE "\" \""
                         BLADERF_CLI_TEST_COMMANDS "\"");

}

TEST_F(hil, cli_range_errors) {
    run_cli("bash \"" BLADERF_CLI_TEST_RANGE "\" \""
                         BLADERF_CLI_TEST_COMMANDS "\"");

}

TEST_F(hil, cli_tx_sample_size) {
    run_cli("bash \"" BLADERF_CLI_TEST_TX_SIZE "\" \""
                         BLADERF_CLI_TEST_COMMANDS "\"");

}

TEST_F(hil, cli_tx_lock_order) {
#ifdef BLADERF_CLI_TEST_VALGRIND
    FILE *output = tmpfile();
    ASSERT_NE(nullptr, output);
    std::string command = "bash \"" BLADERF_CLI_TEST_TX_SIZE "\" \""
                          BLADERF_CLI_TEST_VALGRIND
                          "\" --tool=helgrind --log-fd=" +
                          std::to_string(fileno(output)) + " \""
                          BLADERF_CLI_TEST_COMMANDS "\"";
    run_cli(command.c_str());

    EXPECT_GT(ftell(output), 0);
    rewind(output);
    char line[256];
    while (fgets(line, sizeof(line), output) != nullptr) {
        EXPECT_EQ(std::string::npos, std::string(line).find("lock order"))
            << line;
    }
    fclose(output);
#else
    GTEST_SKIP() << "Valgrind is unavailable";
#endif
}
#endif


class hil_power : public hil {
    void SetUp() override {}
    void TearDown() override {}
};

TEST_F(hil_power, colored_interference) {
    std::vector<int16_t> samples(8192 * 2);
    for (size_t frame = 0; frame < 8192; ++frame) {
        const auto tone = std::polar(400.0, 2 * std::acos(-1) * frame / 4);
        const auto interference = std::polar(80.0, 2 * std::acos(-1) * frame / 1000);
        samples[frame * 2] = std::lround(tone.real() + interference.real());
        samples[frame * 2 + 1] = std::lround(tone.imag() + interference.imag());
    }
    EXPECT_GT(power(samples, 0, 0, 0, 1), -20);
}

TEST_F(hil_power, frequency_fault_controls) {
    for (double frequency : {0.0, -.25, .1, .15, .2, .244, .256,
                             .3, .35, .4, .5}) {
        SCOPED_TRACE(frequency);
        std::vector<int16_t> samples(8192 * 2);
        for (size_t frame = 0; frame < 8192; ++frame) {
            const auto tone = std::polar(400.0,
                2 * std::acos(-1) * frame * frequency);
            samples[frame * 2] = std::lround(tone.real());
            samples[frame * 2 + 1] = std::lround(tone.imag());
        }
        ::testing::TestPartResultArray failures;
        {
            using ::testing::ScopedFakeTestPartResultReporter;
            ScopedFakeTestPartResultReporter reporter(
                ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD,
                &failures);
            power(samples, 0, 0, 0, 1);
        }
        EXPECT_GT(failures.size(), 0);
    }
}

TEST_F(hil_power, chirp_fault_control) {
    std::vector<int16_t> samples(8192 * 2);
    for (size_t frame = 0; frame < 8192; ++frame) {
        const double phase = 2 * std::acos(-1) *
            (.125 * frame + .25 * frame * frame / (2 * 8192));
        const auto tone = std::polar(400.0, phase);
        samples[frame * 2] = std::lround(tone.real());
        samples[frame * 2 + 1] = std::lround(tone.imag());
    }
    ::testing::TestPartResultArray failures;
    {
        using ::testing::ScopedFakeTestPartResultReporter;
        ScopedFakeTestPartResultReporter reporter(
            ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD,
            &failures);
        power(samples, 0, 0, 0, 1);
    }
    EXPECT_GT(failures.size(), 0);
}

TEST_F(hil, fpga_reload) {
    ASSERT_NE(nullptr, fpga_image) << "Set BLADERF_HIL_FPGA_IMAGE and "
                                    "BLADERF_HIL_RESTORE_FPGA_IMAGE";
    for (size_t index = 0; index < devices.size(); ++index) {
        SCOPED_TRACE(serials[index]);
        bladerf_close(devices[index]);
        devices[index] = nullptr;
        const std::string identifier = "*:serial=" + serials[index];
        const std::string command = "timeout 120 " +
            shell_quote(BLADERF_TEST_FPGA_LOAD) + " -d " +
            shell_quote(identifier) + " -f " + shell_quote(fpga_image);
        const int result = std::system(command.c_str());
        ASSERT_EQ(0, bladerf_open(&devices[index], identifier.c_str()));
        EXPECT_EQ(0, result);
    }
}

TEST_F(hil, rfic_cold_start) {
    ASSERT_NE(nullptr, fpga_image);
    for (size_t index = 0; index < devices.size(); ++index) {
        SCOPED_TRACE(serials[index]);
        const std::string identifier = "*:serial=" + serials[index];
        for (const auto image : {fpga_image, fpga_restore}) {
            ASSERT_EQ(0, bladerf_load_fpga(devices[index], image));
            bladerf_close(devices[index]);
            devices[index] = nullptr;
            const std::string command = "BLADERF_DEFAULT_TUNING_MODE=host "
                "timeout --kill-after=5 30 " + shell_quote(BLADERF_TEST_DIGITAL_LOOPBACK) +
                " -l rfic -c 20000000 -d " + shell_quote(identifier);
            const int result = std::system(command.c_str());
            ASSERT_EQ(0, bladerf_open(&devices[index], identifier.c_str()));
            EXPECT_EQ(0, result) << image;
        }
    }
}

#ifdef BLADERF_TEST_FSK
TEST_F(hil, fsk_link) {
    for (auto &device : devices) {
        bladerf_close(device);
        device = nullptr;
    }
    const std::string command = "timeout --kill-after=5 180 " +
        shell_quote(BLADERF_TEST_FSK) + " --link-only -s 3000000 -d " +
        shell_quote("*:serial=" + serials[0]) + " -D " +
        shell_quote("*:serial=" + serials[1]) + " -g " +
        std::to_string(tx_gain) + " -G " + std::to_string(rx_gain);
    const int result = std::system(command.c_str());
    for (size_t i = 0; i < devices.size(); ++i) {
        EXPECT_EQ(0, bladerf_open(&devices[i], ("*:serial=" + serials[i]).c_str()));
    }
    EXPECT_EQ(0, result);
}
#endif

#ifdef BLADERF_TEST_PYTHON
TEST_F(hil, python_bindings) {
    for (auto &device : devices) {
        bladerf_close(device);
        device = nullptr;
    }
    const std::string command = "timeout 240 " +
        shell_quote(BLADERF_TEST_CMAKE) + " -E env " +
        shell_quote("PYTHONPATH=" BLADERF_TEST_BINDINGS "/tests:" BLADERF_TEST_BINDINGS) + " " +
        shell_quote("BLADERF_LIBRARY=" BLADERF_TEST_LIBRARY) + " " +
        shell_quote("LD_LIBRARY_PATH=" BLADERF_TEST_LIBRARY_DIR) + " " +
        shell_quote("DYLD_LIBRARY_PATH=" BLADERF_TEST_LIBRARY_DIR) + " " +
        shell_quote("BLADERF_TEST_MASTER_SERIAL=" + serials[0]) + " " +
        shell_quote("BLADERF_TEST_SLAVE_SERIAL=" + serials[1]) + " " +
        shell_quote(BLADERF_TEST_PYTHON) +
        " -B -m unittest -v test_hardware.HardwareTest";
    const int result = std::system(command.c_str());
    for (size_t index = 0; index < devices.size(); ++index) {
        const std::string identifier = "*:serial=" + serials[index];
        EXPECT_EQ(0, bladerf_open(&devices[index], identifier.c_str()));
    }
    EXPECT_EQ(0, result);
}
#endif

TEST_F(hil, sampling_formats) {
    const std::array<bladerf_format, 5> formats{
        BLADERF_FORMAT_SC16_Q11, BLADERF_FORMAT_SC16_Q11_META,
        BLADERF_FORMAT_SC8_Q7, BLADERF_FORMAT_SC8_Q7_META,
        BLADERF_FORMAT_SC16_Q11_PACKED};
    const std::array<std::pair<size_t, int>, 6> profiles{{
        {0, -1}, {1, -1}, {0, 0}, {0, 1}, {1, 0}, {1, 1}}};
    for (const auto &profile : profiles) {
        const size_t sender = profile.first;
        const int selected_lane = profile.second;
        unsigned channels = 1;
        if (selected_lane < 0) {
            channels = 2;
        }
        const size_t receiver = 1 - sender;
        auto *tx = devices[sender];
        auto *rx = devices[receiver];
        std::array<double, 2> reference{};
        for (const auto format : formats) {
            for (bool transmit : {false, true}) {
                bladerf_format tx_format = BLADERF_FORMAT_SC16_Q11;
                bladerf_format rx_format = BLADERF_FORMAT_SC16_Q11;
                unsigned tx_channels = 2, rx_channels = 2;
                if (transmit) {
                    tx_format = format;
                    tx_channels = channels;
                } else {
                    rx_format = format;
                    rx_channels = channels;
                }
                SCOPED_TRACE("sender=" + std::to_string(sender) +
                             " channels=" + std::to_string(channels) +
                             " lane=" + std::to_string(selected_lane) +
                             " tx_format=" + std::to_string(tx_format) +
                             " rx_format=" + std::to_string(rx_format));
                configure(tx, 2000000);
                ASSERT_FALSE(HasFatalFailure());
                configure(rx, 2000000);
                ASSERT_FALSE(HasFatalFailure());
                rx_formats[receiver] = rx_format;
                bladerf_channel_layout layout = BLADERF_RX_X2;
                if (rx_channels == 1) {
                    layout = BLADERF_RX_X1;
                }
                ASSERT_EQ(0, bladerf_sync_config(rx, layout,
                             rx_format, 64, 8192, 8, 3000));
                start_tx(sender, selected_lane, tx_format, tx_channels);
                ASSERT_FALSE(HasFatalFailure());
                for (int ch = 0; ch < 2; ++ch) {
                    if (rx_channels == 2 || ch == selected_lane) {
                        ASSERT_EQ(0, bladerf_enable_module(rx,
                                     BLADERF_CHANNEL_RX(ch), true));
                    }
                }
                bladerf_metadata meta{};
                meta.flags = BLADERF_META_FLAG_RX_NOW;
                bladerf_metadata *metadata = nullptr;
                if (rx_format == BLADERF_FORMAT_SC16_Q11_META ||
                    rx_format == BLADERF_FORMAT_SC8_Q7_META) {
                    metadata = &meta;
                }
                uint64_t next = 0;
                std::vector<int16_t> samples;
                for (unsigned block = 0; block < 8; ++block) {
                    samples = capture(receiver, 8192, metadata, rx_channels);
                    ASSERT_FALSE(samples.empty());
                    if (metadata != nullptr) {
                        EXPECT_EQ(8192 * rx_channels, meta.actual_count);
                        if (block > 0) {
                            EXPECT_EQ(next, meta.timestamp);
                        }
                    }
                    next = meta.timestamp + 8192;
                }
                for (int lane = 0; lane < 2; ++lane) {
                    if (selected_lane >= 0 && lane != selected_lane) {
                        continue;
                    }
                    int sample_lane = lane;
                    if (rx_channels == 1) {
                        sample_lane = 0;
                    }
                    const double level =
                        power(samples, sample_lane, 0, 0, rx_channels);
                    EXPECT_GT(level, -60);
                    EXPECT_EQ(0u, phase_slips(samples, sample_lane, rx_channels));
                    if (format == BLADERF_FORMAT_SC16_Q11) {
                        reference[lane] = level;
                    } else {
                        EXPECT_NEAR(reference[lane], level, 1.0);
                    }
                    RecordProperty("power_" + std::to_string(sender) + "_" +
                        std::to_string(tx_format) + "_" +
                        std::to_string(rx_format) + "_" +
                        std::to_string(lane) + "_x" + std::to_string(channels),
                        std::to_string(level));
                }
                stop_tx();
            }
        }
    }
}

TEST_F(hil, rx_corrections) {
    const std::array<uint16_t, 11> registers{
        0x9f, 0x169, 0x170, 0x171, 0x172, 0x173,
        0x179, 0x17a, 0x17b, 0x17c, 0x182};
    std::array<std::array<uint8_t, 11>, 2> saved_registers{};
    std::array<std::string, 2> ports;
    for (size_t index = 0; index < devices.size(); ++index) {
        auto *device = devices[index];
        for (int ch = 0; ch < 4; ++ch) {
            ASSERT_EQ(0, bladerf_enable_module(device, ch, false));
        }
        ASSERT_EQ(0, bladerf_set_tuning_mode(device, BLADERF_TUNING_MODE_HOST));
        const char *port = nullptr;
        ASSERT_EQ(0, bladerf_get_rf_port(device, BLADERF_CHANNEL_RX(0),
                                        &port));
        ports[index] = port;
        std::ostringstream initial;
        initial << port;
        for (size_t i = 0; i < registers.size(); ++i) {
            ASSERT_EQ(0, bladerf_get_rfic_register(device, registers[i],
                                                   &saved_registers[index][i]));
            initial << " " << registers[i] << ":"
                    << unsigned(saved_registers[index][i]);
        }
        RecordProperty("corrections_" + std::to_string(index), initial.str());
    }
    auto qualify = [&] {
        for (size_t sender = 0; sender < devices.size(); ++sender) {
            const size_t receiver = 1 - sender;
            auto *tx = devices[sender];
            auto *rx = devices[receiver];
            for (int lane : {0, 1}) {
                const auto channel = BLADERF_CHANNEL_RX(lane);
                for (bladerf_frequency frequency : {915000000u, 3500000000u}) {
                    const std::string profile = std::to_string(sender) + "_" +
                        std::to_string(lane) + "_" + std::to_string(frequency);
                    SCOPED_TRACE(profile);
                    configure(tx, 2000000);
                    ASSERT_FALSE(HasFatalFailure());
                    configure(rx, 2000000);
                    ASSERT_FALSE(HasFatalFailure());
                    // Separate the TX image from the RX image being measured.
                    const auto tx_frequency = frequency + 10000;
                    ASSERT_EQ(0, bladerf_set_frequency(tx,
                                 BLADERF_CHANNEL_TX(lane), tx_frequency));
                    ASSERT_EQ(0, bladerf_set_frequency(rx, channel, frequency));
                    ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X1,
                                 BLADERF_FORMAT_SC16_Q11, 16, 8192, 8, 3000));
                    start_tx(sender, lane, BLADERF_FORMAT_SC16_Q11, 1);
                    ASSERT_FALSE(HasFatalFailure());
                    ASSERT_EQ(0, bladerf_enable_module(rx, channel, true));
                    uint8_t tracking;
                    ASSERT_EQ(0, bladerf_get_rfic_register(rx, 0x169,
                                                           &tracking));
                    const uint8_t controls[]{tracking, uint8_t(tracking & ~3u)};
                    for (uint8_t control : controls) {
                        ASSERT_EQ(0, bladerf_set_rfic_register(rx, 0x169,
                                                               control));
                        std::array<std::complex<double>, 3> ratios{};
                        for (size_t order = 0; order < ratios.size(); ++order) {
                            int16_t phase = 4096, gain = -4096;
                            if (order == 2) {
                                phase = 0;
                            }
                            std::array<bladerf_correction, 2> corrections{
                                BLADERF_CORR_PHASE, BLADERF_CORR_GAIN};
                            if (order == 1) {
                                std::reverse(corrections.begin(),
                                             corrections.end());
                            }
                            for (auto correction : corrections) {
                                int16_t value = gain;
                                if (correction == BLADERF_CORR_PHASE) {
                                    value = phase;
                                }
                                ASSERT_EQ(0, bladerf_set_correction(rx, channel,
                                         correction, value));
                            }
                            int16_t value;
                            ASSERT_EQ(0, bladerf_get_correction(rx, channel,
                                     BLADERF_CORR_PHASE, &value));
                            EXPECT_EQ(phase, value);
                            ASSERT_EQ(0, bladerf_get_correction(rx, channel,
                                     BLADERF_CORR_GAIN, &value));
                            EXPECT_EQ(gain, value);
                            std::vector<int16_t> samples;
                            for (int settle = 0; settle < 24; ++settle) {
                                samples = capture(receiver, 8192, nullptr, 1);
                                ASSERT_FALSE(samples.empty());
                            }
                            std::vector<std::complex<double>> iq(8192);
                            std::complex<double> mean{}, period{};
                            int peak = 0;
                            for (size_t frame = 0; frame < iq.size(); ++frame) {
                                iq[frame] = {double(samples[frame * 2]),
                                             double(samples[frame * 2 + 1])};
                                mean += iq[frame];
                                peak = std::max({peak,
                                    std::abs(int(samples[frame * 2])),
                                    std::abs(int(samples[frame * 2 + 1]))});
                            }
                            mean /= iq.size();
                            for (size_t frame = 4; frame < iq.size(); ++frame) {
                                period += (iq[frame] - mean) *
                                          std::conj(iq[frame - 4] - mean);
                            }
                            const double frequency_radians = std::acos(-1) / 2 +
                                std::arg(period) / 4;
                            std::complex<double> desired{}, image{};
                            for (size_t frame = 0; frame < iq.size(); ++frame) {
                                const auto rotation = std::polar(1.0,
                                    -frequency_radians * frame);
                                desired += (iq[frame] - mean) * rotation;
                                image += (iq[frame] - mean) *
                                         std::conj(rotation);
                            }
                            ASSERT_GT(std::abs(desired) / iq.size(), 2.048);
                            EXPECT_LT(peak, 2047);
                            ratios[order] = image / std::conj(desired);
                            RecordProperty("image_" + profile + "_" +
                                std::to_string(control) + "_" +
                                std::to_string(order),
                                std::to_string(ratios[order].real()) + " " +
                                std::to_string(ratios[order].imag()));
                        }
                        EXPECT_LT(std::abs(ratios[0] - ratios[1]), .02);
                        EXPECT_GT(std::abs(ratios[0] - ratios[2]), .015);
                    }
                    ASSERT_EQ(0, bladerf_set_rfic_register(rx, 0x169,
                                                           tracking));
                    stop_tx();
                }
            }
        }
    };
    qualify();
    stop_tx();
    for (size_t index = 0; index < devices.size(); ++index) {
        auto *device = devices[index];
        for (int ch = 0; ch < 4; ++ch) {
            EXPECT_EQ(0, bladerf_enable_module(device, ch, false));
        }
        EXPECT_EQ(0, bladerf_set_rf_port(device, BLADERF_CHANNEL_RX(0),
                                        ports[index].c_str()));
        for (size_t i = 0; i < registers.size(); ++i) {
            EXPECT_EQ(0, bladerf_set_rfic_register(device, registers[i],
                                                   saved_registers[index][i]));
        }
        for (size_t i : {0u, 1u, 10u}) {
            uint8_t value;
            EXPECT_EQ(0, bladerf_get_rfic_register(device, registers[i],
                                                   &value));
            EXPECT_EQ(saved_registers[index][i], value);
        }
    }
}

TEST_F(hil, fpga_quick_tune_route)
{
    const auto rx = BLADERF_CHANNEL_RX(0);
    for (auto *device : devices) {
        ASSERT_EQ(0, bladerf_set_tuning_mode(device, BLADERF_TUNING_MODE_FPGA));
        for (bool active : {false, true}) {
            ASSERT_EQ(0, bladerf_enable_module(device, rx, active));
            ASSERT_EQ(0, bladerf_set_frequency(device, rx, 2800000000ULL));
            bladerf_quick_tune profile{};
            ASSERT_EQ(0, bladerf_get_quick_tune(device, rx, &profile));
            ASSERT_EQ(0, bladerf_enable_module(device, rx, true));
            ASSERT_EQ(0, bladerf_set_frequency(device, rx, 2800000000ULL));
            bladerf_rf_switch_config ordinary{}, recalled{};
            ASSERT_EQ(0, bladerf_get_rf_switch_config(device, &ordinary));
            ASSERT_EQ(0, bladerf_set_frequency(device, rx, 3400000000ULL));
            ASSERT_EQ(0, bladerf_schedule_retune(device, rx, BLADERF_RETUNE_NOW,
                                                 0, &profile));
            ASSERT_EQ(0, bladerf_get_rf_switch_config(device, &recalled));
            EXPECT_EQ(ordinary.rx1_rfic_port, recalled.rx1_rfic_port);
            EXPECT_EQ(ordinary.rx1_spdt_port, recalled.rx1_spdt_port);
        }
        ASSERT_EQ(0, bladerf_enable_module(device, rx, false));
    }
}

TEST_F(hil, replacement_phy_tx_mute)
{
    for (auto *device : devices) {
        for (auto mode : {BLADERF_TUNING_MODE_HOST, BLADERF_TUNING_MODE_FPGA,
                          BLADERF_TUNING_MODE_HOST}) {
            ASSERT_EQ(0, bladerf_set_tuning_mode(device, mode));
            if (mode == BLADERF_TUNING_MODE_HOST) {
                for (uint16_t low_reg : {0x073, 0x075}) {
                    uint8_t low, high;
                    ASSERT_EQ(0, bladerf_get_rfic_register(device, low_reg, &low));
                    ASSERT_EQ(0, bladerf_get_rfic_register(device, low_reg + 1, &high));
                    EXPECT_EQ(89750, ((high << 8) | low) * 250)
                        << "TX attenuation register " << low_reg;
                }
            }
        }
    }
}

TEST_F(hil, tx_gain_after_minimum)
{
    for (auto *device : devices) {
        ASSERT_EQ(0, bladerf_set_tuning_mode(device, BLADERF_TUNING_MODE_HOST));
        configure(device, 2000000);
        ASSERT_FALSE(HasFatalFailure());
        for (unsigned lane : { 0u, 1u }) {
            const auto ch = BLADERF_CHANNEL_TX(lane);
            SCOPED_TRACE(lane);
            ASSERT_EQ(0, bladerf_enable_module(device, ch, true));
            ASSERT_EQ(0, bladerf_enable_module(device, ch, false));
            ASSERT_EQ(0, bladerf_set_gain(device, ch, -24));
            ASSERT_EQ(0, bladerf_enable_module(device, ch, true));
            int minimum, first, second;
            ASSERT_EQ(0, bladerf_get_gain_stage(device, ch, "dsa", &minimum));
            EXPECT_EQ(-90, minimum);
            ASSERT_EQ(0, bladerf_set_gain(device, ch, 0));
            ASSERT_EQ(0, bladerf_get_gain_stage(device, ch, "dsa", &first));
            ASSERT_EQ(0, bladerf_set_gain(device, ch, 6));
            ASSERT_EQ(0, bladerf_get_gain_stage(device, ch, "dsa", &second));
            EXPECT_GT(first, minimum);
            EXPECT_EQ(6, second - first);
            ASSERT_EQ(0, bladerf_enable_module(device, ch, false));
        }
    }
}

TEST_F(hil, rx_port_payload) {
    start_tx(0, -1, BLADERF_FORMAT_SC16_Q11, 2, true);
    ASSERT_FALSE(HasFatalFailure());
    auto *rx = devices[1];
    for (int port : {0, 1, 0}) {
        SCOPED_TRACE(port);
        ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X1,
            BLADERF_FORMAT_SC16_Q11_META, 16, 4096, 8, 1000));
        for (int lane = 0; lane < 2; ++lane) {
            ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(lane),
                                               lane == port));
        }
        uint64_t enabled;
        ASSERT_EQ(0, bladerf_get_timestamp(rx, BLADERF_RX, &enabled));
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(1);
        std::array<int16_t, 8192> samples;
        bladerf_metadata meta{};
        do {
            ASSERT_LT(std::chrono::steady_clock::now(), deadline);
            meta.flags = BLADERF_META_FLAG_RX_NOW;
            ASSERT_EQ(0, bladerf_sync_rx(rx, samples.data(), 4096, &meta, 100));
            ASSERT_EQ(4096u, meta.actual_count);
            ASSERT_EQ(0u, meta.status & (BLADERF_META_STATUS_OVERRUN |
                      BLADERF_META_STATUS_UNDERRUN | BLADERF_META_STATUS_RX_HW_UNDERFLOW));
        } while (meta.timestamp < enabled + 8192);
        ASSERT_LT(std::chrono::steady_clock::now(), deadline);
        double energy = 0;
        double rotation = 0;
        for (size_t k = 2; k < samples.size(); k += 2) {
            const int i = samples[k], q = samples[k + 1];
            energy += i * i + q * q;
            rotation += q * samples[k - 2] - i * samples[k - 1];
        }
        ASSERT_GT(energy / 4095, 2048.0 * 2048 * 1e-6);
        if (port == 1) {
            rotation = -rotation;
        }
        ASSERT_GT(rotation, energy * .8) << "Unexpected tone on RX" << port + 1;
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(port), false));
    }
}

TEST_F(hil, gain_isolation) {
    for (size_t sender = 0; sender < 2; ++sender) {
        const size_t receiver = 1 - sender;
        auto *tx = devices[sender];
        auto *rx = devices[receiver];
        for (int lane = 0; lane < 2; ++lane) {
            configure(tx, 2000000);
            ASSERT_FALSE(HasFatalFailure());
            configure(rx, 2000000);
            ASSERT_FALSE(HasFatalFailure());
            ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                         BLADERF_FORMAT_SC16_Q11, 16, 8192, 8, 3000));
            start_tx(sender, lane);
            ASSERT_FALSE(HasFatalFailure());
            ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_TX(lane), true));
            ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_TX(lane), false));
            ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
            ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
            std::vector<int16_t> samples;
            for (int settle = 0; settle < 8; ++settle) {
                samples = capture(receiver);
                ASSERT_FALSE(samples.empty());
            }
            const double before = power(samples, lane);
            ASSERT_GT(before, -60) << "Verify the selected RF cable path";
            ASSERT_EQ(0, bladerf_set_gain(tx, BLADERF_CHANNEL_TX(lane), tx_gain - 6));
            bladerf_gain gain;
            ASSERT_EQ(0, bladerf_get_gain(tx, BLADERF_CHANNEL_TX(lane), &gain));
            EXPECT_EQ(tx_gain - 6, gain);
            for (int settle = 0; settle < 8; ++settle) {
                samples = capture(receiver);
                ASSERT_FALSE(samples.empty());
            }
            const double delta = power(samples, lane) - before;
            EXPECT_NEAR(-6, delta, 1.5);
            ASSERT_EQ(0, bladerf_set_gain(tx, BLADERF_CHANNEL_TX(lane), tx_gain));
            for (int settle = 0; settle < 8; ++settle) {
                samples = capture(receiver);
                ASSERT_FALSE(samples.empty());
            }
            EXPECT_NEAR(0, power(samples, lane) - before, 1.0);
            RecordProperty("delta_" + std::to_string(sender) + "_" +
                           std::to_string(lane), std::to_string(delta));
            stop_tx();
        }
    }
}

TEST_F(hil, shared_lo_gain_calibration)
{
    namespace fs = std::filesystem;
    const auto dir =
        fs::temp_directory_path() /
        ("bladerf-shared-lo-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(fs::create_directory(dir));

    auto sweep = [&](bladerf *device, bladerf_tuning_mode mode,
                     bladerf_direction direction, const std::string &run) {
        ASSERT_EQ(0, bladerf_set_tuning_mode(device, mode));
        bladerf_tuning_mode actual;
        ASSERT_EQ(0, bladerf_get_tuning_mode(device, &actual));
        ASSERT_EQ(mode, actual);
        const bool tx                    = direction == BLADERF_TX;
        const bladerf_channel channels[] = { CHANNEL_IDX(direction, 0),
                                             CHANNEL_IDX(direction, 1) };
        const auto csv = dir / (tx ? "tx_sweep.csv" : "rx_sweep.csv");
        if (!fs::exists(csv)) {
            ASSERT_TRUE(
                fs::copy_file(fs::path("output") / csv.filename(), csv));
        }
        for (auto ch : channels) {
            ASSERT_EQ(0, bladerf_load_gain_calibration(device, ch,
                                                       csv.string().c_str()));
            ASSERT_EQ(0, bladerf_enable_module(device, ch, true));
        }

        const int target[] = { 24, 30 };
        // Rounded corrections from the two measured CSV knots for each chain.
        const int first  = tx ? -2 : 2;
        const int last[] = { tx ? -6 : -3, tx ? -5 : -4 };
        for (unsigned mask = 0; mask < 4; ++mask) {
            SCOPED_TRACE("enabled_mask=" + std::to_string(mask));
            for (int lane : { 0, 1 }) {
                ASSERT_EQ(0, bladerf_enable_gain_calibration(
                                 device, channels[lane], mask & (1u << lane)));
            }
            for (auto source : channels) {
                SCOPED_TRACE("retuned_channel=" + std::to_string(source));
                ASSERT_EQ(0, bladerf_set_frequency(device, source, 1500000000));
                for (int lane : { 0, 1 }) {
                    const auto ch = channels[lane];
                    int expected  = target[lane];
                    if (mask & (1u << lane)) {
                        expected -= first;
                    }
                    ASSERT_EQ(0, bladerf_set_gain(device, ch, target[lane]));
                    int gain;
                    ASSERT_EQ(0, bladerf_get_gain(device, ch, &gain));
                    EXPECT_EQ(expected, gain) << "initial channel " << ch;
                }
                ASSERT_EQ(0,
                          bladerf_set_frequency(device, source, 2450000000ULL));
                for (int lane : { 0, 1 }) {
                    const auto ch = channels[lane];
                    int expected  = target[lane];
                    if (mask & (1u << lane)) {
                        expected -= last[lane];
                    }
                    bladerf_frequency frequency;
                    int gain;
                    ASSERT_EQ(0, bladerf_get_frequency(device, ch, &frequency));
                    EXPECT_NEAR(2450000000.0, double(frequency), 100) << ch;
                    ASSERT_EQ(0, bladerf_get_gain(device, ch, &gain));
                    EXPECT_EQ(expected, gain)
                        << "retuned LO, observed channel " << ch;
                }
            }
        }
        RecordProperty(run, "both retune orders, calibration masks 0..3");
    };

    for (size_t i = 0; i < devices.size(); ++i) {
        auto *device = devices[i];
        for (auto mode :
             { BLADERF_TUNING_MODE_HOST, BLADERF_TUNING_MODE_FPGA }) {
            const std::string tuning =
                mode == BLADERF_TUNING_MODE_HOST ? "host" : "fpga";
            for (auto direction : { BLADERF_RX, BLADERF_TX }) {
                const auto run = "radio_" + std::to_string(i) + "_" + tuning +
                                 (direction == BLADERF_RX ? "_rx" : "_tx");
                SCOPED_TRACE(run);
                sweep(device, mode, direction, run);
                for (int lane : { 0, 1 }) {
                    const auto ch = CHANNEL_IDX(direction, lane);
                    EXPECT_EQ(
                        0, bladerf_enable_gain_calibration(device, ch, false));
                    EXPECT_EQ(0, bladerf_enable_module(device, ch, false));
                }
            }
        }
    }
    fs::remove_all(dir);
}

#if LIBBLADERF_API_VERSION >= 0x02070000
TEST_F(hil, quick_tune_shared_slots)
{
    const auto rx = BLADERF_CHANNEL_RX(0);
    const bladerf_frequency original = 2400000000ULL;
    const bladerf_sample_rate rate = 4000000;
    for (auto *device : devices) {
        struct bladerf_version fpga{};
        ASSERT_EQ(0, bladerf_fpga_version(device, &fpga));
        const bool legacy = std::make_tuple(fpga.major, fpga.minor, fpga.patch) <
                            std::make_tuple(0, 16, 1);
        const int expected = legacy ? BLADERF_ERR_UNSUPPORTED : 0;
        if (legacy) {
            RecordProperty("legacy_readback", "host");
            ASSERT_EQ(0, bladerf_set_tuning_mode(device, BLADERF_TUNING_MODE_HOST));
        }
        ASSERT_EQ(0, bladerf_set_sample_rate(device, rx, rate, nullptr));
        ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X1,
                                         BLADERF_FORMAT_SC16_Q11_META,
                                         16, 8192, 8, 3000));
        ASSERT_EQ(0, bladerf_enable_module(device, rx, true));
        ASSERT_EQ(0, bladerf_set_frequency(device, rx, original));
        std::array<bladerf_quick_tune, 10> profiles{};
        for (auto &profile : profiles) {
            ASSERT_EQ(0, bladerf_get_quick_tune(device, rx, &profile));
        }

        ASSERT_EQ(profiles[1].rffe_profile, profiles[9].rffe_profile);
        ASSERT_EQ(0, bladerf_set_frequency(device, rx, 2450000000ULL));
        ASSERT_EQ(0, bladerf_update_quick_tune(device, rx, &profiles[2]));
        EXPECT_EQ(expected, bladerf_update_quick_tune(device, rx, &profiles[1]));
        ASSERT_EQ(0, bladerf_schedule_retune(device, rx, BLADERF_RETUNE_NOW,
                                             0, &profiles[9]));
        bladerf_frequency recalled;
        ASSERT_EQ(0, bladerf_get_frequency(device, rx, &recalled));
        EXPECT_NEAR(original, recalled, 1000);

        ASSERT_EQ(profiles[0].rffe_profile, profiles[8].rffe_profile);
        ASSERT_EQ(0, bladerf_set_frequency(device, rx, 2475000000ULL));
        struct bladerf_quick_tune extra{};
        if (!legacy) {
            for (unsigned i = profiles.size(); i < 16; ++i) {
                ASSERT_EQ(0, bladerf_get_quick_tune(device, rx, &extra));
            }
        }
        bladerf_timestamp now;
        ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_RX, &now));
        const auto due = now + rate / 4;
        ASSERT_EQ(0, bladerf_schedule_retune(device, rx, due, 0, &profiles[0]));
        const int busy = legacy ? BLADERF_ERR_UNSUPPORTED : BLADERF_ERR_WOULD_BLOCK;
        EXPECT_EQ(busy, bladerf_update_quick_tune(device, rx, &profiles[8]));
        if (!legacy) {
            ASSERT_EQ(0, bladerf_get_quick_tune(device, rx, &extra));
            ASSERT_EQ(profiles[0].rffe_profile, extra.rffe_profile);
        }
        ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_RX, &now));
        ASSERT_LT(now, due);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_RX, &now));
        ASSERT_GT(now, due);
        ASSERT_EQ(0, bladerf_get_frequency(device, rx, &recalled));
        EXPECT_NEAR(original, recalled, 1000);
        ASSERT_EQ(0, bladerf_cancel_scheduled_retunes(device, rx));
        ASSERT_EQ(0, bladerf_set_frequency(device, rx, 2475000000ULL));
        EXPECT_EQ(expected, bladerf_update_quick_tune(device, rx, &profiles[8]));
        if (!legacy) {
            ASSERT_EQ(0, bladerf_schedule_retune(device, rx, BLADERF_RETUNE_NOW,
                                                 0, &profiles[8]));
            ASSERT_EQ(0, bladerf_get_frequency(device, rx, &recalled));
            ASSERT_NEAR(2475000000ULL, recalled, 1000);
            ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_RX, &now));
            const auto next = now + rate;
            ASSERT_EQ(0, bladerf_schedule_retune(device, rx, next, 0, &profiles[0]));
            ASSERT_EQ(0, bladerf_get_frequency(device, rx, &recalled));
            EXPECT_NEAR(2475000000ULL, recalled, 1000);
            ASSERT_EQ(0, bladerf_cancel_scheduled_retunes(device, rx));
            ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_RX, &now));
            ASSERT_LT(now, next);
            ASSERT_EQ(0, bladerf_get_frequency(device, rx, &recalled));
            EXPECT_NEAR(2475000000ULL, recalled, 1000);
        }
        ASSERT_EQ(0, bladerf_enable_module(device, rx, false));
    }
}
#endif

TEST_F(hil, quick_tune_refresh) {
#if LIBBLADERF_API_VERSION >= 0x02070000
    const bladerf_frequency original_frequency = 2997000000;
    const bladerf_frequency refreshed_frequency = 3004000000;
    RecordProperty("control_modes", "host fpga");
    for (auto mode : {BLADERF_TUNING_MODE_HOST, BLADERF_TUNING_MODE_FPGA}) {
        SCOPED_TRACE("control_mode=" + std::to_string(mode));
        for (auto *device : devices) {
            for (int channel = 0; channel < 4; ++channel) {
                ASSERT_EQ(0, bladerf_enable_module(device, channel, false));
            }
            ASSERT_EQ(0, bladerf_set_tuning_mode(device, mode));
            for (auto ch : {BLADERF_CHANNEL_RX(0), BLADERF_CHANNEL_TX(0)}) {
                auto other = BLADERF_CHANNEL_RX(0);
                if (ch == BLADERF_CHANNEL_RX(0)) {
                    other = BLADERF_CHANNEL_TX(0);
                }
                const bladerf_frequency target = 1056000000;
                bladerf_quick_tune saved{};
                bladerf_frequency actual = 0;
                ASSERT_EQ(0, bladerf_set_frequency(device, other, 950400000));
                ASSERT_EQ(0, bladerf_set_frequency(device, ch, target));
                ASSERT_EQ(0, bladerf_get_quick_tune(device, ch, &saved));
                ASSERT_EQ(0, bladerf_set_frequency(device, ch, 864000000));
                ASSERT_EQ(0, bladerf_schedule_retune(device, ch,
                             BLADERF_RETUNE_NOW, 0, &saved));
                ASSERT_EQ(0, bladerf_get_frequency(device, ch, &actual));
                EXPECT_EQ(target, actual);
                ASSERT_EQ(0, bladerf_set_frequency(device, other, 892800000));
                ASSERT_EQ(0, bladerf_set_frequency(device, ch, target));
                ASSERT_EQ(0, bladerf_get_frequency(device, ch, &actual));
                EXPECT_EQ(target, actual);

                bladerf_quick_tune copy{};
                ASSERT_EQ(0, bladerf_set_frequency(device, ch, 3500000000ULL));
                ASSERT_EQ(0, bladerf_schedule_retune(device, ch,
                             BLADERF_RETUNE_NOW, 0, &saved));
                ASSERT_EQ(0, bladerf_get_quick_tune(device, ch, &copy));
                EXPECT_EQ(saved.port, copy.port);
                EXPECT_EQ(saved.spdt, copy.spdt);
                ASSERT_EQ(0, bladerf_set_frequency(device, ch, 864000000));
                ASSERT_EQ(0, bladerf_schedule_retune(device, ch,
                             BLADERF_RETUNE_NOW, 0, &copy));
                ASSERT_EQ(0, bladerf_get_frequency(device, ch, &actual));
                EXPECT_EQ(target, actual);
            }
        }
        for (bladerf_direction direction : {BLADERF_RX, BLADERF_TX}) {
            for (size_t sender = 0; sender < devices.size(); ++sender) {
                const size_t receiver = 1 - sender;
                auto *tx = devices[sender];
                auto *rx = devices[receiver];
                for (int lane = 0; lane < 2; ++lane) {
                    configure(tx, 2000000);
                    ASSERT_FALSE(HasFatalFailure());
                    configure(rx, 2000000);
                    ASSERT_FALSE(HasFatalFailure());
                    auto *tuned = tx;
                    bladerf_channel channel = BLADERF_CHANNEL_TX(lane);
                    bladerf_format format = BLADERF_FORMAT_SC16_Q11;
                    uint16_t setup_address = 0x29a;
                    if (direction == BLADERF_RX) {
                        tuned = rx;
                        channel = BLADERF_CHANNEL_RX(lane);
                        format = BLADERF_FORMAT_SC16_Q11_META;
                        setup_address = 0x25a;
                    }
                    ASSERT_EQ(0, bladerf_set_frequency(tuned, channel,
                                                       original_frequency));
                    bladerf_quick_tune refreshed{}, retained{};
                    ASSERT_EQ(0, bladerf_get_quick_tune(tuned, channel, &refreshed));
                    ASSERT_EQ(0, bladerf_get_quick_tune(tuned, channel, &retained));
                    const auto identity = refreshed;
                    ASSERT_EQ(0, bladerf_set_frequency(tuned, channel,
                                                       refreshed_frequency));
                    for (unsigned refresh = 0; refresh < 300; ++refresh) {
                        ASSERT_EQ(0, bladerf_update_quick_tune(tuned, channel,
                                                               &refreshed));
                        ASSERT_EQ(identity.nios_profile, refreshed.nios_profile);
                        ASSERT_EQ(identity.rffe_profile, refreshed.rffe_profile);
                    }
                    ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                                 format, 64, 8192, 8, 3000));
                    rx_formats[receiver] = format;
                    ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
                    ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
                    start_tx(sender, lane, BLADERF_FORMAT_SC16_Q11_META);
                    ASSERT_FALSE(HasFatalFailure());
                    for (unsigned hop = 0; hop < 7; ++hop) {
                        SCOPED_TRACE("direction=" + std::to_string(direction) +
                                     " sender=" + std::to_string(sender) +
                                     " lane=" + std::to_string(lane) +
                                     " hop=" + std::to_string(hop));
                        bladerf_quick_tune *profile = &retained;
                        bladerf_frequency frequency = original_frequency;
                        if (hop % 2 != 0) {
                            profile = &refreshed;
                            frequency = refreshed_frequency;
                        }
                        if (direction == BLADERF_TX) {
                            ASSERT_EQ(0, bladerf_set_frequency(rx,
                                         BLADERF_CHANNEL_RX(lane), frequency));
                        } else {
                            ASSERT_EQ(0, bladerf_set_frequency(tx,
                                         BLADERF_CHANNEL_TX(lane), frequency));
                        }
                        if (hop == 4 || hop == 6) {
                            ASSERT_EQ(0, bladerf_set_frequency(tuned, channel,
                                                               frequency));
                        } else {
                            bladerf_timestamp timestamp = BLADERF_RETUNE_NOW;
                            if (hop >= 2) {
                                ASSERT_EQ(0, bladerf_get_timestamp(tuned, direction,
                                                                  &timestamp));
                                timestamp += 200000;
                            }
                            ASSERT_EQ(0, bladerf_schedule_retune(tuned, channel,
                                                                 timestamp, 0, profile));
                            if (hop >= 2) {
                                const auto deadline = std::chrono::steady_clock::now() +
                                                      std::chrono::seconds(2);
                                bladerf_timestamp now = 0;
                                while (now < timestamp) {
                                    ASSERT_LT(std::chrono::steady_clock::now(),
                                              deadline);
                                    std::this_thread::sleep_for(
                                        std::chrono::milliseconds(1));
                                    ASSERT_EQ(0, bladerf_get_timestamp(tuned, direction,
                                                                      &now));
                                }
                            }
                        }
                        bladerf_frequency readback = 0;
                        ASSERT_EQ(0, bladerf_get_frequency(tuned, channel,
                                                          &readback));
                        EXPECT_NEAR(double(frequency), double(readback), 10);
                        uint8_t fastlock_setup;
                        ASSERT_EQ(0, bladerf_get_rfic_register(tuned, setup_address,
                                                               &fastlock_setup));
                        RecordProperty("fastlock_" + std::to_string(mode) + "_" +
                                       std::to_string(direction) + "_" +
                                       std::to_string(sender) + "_" +
                                       std::to_string(lane) + "_" + std::to_string(hop),
                                       unsigned(fastlock_setup));
                        if (hop == 4 || hop == 6) {
                            EXPECT_EQ(0u, fastlock_setup & 1u);
                        }
                        bladerf_metadata metadata{};
                        metadata.flags = BLADERF_META_FLAG_RX_NOW;
                        bladerf_metadata *meta = nullptr;
                        if (direction == BLADERF_RX) {
                            meta = &metadata;
                            std::vector<int16_t> discarded(65536 * 2);
                            for (unsigned settle = 0; settle < 8; ++settle) {
                                ASSERT_EQ(0, bladerf_sync_rx(rx, discarded.data(),
                                                             65536, meta, 3000));
                                ASSERT_GT(meta->actual_count, 0u);
                            }
                        }
                        std::vector<int16_t> samples;
                        for (unsigned settle = 0; settle < 8; ++settle) {
                            samples = capture(receiver, 32768, meta);
                            ASSERT_FALSE(samples.empty());
                        }
                        EXPECT_GT(power(samples, lane), -60);
                        if (hop == 0) {
                            const auto saved = *profile;
                            EXPECT_EQ(BLADERF_ERR_INVAL,
                                      bladerf_update_quick_tune(tuned, channel,
                                                                 profile));
                            EXPECT_EQ(saved.nios_profile, profile->nios_profile);
                            EXPECT_EQ(saved.rffe_profile, profile->rffe_profile);
                            EXPECT_EQ(saved.port, profile->port);
                            EXPECT_EQ(saved.spdt, profile->spdt);
                            ASSERT_EQ(0, bladerf_schedule_retune(tuned, channel,
                                         BLADERF_RETUNE_NOW, 0, profile));
                            for (unsigned settle = 0; settle < 8; ++settle) {
                                samples = capture(receiver, 32768, meta);
                                ASSERT_FALSE(samples.empty());
                            }
                            EXPECT_GT(power(samples, lane), -60);
                        }
                    }
                    stop_tx();
                    ASSERT_EQ(0, bladerf_cancel_scheduled_retunes(tuned, channel));
                }
            }
        }
    }

#else
    FAIL() << "Quick-tune profile refresh is unavailable";
#endif
}

TEST_F(hil, stream_counters) {
#ifdef BLADERF_TEST_STREAM_COUNTERS
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        SCOPED_TRACE("sender=" + std::to_string(sender));
        const size_t receiver = 1 - sender;
        auto *tx = devices[sender];
        auto *rx = devices[receiver];
        bladerf_stream_counters rx_before{}, tx_before{}, rx_after{}, tx_after{};
        const int supported =
            bladerf_get_stream_counters(tx, BLADERF_TX, &tx_before);
        if (supported == BLADERF_ERR_UNSUPPORTED) {
            struct bladerf_version fpga{};
            ASSERT_EQ(0, bladerf_fpga_version(tx, &fpga));
            EXPECT_LT(std::make_tuple(fpga.major, fpga.minor, fpga.patch),
                      std::make_tuple(0, 16, 1));
            RecordProperty("counter_support_" + std::to_string(sender),
                           "legacy FPGA");
            continue;
        }
        ASSERT_EQ(0, supported);
        RecordProperty("counter_support_" + std::to_string(sender), "available");
        configure(tx, 2000000);
        ASSERT_FALSE(HasFatalFailure());
        configure(rx, 2000000);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0, bladerf_get_stream_counters(rx, BLADERF_RX, &rx_before));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        ASSERT_EQ(0, bladerf_get_stream_counters(rx, BLADERF_RX, &rx_after));
        EXPECT_GT(rx_after.overruns, rx_before.overruns);
        const uint64_t rx_injected = rx_after.overruns - rx_before.overruns;
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), false));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), false));
        ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                     BLADERF_FORMAT_SC16_Q11_META, 64, 8192, 8, 3000));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
        start_tx(sender, -1);
        ASSERT_FALSE(HasFatalFailure());
        bladerf_metadata meta{};
        meta.flags = BLADERF_META_FLAG_RX_NOW;
        std::vector<int16_t> samples(65536 * 2);
        for (unsigned settle = 0; settle < 16; ++settle) {
            ASSERT_EQ(0, bladerf_sync_rx(rx, samples.data(), 65536, &meta, 3000));
            ASSERT_GT(meta.actual_count, 0u);
        }
        samples = capture(receiver, 32768, &meta);
        ASSERT_FALSE(samples.empty());
        const double before = power(samples, 0);
        ASSERT_GT(before, -60);
        ASSERT_EQ(0, bladerf_get_stream_counters(rx, BLADERF_RX, &rx_before));
        ASSERT_EQ(0, bladerf_get_stream_counters(tx, BLADERF_TX, &tx_before));
        EXPECT_EQ(0u, rx_before.underruns);
        EXPECT_EQ(0u, tx_before.overruns);
        stop_tx();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        ASSERT_EQ(0, bladerf_get_stream_counters(rx, BLADERF_RX, &rx_after));
        ASSERT_EQ(0, bladerf_get_stream_counters(tx, BLADERF_TX, &tx_after));
        EXPECT_GE(rx_after.overruns, rx_before.overruns);
        EXPECT_GT(tx_after.underruns, tx_before.underruns);
        EXPECT_EQ(0u, rx_after.underruns);
        EXPECT_EQ(0u, tx_after.overruns);
        uint32_t status = 0;
        samples.resize(65536 * 2);
        for (unsigned settle = 0; settle < 16; ++settle) {
            ASSERT_EQ(0, bladerf_sync_rx(rx, samples.data(), 65536, &meta, 3000));
            ASSERT_GT(meta.actual_count, 0u);
            ASSERT_LE(meta.actual_count, 65536u);
            status |= meta.status;
        }
        EXPECT_NE(0u, status & BLADERF_META_STATUS_OVERRUN);
        std::ofstream starved(capture_dir + "/starved-" + serials[sender] +
                               ".sc16", std::ios::binary);
        starved.write(reinterpret_cast<const char *>(samples.data()),
                      meta.actual_count * 2 * sizeof(samples[0]));
        ASSERT_TRUE(starved.good());
        ASSERT_GE(meta.actual_count, 8u);
        const unsigned frames = meta.actual_count / 2;
        const std::complex<double> rotation[4]{{1, 0}, {0, -1}, {-1, 0}, {0, 1}};
        double quiet = 0;
        for (unsigned frame = 0; frame + 3 < frames; frame += 4) {
            std::complex<double> quarter_bin{};
            for (unsigned tap = 0; tap < 4; ++tap) {
                const unsigned offset = (frame + tap) * 4;
                quarter_bin += std::complex<double>(samples[offset],
                                      samples[offset + 1]) * rotation[tap];
            }
            quiet += std::norm(quarter_bin) / 16;
        }
        quiet /= (frames / 4) * (2048.0 * 2048);
        EXPECT_LT(10 * std::log10(std::max(quiet, 1e-20)), before - 15);
        RecordProperty("starved_tone_dbfs_" + std::to_string(sender),
                       std::to_string(10 * std::log10(std::max(quiet, 1e-20))));
        start_tx(sender, -1);
        ASSERT_FALSE(HasFatalFailure());
        for (unsigned settle = 0; settle < 8; ++settle) {
            ASSERT_EQ(0, bladerf_sync_rx(rx, samples.data(), 65536, &meta, 3000));
            ASSERT_GT(meta.actual_count, 0u);
        }
        for (unsigned settle = 0; settle < 4; ++settle) {
            samples = capture(receiver, 32768, &meta);
            ASSERT_FALSE(samples.empty());
        }
        EXPECT_NEAR(before, power(samples, 0), 1.0);
        RecordProperty("rx_overruns_" + std::to_string(sender),
                       std::to_string(rx_injected));
        RecordProperty("tx_underruns_" + std::to_string(sender),
                       std::to_string(tx_after.underruns - tx_before.underruns));
        stop_tx();
    }
#else
    FAIL() << "Stream counter observation is unavailable";
#endif
}

#ifdef BLADERF_TEST_STREAM_CONFIG
TEST_F(hil, dormant_stream_disable)
{
    for (size_t i = 0; i < devices.size(); ++i) {
        const std::string selector = "*:serial=" + serials[i];
        bladerf_close(devices[i]);
        devices[i] = nullptr;
        for (const auto *mode : {"host", "fpga"}) {
            for (const auto *option : {"--idle-rx-disable", "--idle-tx-disable"}) {
                const std::string cmd = std::string("BLADERF_DEFAULT_TUNING_MODE=")
                    + mode + " timeout 20 " + shell_quote(BLADERF_TEST_STREAM_CONFIG)
                    + " " + shell_quote(selector) + " " + option;
                EXPECT_EQ(0, std::system(cmd.c_str())) << mode << " " << option;
            }
        }
        ASSERT_EQ(0, bladerf_open(&devices[i], selector.c_str()));
    }
}

TEST_F(hil, triggered_rate_change) {
    for (size_t i = 0; i < devices.size(); ++i) {
        const std::string selector = "*:serial=" + serials[i];
        bladerf_close(devices[i]);
        devices[i] = nullptr;
        const std::string cmd = "timeout 20 \"" BLADERF_TEST_STREAM_CONFIG
                                "\" '" + selector + "' ";
        for (const auto *option : {"--trigger-rate", "--rx-reconfigure"}) {
            SCOPED_TRACE(option);
            EXPECT_EQ(0, std::system((cmd + option).c_str()));
        }
        ASSERT_EQ(0, bladerf_open(&devices[i], selector.c_str()));
    }
}
#endif

#if defined(__linux__) && defined(BLADERF_TEST_CTRL)
TEST_F(hil, control_threads) {
    std::filesystem::create_directories(capture_dir);
    for (size_t index = 0; index < devices.size(); ++index) {
        for (const auto *mode : {"host", "fpga"}) {
            SCOPED_TRACE("serial=" + serials[index] + " mode=" + mode);
            bladerf_close(devices[index]);
            devices[index] = nullptr;
            const std::string log = capture_dir + "/control-" +
                                    serials[index] + "-" + mode + ".log";
            const std::string command = "timeout 120 \"" BLADERF_TEST_CTRL
                "\" -d '*:serial=" + serials[index] +
                "' -t threads --fast -T " + mode + " > '" + log + "' 2>&1";
            const int result = std::system(command.c_str());
            ASSERT_EQ(0, bladerf_open(&devices[index],
                                     ("*:serial=" + serials[index]).c_str()));
            std::ifstream input(log);
            std::ostringstream text;
            text << input.rdbuf();
            EXPECT_EQ(0, result) << text.str();
        }
    }
}
#endif

TEST_F(hil, tx_reconfiguration) {
    unsigned rate = 61440000;
    const char *requested = std::getenv("BLADERF_HIL_TX_RECONFIG_RATE");
    if (requested != nullptr) {
        std::istringstream input(requested);
        ASSERT_TRUE(input >> rate);
        ASSERT_TRUE(input.eof());
        ASSERT_TRUE(rate == 2000000 || rate == 61440000);
    }
    RecordProperty("selected_rate", rate);
    const unsigned rx_buffers = rate == 2000000 ? 64 : 16;
    for (size_t index = 0; index < devices.size(); ++index) {
        auto *device = devices[index];
        for (const auto mode : {BLADERF_TUNING_MODE_HOST,
                                BLADERF_TUNING_MODE_FPGA}) {
            SCOPED_TRACE("serial=" + serials[index] +
                         " mode=" + std::to_string(mode));
            ASSERT_EQ(0, bladerf_set_tuning_mode(device, mode));
            ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_RX(0),
                                                rate, nullptr));
            ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X1,
                BLADERF_FORMAT_SC16_Q11_META, rx_buffers, 8192, 8, 1000));
            ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), true));
            ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(0), true));
            std::atomic<bool> stop{false};
            std::atomic<int> rx_status{0};
            std::ostringstream discontinuity;
            std::atomic<uint64_t> received{0};
            std::thread reader([&] {
                std::vector<int16_t> samples(16384);
                uint64_t next = 0;
                bool started = false;
                while (!stop) {
                    bladerf_metadata meta{};
                    meta.flags = BLADERF_META_FLAG_RX_NOW;
                    const int status = bladerf_sync_rx(device, samples.data(),
                                                       8192, &meta, 1000);
                    if (status != 0) {
                        rx_status = status;
                        break;
                    }
                    if (rate == 2000000 &&
                        ((meta.status & BLADERF_META_STATUS_OVERRUN) != 0 ||
                         (started && meta.timestamp != next))) {
                        discontinuity << "RX metadata status=" << meta.status
                                      << " after " << received.load()
                                      << " samples, next=" << next
                                      << " got=" << meta.timestamp
                                      << " count=" << meta.actual_count;
                        break;
                    }
                    next = meta.timestamp + meta.actual_count;
                    started = true;
                    received += meta.actual_count;
                }
            });
            int tx_status = 0;
            unsigned rounds = 0;
            std::vector<int16_t> samples(16384);
            const auto start = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - start <
                   std::chrono::seconds(10)) {
                tx_status = bladerf_sync_config(device, BLADERF_TX_X1,
                    BLADERF_FORMAT_SC16_Q11_META, 16, 8192, 8, 1000);
                if (tx_status != 0) break;
                for (unsigned buffer = 0; buffer < 28; ++buffer) {
                    bladerf_metadata meta{};
                    if (buffer == 0) {
                        meta.flags = BLADERF_META_FLAG_TX_BURST_START |
                                     BLADERF_META_FLAG_TX_NOW;
                    }
                    tx_status = bladerf_sync_tx(device, samples.data(), 8192,
                                                &meta, 1000);
                    if (tx_status != 0) break;
                }
                if (tx_status != 0) break;
                ++rounds;
                std::this_thread::sleep_for(std::chrono::microseconds(250));
            }
            stop = true;
            reader.join();
            EXPECT_EQ(0, tx_status);
            EXPECT_EQ(0, rx_status.load());
            EXPECT_TRUE(discontinuity.str().empty()) << discontinuity.str();
            EXPECT_GE(rounds, 10u);
            EXPECT_GE(received.load(), 8192u);
            const auto suffix = "_" + std::to_string(index) + "_" +
                                std::to_string(mode);
            RecordProperty("tx_reconfigurations" + suffix, rounds);
            RecordProperty("rx_samples" + suffix, std::to_string(received.load()));
            ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(0), false));
            ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), false));
        }
    }
}

TEST_F(hil, future_tx_teardown) {
    for (auto *device : devices) {
        ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            2000000, nullptr));
        ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_TX_X1,
            BLADERF_FORMAT_SC16_Q11_META, 16, 8192, 8, 5000));
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(0), true));
        std::vector<int16_t> samples(16384);
        bladerf_metadata meta{};
        ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_TX, &meta.timestamp));
        const uint64_t before = meta.timestamp;
        meta.timestamp += 20000000;
        meta.flags = BLADERF_META_FLAG_TX_BURST_START;
        for (unsigned buffer = 0; buffer < 12; ++buffer) {
            ASSERT_EQ(0, bladerf_sync_tx(device, samples.data(), 8192, &meta, 1000));
            meta.flags = 0;
        }
        ASSERT_EQ(BLADERF_ERR_INVAL, bladerf_sync_config(device, BLADERF_TX_X1,
            BLADERF_FORMAT_SC16_Q11_META, 16, 8192, 16, 1000));
        ASSERT_EQ(0, bladerf_sync_tx(device, samples.data(), 1, &meta, 1000));
        ASSERT_EQ(BLADERF_ERR_INVAL, bladerf_sync_config(device, BLADERF_TX_X1,
            static_cast<bladerf_format>(-1), 16, 8192, 8, 1000));
        ASSERT_EQ(0, bladerf_sync_tx(device, samples.data(), 1, &meta, 1000));
        const auto start = std::chrono::steady_clock::now();
        ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_TX_X1,
            BLADERF_FORMAT_SC16_Q11_META, 16, 8192, 8, 1000));
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        EXPECT_LT(elapsed, 8000);
        uint64_t after;
        ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_TX, &after));
        EXPECT_GE(after, before);
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(0), false));
    }
}

TEST_F(hil, async_tx_high_rate) {
    std::vector<unsigned> rates{76800000u, 100000000u, 122880000u};
    const char *selection = std::getenv("BLADERF_HIL_ASYNC_RATE");
    if (selection != nullptr) {
        std::istringstream input(selection);
        unsigned rate = 0;
        ASSERT_TRUE(input >> rate);
        ASSERT_TRUE(input.eof());
        ASSERT_NE(rates.end(), std::find(rates.begin(), rates.end(), rate));
        rates = {rate};
        RecordProperty("selected_rate", rate);
    }
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        const size_t receiver = 1 - sender;
        auto *tx = devices[sender];
        auto *rx = devices[receiver];
        for (unsigned rate : rates) {
            SCOPED_TRACE("sender=" + std::to_string(sender) +
                         " rate=" + std::to_string(rate));
            for (auto *device : devices) {
                for (int channel = 0; channel < 4; ++channel) {
                    ASSERT_EQ(0, bladerf_enable_module(device, channel, false));
                }
                ASSERT_EQ(0, bladerf_enable_feature(device,
                             BLADERF_FEATURE_DEFAULT, true));
                configure(device, 2000000);
                ASSERT_FALSE(HasFatalFailure());
            }
            ASSERT_EQ(0, bladerf_set_bandwidth(tx, BLADERF_CHANNEL_TX(0),
                                               56000000, nullptr));
            ASSERT_EQ(0, bladerf_enable_feature(tx,
                         BLADERF_FEATURE_OVERSAMPLE, true));
            bladerf_sample_rate actual;
            ASSERT_EQ(0, bladerf_set_sample_rate(tx, BLADERF_CHANNEL_TX(0),
                                                rate, &actual));
            ASSERT_EQ(rate, actual);
            ASSERT_EQ(0, bladerf_set_frequency(tx, BLADERF_CHANNEL_TX(0),
                                               915000000));
            ASSERT_EQ(0, bladerf_set_gain(tx, BLADERF_CHANNEL_TX(0), 30));
            ASSERT_EQ(0, bladerf_set_frequency(rx, BLADERF_CHANNEL_RX(0),
                                               915000000 + actual / 4 - 500000));
            bladerf_gain receive_gain = 0;
            if (std::getenv("BLADERF_HIL_RX_GAIN") != nullptr) {
                receive_gain = rx_gain;
            }
            ASSERT_EQ(0, bladerf_set_gain(rx, BLADERF_CHANNEL_RX(0), receive_gain));
            ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X1,
                         BLADERF_FORMAT_SC16_Q11_META, 64, 32768, 16, 3000));
            rx_formats[receiver] = BLADERF_FORMAT_SC16_Q11_META;
            ASSERT_EQ(0, bladerf_set_stream_timeout(tx, BLADERF_TX, 3000));
            struct async_state {
                std::atomic<bool> *stop;
                std::atomic<uint64_t> samples{0};
                std::chrono::steady_clock::time_point last_callback{};
                uint64_t maximum_callback_gap_ns = 0;
                void **buffers = nullptr;
                size_t index = 0;
            } state;
            state.stop = &stop;
            struct bladerf_stream *stream = nullptr;
            auto callback = [](bladerf *, struct bladerf_stream *, bladerf_metadata *,
                               void *, size_t count, void *opaque) -> void * {
                auto *state = static_cast<async_state *>(opaque);
                if (state->stop->load()) {
                    return BLADERF_STREAM_SHUTDOWN;
                }
                const auto now = std::chrono::steady_clock::now();
                if (state->samples != 0) {
                    state->maximum_callback_gap_ns = std::max(
                        state->maximum_callback_gap_ns,
                        uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            now - state->last_callback).count()));
                }
                state->last_callback = now;
                state->samples += count;
                void *buffer = state->buffers[state->index];
                state->index = (state->index + 1) % 64;
                return buffer;
            };
            ASSERT_EQ(0, bladerf_init_stream(&stream, tx, callback,
                         &state.buffers, 64, BLADERF_FORMAT_SC8_Q7,
                         65536, 32, &state));
            const int8_t tone[] = {127, 0, 0, 127, -127, 0, 0, -127};
            for (unsigned buffer = 0; buffer < 64; ++buffer) {
                auto *samples = static_cast<int8_t *>(state.buffers[buffer]);
                for (size_t sample = 0; sample < 65536 * 2; sample += 8) {
                    std::copy(std::begin(tone), std::end(tone), samples + sample);
                }
            }
            int result = bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true);
            EXPECT_EQ(0, result);
            if (result == 0) {
                result = bladerf_enable_module(tx, BLADERF_CHANNEL_TX(0), true);
                EXPECT_EQ(0, result);
            }
            if (result == 0) {
                uint8_t tx_delay = 0;
                result = bladerf_get_rfic_register(tx, 0x007, &tx_delay);
                EXPECT_EQ(0, result);
                RecordProperty("tx_delay_" + std::to_string(sender) + "_" +
                               std::to_string(rate), int(tx_delay));
            }
            if (result != 0) {
                bladerf_deinit_stream(stream);
                return;
            }
            stop = false;
            tx_status = 0;
            transmitter = std::thread([this, stream] {
                tx_status = bladerf_stream(stream, BLADERF_TX_X1);
            });
            std::vector<int16_t> samples(8192 * 2);
            bladerf_metadata meta{};
            meta.flags = BLADERF_META_FLAG_RX_NOW;
            for (unsigned settle = 0; settle < 288; ++settle) {
                result = bladerf_sync_rx(rx, samples.data(), 8192, &meta, 3000);
                EXPECT_EQ(0, result);
                if (result != 0) {
                    break;
                }
            }
#ifdef BLADERF_TEST_STREAM_COUNTERS
            bladerf_stream_counters before{}, after{};
            const int counters = bladerf_get_stream_counters(tx, BLADERF_TX, &before);
            EXPECT_TRUE(counters == 0 || counters == BLADERF_ERR_UNSUPPORTED);
#endif
            const double reference_power = power(samples, 0, 0, 0, 1);
            EXPECT_GT(reference_power, -60);
            std::filesystem::create_directories(capture_dir);
            std::ofstream recording(capture_dir + "/async-" +
                std::to_string(sender) + "-" + std::to_string(rate) + ".sc16",
                std::ios::binary);
            const uint64_t sent = state.samples;
            const auto start = std::chrono::steady_clock::now();
            uint64_t received = 0;
            double minimum_power = 0;
            while (result == 0 && std::chrono::steady_clock::now() - start <
                                  std::chrono::seconds(3)) {
                result = bladerf_sync_rx(rx, samples.data(), 8192, &meta, 3000);
                EXPECT_EQ(0, result);
                if (result != 0) {
                    break;
                }
                EXPECT_EQ(8192u, meta.actual_count);
                EXPECT_EQ(0u, meta.status & BLADERF_META_STATUS_OVERRUN);
                received += meta.actual_count;
                recording.write(reinterpret_cast<const char *>(samples.data()),
                                samples.size() * sizeof(samples[0]));
                power(samples, 0, 0, 0, 1);
                for (size_t first = 0; first < 8192; first += 256) {
                    const auto begin = samples.begin() + first * 2;
                    const double energy = std::inner_product(
                        begin, begin + 512, begin, 0.0);
                    const double level = 10 * std::log10(std::max(
                        energy / 256 / (2048.0 * 2048), 1e-20));
                    minimum_power = std::min(minimum_power, level);
                }
            }
            const double elapsed = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - start).count();
            const uint64_t transmitted = state.samples.load() - sent;
#ifdef BLADERF_TEST_STREAM_COUNTERS
            if (counters == 0) {
                EXPECT_EQ(0, bladerf_get_stream_counters(tx, BLADERF_TX, &after));
                EXPECT_EQ(before.underruns, after.underruns);
                RecordProperty("underruns_" + std::to_string(sender) + "_" +
                               std::to_string(rate),
                               std::to_string(after.underruns - before.underruns));
            }
#endif
            stop_tx();
            RecordProperty("callback_gap_ns_" + std::to_string(sender) + "_" +
                std::to_string(rate), std::to_string(state.maximum_callback_gap_ns));
            bladerf_deinit_stream(stream);
            EXPECT_TRUE(recording.good());
            EXPECT_GT(minimum_power, reference_power - 6);
            EXPECT_GT(transmitted, actual * elapsed * .90);
            EXPECT_GT(received, 2000000 * elapsed * .90);
            RecordProperty("async_" + std::to_string(sender) + "_" +
                           std::to_string(rate),
                           std::to_string(transmitted) + " samples in " +
                           std::to_string(elapsed) + " s, minimum " +
                           std::to_string(minimum_power) + " dBFS");
        }
    }
}

TEST_F(hil, oversample_retune) {
    for (size_t index = 0; index < devices.size(); ++index) {
        auto *device = devices[index];
        configure(device, 2000000);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0, bladerf_enable_feature(device,
                                           BLADERF_FEATURE_OVERSAMPLE, true));
        ASSERT_EQ(0, bladerf_set_frequency(device, BLADERF_CHANNEL_RX(0),
                                          916000000));
        bladerf_sample_rate rate;
        ASSERT_EQ(0, bladerf_get_sample_rate(device, BLADERF_CHANNEL_RX(0),
                                            &rate));
        EXPECT_EQ(2000000u, rate);
        ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            96000000, nullptr));
        ASSERT_EQ(0, bladerf_get_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            &rate));
        ASSERT_EQ(96000000u, rate) << "Rate must be valid before retuning";
        ASSERT_EQ(0, bladerf_set_frequency(device, BLADERF_CHANNEL_TX(0),
                                          122657000));
        ASSERT_EQ(0, bladerf_get_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            &rate));
        EXPECT_EQ(96000000u, rate);
        RecordProperty("retuned_rate_" + std::to_string(index),
                       std::to_string(rate));
    }
}

TEST_F(hil, rate_configuration) {
    for (auto *device : devices) {
        configure(device, 30720000);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0, bladerf_enable_feature(device,
                                           BLADERF_FEATURE_OVERSAMPLE, true));
        bladerf_sample_rate rate;
        ASSERT_EQ(0, bladerf_get_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            &rate));
        EXPECT_EQ(30720000u, rate);
        EXPECT_EQ(BLADERF_ERR_RANGE,
                  bladerf_set_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                          2000000, nullptr));
        ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            96000000, nullptr));
        ASSERT_EQ(0, bladerf_enable_feature(device,
                                           BLADERF_FEATURE_DEFAULT, true));
        ASSERT_EQ(0, bladerf_get_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            &rate));
        EXPECT_EQ(96000000u, rate);
        ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            48000000, nullptr));
        ASSERT_EQ(0, bladerf_get_sample_rate(device, BLADERF_CHANNEL_TX(0),
                                            &rate));
        EXPECT_EQ(48000000u, rate);
    }
}

TEST_F(hil, rate_transition_minimum) {
    for (auto *device : devices) {
        for (unsigned initial : {2000000, 30720000}) {
            for (bladerf_channel channel :
                 {BLADERF_CHANNEL_RX(0), BLADERF_CHANNEL_TX(0)}) {
                configure(device, initial);
                ASSERT_FALSE(HasFatalFailure());
                ASSERT_EQ(0, bladerf_enable_feature(device,
                           BLADERF_FEATURE_OVERSAMPLE, true));
                ASSERT_EQ(0, bladerf_set_sample_rate(device, channel,
                                                    6250000, nullptr));
                bladerf_sample_rate rate;
                ASSERT_EQ(0, bladerf_get_sample_rate(device, channel, &rate));
                EXPECT_EQ(6250000u, rate);
                ASSERT_EQ(0, bladerf_enable_feature(device,
                           BLADERF_FEATURE_DEFAULT, true));
                EXPECT_EQ(0, bladerf_set_sample_rate(device, channel,
                                                    3125000, nullptr));
                ASSERT_EQ(0, bladerf_get_sample_rate(device, channel, &rate));
                EXPECT_EQ(3125000u, rate);
            }
        }
    }
}

TEST_F(hil, oversample_sc16_rx) {
    for (auto *device : devices) {
        configure(device, 30720000);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0, bladerf_enable_feature(device, BLADERF_FEATURE_OVERSAMPLE,
                                            true));
        ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_RX(0),
                                             76800000, nullptr));
        std::vector<int16_t> samples(8192 * 2);
        for (auto format : {BLADERF_FORMAT_SC16_Q11, BLADERF_FORMAT_SC16_Q11_META}) {
            EXPECT_EQ(BLADERF_ERR_UNSUPPORTED,
                      bladerf_sync_config(device, BLADERF_TX_X1, format, 32,
                                          8192, 8, 3000));
            ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X1, format, 32,
                                             8192, 8, 3000));
            ASSERT_EQ(
                0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), true));
            bladerf_metadata meta{};
            meta.flags = BLADERF_META_FLAG_RX_NOW;
            auto *metadata = format == BLADERF_FORMAT_SC16_Q11_META ? &meta : nullptr;
            ASSERT_EQ(0, bladerf_sync_rx(device, samples.data(), 8192, metadata,
                                         3000));
            if (metadata) {
                EXPECT_EQ(8192u, meta.actual_count);
            }
            ASSERT_EQ(
                0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), false));
        }
    }
}

TEST_F(hil, oversample_bandwidth) {
    for (size_t index = 0; index < devices.size(); ++index) {
        auto *device = devices[index];
        configure(device, 30720000);
        ASSERT_FALSE(HasFatalFailure());
        const bladerf_channel rx = BLADERF_CHANNEL_RX(0);
        const bladerf_bandwidth initial_bw = index == 0 ? 18000000 : 46080000;
        ASSERT_EQ(0, bladerf_set_bandwidth(device, rx, initial_bw, nullptr));
        ASSERT_EQ(0, bladerf_enable_feature(device,
                     BLADERF_FEATURE_OVERSAMPLE, true));
        ASSERT_EQ(0, bladerf_set_sample_rate(device, rx, 61440000, nullptr));
        bladerf_bandwidth bandwidth;
        ASSERT_EQ(0, bladerf_get_bandwidth(device, rx, &bandwidth));
        EXPECT_EQ(56000000u, bandwidth);
        ASSERT_EQ(0, bladerf_set_frequency(device, rx, 916000000));
        ASSERT_EQ(0, bladerf_get_bandwidth(device, rx, &bandwidth));
        EXPECT_EQ(56000000u, bandwidth);
        ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_RX(0),
                                             122880000, nullptr));
        for (const auto ch : {BLADERF_CHANNEL_RX(0), BLADERF_CHANNEL_TX(0)}) {
            bladerf_bandwidth before, after;
            bladerf_sample_rate rate_before, rate_after;
            ASSERT_EQ(0, bladerf_get_bandwidth(device, ch, &before));
            ASSERT_EQ(0, bladerf_get_sample_rate(device, ch, &rate_before));
            bladerf_bandwidth actual = 0;
            ASSERT_NE(before, 6000000u);
            EXPECT_EQ(0, bladerf_set_bandwidth(device, ch, 6000000, nullptr));
            EXPECT_EQ(0, bladerf_set_bandwidth(device, ch, 6000000, &actual));
            EXPECT_EQ(before, actual);
            ASSERT_EQ(0, bladerf_get_bandwidth(device, ch, &after));
            ASSERT_EQ(0, bladerf_get_sample_rate(device, ch, &rate_after));
            EXPECT_EQ(before, after);
            EXPECT_EQ(rate_before, rate_after);
        }
        ASSERT_EQ(0, bladerf_enable_feature(device,
                     BLADERF_FEATURE_OVERSAMPLE, false));
        ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_RX(0),
                                             61440000, nullptr));
        ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X1,
                     BLADERF_FORMAT_SC16_Q11_META, 512, 122880, 32, 3500));
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), true));
        std::vector<int16_t> samples(61440 * 2);
        uint64_t next = 0;
        unsigned int reads = 0;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(10);
        do {
            bladerf_metadata meta{};
            meta.flags = BLADERF_META_FLAG_RX_NOW;
            ASSERT_EQ(0, bladerf_sync_rx(device, samples.data(), 61440,
                                         &meta, 3500));
            EXPECT_EQ(61440u, meta.actual_count);
            EXPECT_GE(meta.timestamp, next);
            next = meta.timestamp + meta.actual_count;
            ++reads;
        } while (std::chrono::steady_clock::now() < deadline);
        EXPECT_GT(reads, 1u);
        RecordProperty("native_reads_" + std::to_string(index), reads);
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), false));
    }
}

TEST_F(hil, fpga_rx2_startup_continuity)
{
    constexpr unsigned samples = 8192;
    std::array<int16_t, 2 * samples> buffer{};
    for (auto *device : devices) {
        ASSERT_EQ(0, bladerf_set_tuning_mode(device, BLADERF_TUNING_MODE_FPGA));
        ASSERT_EQ(0, bladerf_set_sample_rate(device, BLADERF_CHANNEL_RX(0),
                                             2000000, nullptr));
        ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X2,
                                         BLADERF_FORMAT_SC16_Q11_META, 64,
                                         samples, 8, 3000));
        ASSERT_EQ(0,
                  bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), true));

        bladerf_timestamp next = 0;
        for (unsigned block = 0; block < 128; ++block) {
            if (block == 1) {
                ASSERT_EQ(0, bladerf_enable_module(
                                 device, BLADERF_CHANNEL_RX(1), true));
            }
            bladerf_metadata meta{};
            meta.flags = BLADERF_META_FLAG_RX_NOW;
            ASSERT_EQ(0, bladerf_sync_rx(device, buffer.data(), samples, &meta,
                                         3000));
            ASSERT_EQ(samples, meta.actual_count) << block;
            ASSERT_EQ(0u, meta.status & BLADERF_META_STATUS_OVERRUN) << block;
            if (block != 0) {
                ASSERT_EQ(next, meta.timestamp) << block;
            }
            next = meta.timestamp + samples / 2;
        }
        ASSERT_EQ(0,
                  bladerf_enable_module(device, BLADERF_CHANNEL_RX(1), false));
        ASSERT_EQ(0,
                  bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), false));
    }
}

TEST_F(hil, rx2_startup) {
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        const size_t receiver = 1 - sender;
        configure(devices[sender], 40000000);
        ASSERT_FALSE(HasFatalFailure());
        configure(devices[receiver], 40000000);
        ASSERT_FALSE(HasFatalFailure());
        auto *rx = devices[receiver];
        ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                     BLADERF_FORMAT_SC16_Q11, 16, 8192, 8, 3500));
        start_tx(sender, -1);
        ASSERT_FALSE(HasFatalFailure());
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
        const auto samples = capture(receiver, 131072);
        ASSERT_FALSE(samples.empty());
        for (int lane = 0; lane < 2; ++lane) {
            const double early = power(samples, lane, 0, 32768);
            const double late = power(samples, lane, 32768, 32768);
            EXPECT_GT(late, -60);
            EXPECT_GT(early - late, -6);
            EXPECT_LT(early - late, 3);
            RecordProperty("startup_delta_" + std::to_string(sender) + "_" +
                           std::to_string(lane), std::to_string(early - late));
        }
        stop_tx();
    }
}

TEST_F(hil, async_rx_metadata) {
    for (size_t index = 0; index < devices.size(); ++index) {
        const char *bits = index == 0 ? "8" : "16";
        SCOPED_TRACE(bits);
        if (!fpga_image) {
            ASSERT_EQ(0, bladerf_sync_config(devices[index], BLADERF_RX_X1,
                         BLADERF_FORMAT_SC16_Q11, 16, 8192, 8, 1000));
        }
        const std::string identifier = "*:serial=" + serials[index];
        bladerf_close(devices[index]);
        devices[index] = nullptr;
        const std::string command = "BLADERF_DEFAULT_TUNING_MODE=host "
            "timeout --kill-after=5 15 " + shell_quote(BLADERF_TEST_RX_META) +
            " -a -s 20000000 -l 65536 -c 32 -b " + bits + " -d " +
            shell_quote(identifier);
        const int result = std::system(command.c_str());
        ASSERT_EQ(0, bladerf_open(&devices[index], identifier.c_str()));
        EXPECT_EQ(0, result);
    }
}

TEST_F(hil, rx_lifecycle) {
    for (const auto mode : {BLADERF_TUNING_MODE_HOST,
                            BLADERF_TUNING_MODE_FPGA}) {
        for (size_t index = 0; index < devices.size(); ++index) {
            auto *device = devices[index];
            ASSERT_EQ(0, bladerf_set_tuning_mode(device, mode));
            bladerf_rx_mux mux;
            ASSERT_EQ(0, bladerf_get_rx_mux(device, &mux));
            const std::pair<unsigned, bladerf_format> prior_streams[] = {
                {0, BLADERF_FORMAT_SC16_Q11}, {1, BLADERF_FORMAT_SC16_Q11},
                {2, BLADERF_FORMAT_SC16_Q11}, {1, BLADERF_FORMAT_SC8_Q7},
            };
            for (const auto &[channels, format] : prior_streams) {
                SCOPED_TRACE("mode=" + std::to_string(mode) + " device=" +
                    serials[index] + " prior_channels=" +
                    std::to_string(channels) + " format=" + std::to_string(format));
                configure(device, 2000000);
                ASSERT_FALSE(HasFatalFailure());
                ASSERT_EQ(0, bladerf_set_rx_mux(device,
                                               BLADERF_RX_MUX_32BIT_COUNTER));
                if (channels != 0) {
                    bladerf_channel_layout layout = BLADERF_RX_X1;
                    if (channels == 2) {
                        layout = BLADERF_RX_X2;
                    }
                    ASSERT_EQ(0, bladerf_sync_config(device, layout, format,
                                                     16, 8192, 8, 1000));
                    for (unsigned ch = 0; ch < channels; ++ch) {
                        ASSERT_EQ(0, bladerf_enable_module(device,
                                     BLADERF_CHANNEL_RX(ch), true));
                    }
                    std::vector<uint32_t> samples(8192 * channels);
                    ASSERT_EQ(0, bladerf_sync_rx(device, samples.data(),
                                 samples.size(), nullptr, 1000));
                    if (channels == 2) {
                        for (size_t i = 0; i < samples.size(); i += 2) {
                            ASSERT_EQ(samples[i], samples[i + 1]);
                        }
                    }
                    for (unsigned ch = 0; ch < channels; ++ch) {
                        ASSERT_EQ(0, bladerf_enable_module(device,
                                     BLADERF_CHANNEL_RX(ch), false));
                    }
                }
                for (unsigned async_channels : {1u, 2u}) {
                    SCOPED_TRACE("async_channels=" +
                                 std::to_string(async_channels));
                    std::array<size_t, 3> counts{0, 0, async_channels};
                    struct bladerf_stream *raw = nullptr;
                    ASSERT_EQ(0, bladerf_init_stream(&raw, device,
                        [](bladerf *, struct bladerf_stream *, bladerf_metadata *,
                           void *samples, size_t n, void *user) -> void * {
                            auto &counts =
                                *static_cast<std::array<size_t, 3> *>(user);
                            const auto *counter =
                                static_cast<const uint32_t *>(samples);
                            for (size_t i = 1; i < n; ++i) {
                                if (counts[2] == 1) {
                                    if (counter[i] != counter[i - 1] + 1) {
                                        ++counts[1];
                                    }
                                } else if (i % 2 == 1 &&
                                           counter[i] != counter[i - 1]) {
                                    ++counts[1];
                                }
                            }
                            counts[0] += n;
                            if (counts[0] >= 65536 || counts[1] != 0) {
                                return BLADERF_STREAM_SHUTDOWN;
                            }
                            return samples;
                        }, nullptr, 16, BLADERF_FORMAT_SC16_Q11, 8192, 8, &counts));
                    std::unique_ptr<struct bladerf_stream,
                                    decltype(&bladerf_deinit_stream)>
                        stream(raw, bladerf_deinit_stream);
                    ASSERT_EQ(0, bladerf_enable_module(device,
                                 BLADERF_CHANNEL_RX(0), true));
                    bladerf_channel_layout layout = BLADERF_RX_X1;
                    if (async_channels == 2) {
                        layout = BLADERF_RX_X2;
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        ASSERT_EQ(0, bladerf_enable_module(device,
                                     BLADERF_CHANNEL_RX(1), true));
                    }
                    ASSERT_EQ(0, bladerf_stream(stream.get(), layout));
                    EXPECT_EQ(0u, counts[1]);
                    EXPECT_GE(counts[0], 65536u);
                    std::string key = "async_count_" + std::to_string(mode) + "_" +
                        std::to_string(index) + "_" + std::to_string(channels) +
                        "_" + std::to_string(async_channels);
                    if (format == BLADERF_FORMAT_SC8_Q7) {
                        key += "_sc8";
                    }
                    RecordProperty(key, counts[0]);
                    ASSERT_EQ(0, bladerf_enable_module(device,
                                 BLADERF_CHANNEL_RX(0), false));
                    if (async_channels == 2) {
                        ASSERT_EQ(0, bladerf_enable_module(device,
                                     BLADERF_CHANNEL_RX(1), false));
                    }
                }
            }
            ASSERT_EQ(0, bladerf_set_rx_mux(device, mux));
        }
    }
}

TEST_F(hil, tx_now_continuity) {
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        const size_t receiver = 1 - sender;
        configure(devices[sender], 2000000);
        ASSERT_FALSE(HasFatalFailure());
        configure(devices[receiver], 2000000);
        ASSERT_FALSE(HasFatalFailure());
        auto *rx = devices[receiver];
        ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                     BLADERF_FORMAT_SC16_Q11_META, 16, 8192, 8, 3000));
        start_tx(sender, -1, BLADERF_FORMAT_SC16_Q11_META);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
        uint64_t next = 0;
        for (unsigned block = 0; block < 32; ++block) {
            bladerf_metadata meta{};
            meta.flags = BLADERF_META_FLAG_RX_NOW;
            const auto samples = capture(receiver, 32768, &meta);
            ASSERT_FALSE(samples.empty());
            if (block > 0) {
                EXPECT_EQ(next, meta.timestamp);
                for (int lane = 0; lane < 2; ++lane) {
                    EXPECT_GT(power(samples, lane), -60);
                    EXPECT_EQ(0u, phase_slips(samples, lane));
                }
            }
            next = meta.timestamp + 32768;
        }
        stop_tx();
    }
}

TEST_F(hil, scheduled_bursts) {
    const int16_t tone[8] = {2047, 0, 0, 2047, -2047, 0, 0, -2047};
    const struct {
        bool mimo;
        unsigned period;
        bladerf_format format;
    } profiles[] = {
        {false, 50000, BLADERF_FORMAT_SC16_Q11_META},
        {false, 10000, BLADERF_FORMAT_SC16_Q11_META},
        {true, 50000, BLADERF_FORMAT_SC16_Q11_META},
        {true, 10000, BLADERF_FORMAT_SC16_Q11_META},
        {false, 50000, BLADERF_FORMAT_SC8_Q7_META},
        {false, 10000, BLADERF_FORMAT_SC8_Q7_META},
        {true, 50000, BLADERF_FORMAT_SC8_Q7_META},
        {true, 10000, BLADERF_FORMAT_SC8_Q7_META},
    };
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        const size_t receiver = 1 - sender;
        auto *tx = devices[sender];
        auto *rx = devices[receiver];
        for (const auto &profile : profiles) {
            const bool mimo = profile.mimo;
            const unsigned period = profile.period;
            const auto format = profile.format;
            for (int lane = 0; lane < 2; ++lane) {
                SCOPED_TRACE("sender=" + std::to_string(sender) +
                             " lane=" + std::to_string(lane) +
                             " mimo=" + std::to_string(mimo) +
                             " format=" + std::to_string(format) +
                             " period=" + std::to_string(period));
                configure(tx, 5000000);
                ASSERT_FALSE(HasFatalFailure());
                configure(rx, 5000000);
                ASSERT_FALSE(HasFatalFailure());
                ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                             BLADERF_FORMAT_SC16_Q11_META, 64, 8192, 8, 3000));
                bladerf_channel_layout layout = BLADERF_TX_X1;
                unsigned channels = 1;
                if (mimo) {
                    layout = BLADERF_TX_X2;
                    channels = 2;
                }
                ASSERT_EQ(0, bladerf_sync_config(tx, layout,
                             format, 64, 8192, 8, 3000));
                ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
                ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
                ASSERT_EQ(0, bladerf_enable_module(tx, BLADERF_CHANNEL_TX(lane), true));
                if (mimo) {
                    ASSERT_EQ(0, bladerf_enable_module(tx,
                                 BLADERF_CHANNEL_TX(1 - lane), true));
                }
                tx_samples.assign((8192 + 2) * channels * 2, 0);
                unsigned tx_lane = 0;
                if (mimo) {
                    tx_lane = lane;
                }
                for (size_t frame = 0; frame < 8192; ++frame) {
                    tx_samples[(frame * channels + tx_lane) * 2] = tone[(frame % 4) * 2];
                    tx_samples[(frame * channels + tx_lane) * 2 + 1] = tone[(frame % 4) * 2 + 1];
                }
                std::array<int16_t, 8> zeros{};
                bladerf_metadata idle{};
                idle.flags = BLADERF_META_FLAG_TX_NOW |
                             BLADERF_META_FLAG_TX_BURST_START |
                             BLADERF_META_FLAG_TX_BURST_END;
                ASSERT_EQ(0, bladerf_sync_tx(tx, zeros.data(), channels * 2,
                                             &idle, 3000));
                uint64_t start;
                ASSERT_EQ(0, bladerf_get_timestamp(tx, BLADERF_TX, &start));
                constexpr uint64_t lead = 500000;
                start += lead;
                tx_status = 0;
                transmitter = std::thread([this, tx, start, period, format] {
                    std::vector<int8_t> raw;
                    const void *buffer = tx_samples.data();
                    if (format == BLADERF_FORMAT_SC8_Q7_META) {
                        raw.resize(tx_samples.size());
                        std::transform(tx_samples.begin(), tx_samples.end(),
                            raw.begin(), [](int16_t value) {
                                return int8_t(value / 16);
                            });
                        buffer = raw.data();
                    }
                    for (unsigned burst = 0; burst < 10; ++burst) {
                        bladerf_metadata meta{};
                        meta.timestamp = start + burst * period;
                        if (period == 50000) {
                            meta.flags = BLADERF_META_FLAG_TX_BURST_START |
                                         BLADERF_META_FLAG_TX_BURST_END;
                        } else {
                            meta.flags = BLADERF_META_FLAG_TX_UPDATE_TIMESTAMP;
                            if (burst == 0) {
                                meta.flags = BLADERF_META_FLAG_TX_BURST_START;
                            }
                            if (burst == 9) {
                                meta.flags |= BLADERF_META_FLAG_TX_BURST_END;
                            }
                        }
                        const int result = bladerf_sync_tx(tx, buffer,
                                              tx_samples.size() / 2, &meta, 3000);
                        if (result != 0) {
                            tx_status = result;
                            break;
                        }
                    }
                });
                uint64_t capture_end;
                ASSERT_EQ(0, bladerf_get_timestamp(rx, BLADERF_RX, &capture_end));
                capture_end += lead + 10 * period;
                std::vector<int16_t> samples;
                uint64_t next = 0;
                for (unsigned block = 0; block < 16 || next < capture_end; ++block) {
                    ASSERT_LT(block, 32u);
                    bladerf_metadata meta{};
                    meta.flags = BLADERF_META_FLAG_RX_NOW;
                    const auto data = capture(receiver, 65536, &meta);
                    ASSERT_FALSE(data.empty());
                    if (block > 0) {
                        EXPECT_EQ(next, meta.timestamp);
                    }
                    next = meta.timestamp + 65536;
                    samples.insert(samples.end(), data.begin(), data.end());
                }
                stop_tx();
                const auto edges = burst_edges(samples, lane);
                ASSERT_EQ(10u, edges.size()) << "sender=" << sender
                                             << " lane=" << lane
                                             << " mimo=" << mimo;
                ASSERT_LT(edges.back().second, samples.size() / 4);
                for (size_t index = 0; index < edges.size(); ++index) {
                    EXPECT_NEAR(8192, edges[index].second - edges[index].first, 16);
                    EXPECT_NEAR(index * period,
                                edges[index].first - edges[0].first, 16);
                }
                ASSERT_GT(edges[0].second - edges[0].first, 128u);
                EXPECT_GT(power(samples, lane, edges[0].first + 64,
                                edges[0].second - edges[0].first - 128), -60);
            }
        }
    }
}

TEST_F(hil, signed_rx_gain) {
    for (auto *device : devices) {
        for (auto mode : {BLADERF_TUNING_MODE_HOST, BLADERF_TUNING_MODE_FPGA}) {
            ASSERT_EQ(0, bladerf_set_tuning_mode(device, mode));
            configure(device, 5000000);
            ASSERT_FALSE(HasFatalFailure());
            for (int lane = 0; lane < 2; ++lane) {
                const auto channel = BLADERF_CHANNEL_RX(lane);
                ASSERT_EQ(0, bladerf_set_frequency(device, channel, 5000000000ULL));
                ASSERT_EQ(0, bladerf_enable_module(device, channel, true));
                for (int expected : {-12, -6, 0, 12}) {
                    ASSERT_EQ(0, bladerf_set_gain(device, channel, expected));
                    int actual = 0;
                    ASSERT_EQ(0, bladerf_get_gain(device, channel, &actual));
                    EXPECT_EQ(expected, actual) << "channel=" << lane;
                }
                ASSERT_EQ(0, bladerf_enable_module(device, channel, false));
            }
        }
    }
}

TEST_F(hil, tx_metadata_flags) {
    std::array<int16_t, 8192> zeros{};
    for (auto *device : devices) {
        for (const auto format : {BLADERF_FORMAT_SC16_Q11_META,
                                  BLADERF_FORMAT_SC8_Q7_META}) {
            for (const auto layout : {BLADERF_TX_X1, BLADERF_TX_X2}) {
                SCOPED_TRACE("format=" + std::to_string(format) +
                             " layout=" + std::to_string(layout));
                ASSERT_EQ(0, bladerf_sync_config(device, layout, format,
                                                 16, 8192, 8, 3000));
                ASSERT_EQ(0, bladerf_enable_module(device,
                             BLADERF_CHANNEL_TX(0), true));
                if (layout == BLADERF_TX_X2) {
                    ASSERT_EQ(0, bladerf_enable_module(device,
                                 BLADERF_CHANNEL_TX(1), true));
                }
                EXPECT_EQ(BLADERF_ERR_INVAL, bladerf_sync_tx(
                              device, zeros.data(), 0, nullptr, 3000));
                bladerf_metadata meta{};
                meta.flags = BLADERF_META_FLAG_TX_NOW;
                EXPECT_EQ(BLADERF_ERR_INVAL, bladerf_sync_tx(
                              device, zeros.data(), 0, &meta, 3000));
                meta.flags = BLADERF_META_FLAG_TX_BURST_END;
                EXPECT_EQ(BLADERF_ERR_INVAL, bladerf_sync_tx(
                              device, zeros.data(), 0, &meta, 3000));
                for (unsigned repeat = 0; repeat < 2; ++repeat) {
                    meta.flags = BLADERF_META_FLAG_TX_NOW |
                                 BLADERF_META_FLAG_TX_BURST_START |
                                 BLADERF_META_FLAG_TX_BURST_END;
                    EXPECT_EQ(0, bladerf_sync_tx(device, zeros.data(), 4096,
                                                 &meta, 3000));
                }
                ASSERT_EQ(0, bladerf_enable_module(device,
                             BLADERF_CHANNEL_TX(0), false));
                if (layout == BLADERF_TX_X2) {
                    ASSERT_EQ(0, bladerf_enable_module(device,
                                 BLADERF_CHANNEL_TX(1), false));
                }
            }
        }
    }
}

TEST_F(hil, stream_reuse) {
    std::array<int16_t, 8192> zeros{};
    for (auto *device : devices) {
        for (unsigned repeat = 0; repeat < 2; ++repeat) {
            ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_TX_X1,
                         BLADERF_FORMAT_SC16_Q11_META, 16, 8192, 8, 3000));
            ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(0), true));
            bladerf_metadata meta{};
            ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_TX, &meta.timestamp));
            meta.timestamp += 1000000;
            meta.flags = BLADERF_META_FLAG_TX_BURST_START |
                         BLADERF_META_FLAG_TX_BURST_END;
            ASSERT_EQ(0, bladerf_sync_tx(device, zeros.data(), zeros.size() / 2,
                                         &meta, 3000)) << "repeat=" << repeat;
            ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(0), false));
        }
    }
}

TEST_F(hil, effective_rate)
{
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        const size_t receiver = 1 - sender;
        auto *tx              = devices[sender];
        auto *rx              = devices[receiver];
        for (unsigned mode = 0; mode < 3; ++mode) {
            ASSERT_EQ(
                0, bladerf_enable_feature(tx, BLADERF_FEATURE_DEFAULT, true));
            ASSERT_EQ(
                0, bladerf_enable_feature(rx, BLADERF_FEATURE_DEFAULT, true));
            configure(tx, 5000000);
            ASSERT_FALSE(HasFatalFailure());
            configure(rx, 10000000);
            ASSERT_FALSE(HasFatalFailure());
            if (mode > 0) {
                ASSERT_EQ(0, bladerf_enable_feature(
                                 rx, BLADERF_FEATURE_OVERSAMPLE, true));
            }
            if (mode == 1) {
                bladerf_rational_rate rate{ 10000000, 0, 1 };
                ASSERT_EQ(0, bladerf_set_rational_sample_rate(
                                 rx, BLADERF_CHANNEL_RX(0), &rate, nullptr));
            } else {
                ASSERT_EQ(0, bladerf_set_sample_rate(rx, BLADERF_CHANNEL_RX(0),
                                                     10000000, nullptr));
            }
            rx_formats[receiver] = BLADERF_FORMAT_SC8_Q7;
            ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                                             rx_formats[receiver], 64, 8192, 8,
                                             3000));
            start_tx(sender, -1);
            ASSERT_FALSE(HasFatalFailure());
            ASSERT_EQ(0,
                      bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
            ASSERT_EQ(0,
                      bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
            std::vector<int16_t> samples;
            for (unsigned settle = 0; settle < 8; ++settle) {
                samples = capture(receiver);
                ASSERT_FALSE(samples.empty());
            }
            for (int lane = 0; lane < 2; ++lane) {
                std::complex<double> adjacent{}, period{};
                double energy = 0;
                for (size_t frame = 0; frame < 4096; ++frame) {
                    const std::complex<double> sample(
                        samples[frame * 4 + lane * 2],
                        samples[frame * 4 + lane * 2 + 1]);
                    energy += std::norm(sample);
                    if (frame > 0) {
                        const std::complex<double> previous(
                            samples[(frame - 1) * 4 + lane * 2],
                            samples[(frame - 1) * 4 + lane * 2 + 1]);
                        adjacent += sample * std::conj(previous);
                    }
                    if (frame >= 4) {
                        const std::complex<double> previous(
                            samples[(frame - 4) * 4 + lane * 2],
                            samples[(frame - 4) * 4 + lane * 2 + 1]);
                        period += sample * std::conj(previous);
                    }
                }
                SCOPED_TRACE("mode=" + std::to_string(mode) +
                             " lane=" + std::to_string(lane));
                EXPECT_GT(energy / 4096, 2048.0 * 2048 * 1e-6);
                EXPECT_NEAR(.125, std::arg(adjacent) / (2 * std::acos(-1)),
                            .025);
                EXPECT_NEAR(.125,
                            std::abs(std::arg(period)) / (8 * std::acos(-1)),
                            .005);
            }
            stop_tx();
            rx_formats[receiver] = BLADERF_FORMAT_SC16_Q11;
        }
    }
}

enum class rate_read_result { progress, transition, failed };
static constexpr auto rate_read_timeout = std::chrono::milliseconds(1000);

static rate_read_result classify_rate_read(
    int result, unsigned start_epoch, unsigned end_epoch,
    std::chrono::steady_clock::duration elapsed)
{
    const bool during_setter = start_epoch != end_epoch || (start_epoch & 1u);
    const bool reached_deadline =
        result == BLADERF_ERR_TIMEOUT && elapsed >= rate_read_timeout;
    if (during_setter && (result == 0 || reached_deadline)) {
        return rate_read_result::transition;
    }
    if (result == 0) {
        return rate_read_result::progress;
    }
    return rate_read_result::failed;
}

TEST(TEST_LIBBLADERF, active_rate_read_progress)
{
    using namespace std::chrono;
    const auto deadline = milliseconds(1000);
    const auto timeout = BLADERF_ERR_TIMEOUT;
    EXPECT_EQ(rate_read_result::progress, classify_rate_read(0, 2, 2, deadline));
    EXPECT_EQ(rate_read_result::transition, classify_rate_read(0, 1, 2, deadline));
    EXPECT_EQ(rate_read_result::transition, classify_rate_read(timeout, 1, 1, deadline));
    EXPECT_EQ(rate_read_result::transition, classify_rate_read(timeout, 0, 2, deadline));
    EXPECT_EQ(rate_read_result::failed, classify_rate_read(timeout, 2, 2, deadline));
    EXPECT_EQ(rate_read_result::failed, classify_rate_read(timeout, 1, 1, milliseconds(5)));
    EXPECT_EQ(rate_read_result::failed, classify_rate_read(BLADERF_ERR_IO, 1, 2, deadline));
}

TEST_F(hil, active_rate_changes)
{
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        const size_t receiver = 1 - sender;
        auto *tx              = devices[sender];
        auto *rx              = devices[receiver];
        configure(tx, 2000000);
        ASSERT_FALSE(HasFatalFailure());
        configure(rx, 1000000);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0,
                  bladerf_set_frequency(tx, BLADERF_CHANNEL_TX(0), 1000000000));
        ASSERT_EQ(0,
                  bladerf_set_frequency(rx, BLADERF_CHANNEL_RX(0), 1000000000));
        ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X1,
                                         BLADERF_FORMAT_SC16_Q11, 512, 4096, 32,
                                         1000));
        start_tx(sender, -1);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
        std::atomic<bool> done{ false };
        std::atomic<int> status{ 0 };
        constexpr std::array<unsigned, 6> rates{
            1000000, 10000000, 2000000, 40000000, 6000000, 60000000
        };
        std::atomic<unsigned> rate_epoch{ 0 };
        std::array<std::atomic<size_t>, rates.size() + 1> stable_reads;
        for (auto &count : stable_reads) {
            std::atomic_init(&count, size_t{0});
        }
        std::atomic<size_t> reads{ 0 }, transition_timeouts{ 0 };
        std::array<int16_t, 8192> samples{};
        std::thread reader([&] {
            while (!done) {
                const unsigned before = rate_epoch;
                const auto start = std::chrono::steady_clock::now();
                const int result =
                    bladerf_sync_rx(rx, samples.data(), 4096, nullptr,
                                    rate_read_timeout.count());
                const auto elapsed = std::chrono::steady_clock::now() - start;
                const unsigned after = rate_epoch;
                if (result == 0) {
                    ++reads;
                }
                switch (classify_rate_read(result, before, after, elapsed)) {
                    case rate_read_result::progress:
                        ++stable_reads[after / 2];
                        break;
                    case rate_read_result::transition:
                        if (result == BLADERF_ERR_TIMEOUT) {
                            ++transition_timeouts;
                        }
                        break;
                    case rate_read_result::failed:
                        status = result;
                        return;
                }
            }
        });
        for (unsigned rate : rates) {
            bladerf_sample_rate actual = 0;
            const auto update = std::chrono::steady_clock::now();
            ++rate_epoch;
            EXPECT_EQ(0, bladerf_set_sample_rate(rx, BLADERF_CHANNEL_RX(0),
                                                 rate, &actual));
            const auto window = ++rate_epoch / 2;
            EXPECT_LT(std::chrono::steady_clock::now() - update,
                      std::chrono::seconds(6)) << "rate=" << rate;
            EXPECT_EQ(rate, actual);
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (stable_reads[window] < 512 && status == 0 &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            EXPECT_GE(stable_reads[window].load(), 512u) << "rate=" << rate;
            if (status != 0 || stable_reads[window] < 512) {
                break;
            }
        }
        done = true;
        reader.join();
        EXPECT_EQ(0, status.load()) << bladerf_strerror(status);
        RecordProperty("reads_" + std::to_string(receiver),
                       std::to_string(reads.load()));
        RecordProperty("transition_timeouts_" + std::to_string(receiver),
                       std::to_string(transition_timeouts.load()));
        const auto before = std::chrono::steady_clock::now();
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), false));
        EXPECT_LT(std::chrono::steady_clock::now() - before,
                  std::chrono::seconds(6));
        ASSERT_EQ(0, bladerf_set_sample_rate(rx, BLADERF_CHANNEL_RX(0), 2000000,
                                             nullptr));
        ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                                         BLADERF_FORMAT_SC16_Q11, 64, 8192, 8,
                                         3000));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
        std::vector<int16_t> recovered;
        for (unsigned settle = 0; settle < 8; ++settle) {
            recovered = capture(receiver);
            ASSERT_FALSE(recovered.empty());
        }
        EXPECT_GT(power(recovered, 0), -60);
        EXPECT_GT(power(recovered, 1), -60);
        stop_tx();
    }
}

#ifdef BLADERF_CLI_TEST_COMMANDS
TEST_F(hil, finite_cli_tx) {
    constexpr unsigned rate = 7680000, expected = 92160;
    constexpr auto capture_duration = std::chrono::seconds(15);
    std::filesystem::create_directories(capture_dir);
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        const size_t receiver = 1 - sender;
        for (unsigned bits : {16u, 8u}) {
            const std::string suffix = std::to_string(sender) + "_" +
                                       std::to_string(bits);
            SCOPED_TRACE(suffix);
            auto *rx = devices[receiver];
            configure(rx, rate);
            ASSERT_FALSE(HasFatalFailure());
            ASSERT_EQ(0, bladerf_set_gain(rx, BLADERF_CHANNEL_RX(0), rx_gain));
            ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X1,
                         BLADERF_FORMAT_SC16_Q11_META, 64, 32768, 16, 3000));
            rx_formats[receiver] = BLADERF_FORMAT_SC16_Q11_META;
            ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
            const std::string filename = capture_dir + "/finite-" + suffix;
            std::ofstream waveform(filename, std::ios::binary);
            const int16_t tone[] = {2047, 0, 0, 2047, -2047, 0, 0, -2047};
            const int8_t raw[] = {127, 0, 0, 127, -127, 0, 0, -127};
            for (unsigned sample = 0; sample < expected; sample += 4) {
                if (bits == 8) {
                    waveform.write(reinterpret_cast<const char *>(raw),
                                   sizeof(raw));
                } else {
                    waveform.write(reinterpret_cast<const char *>(tone),
                                   sizeof(tone));
                }
            }
            waveform.close();
            ASSERT_TRUE(waveform.good());
            std::vector<int16_t> samples(8192 * 2), recording;
            recording.reserve(2 * (rate * capture_duration.count() + 64 * 32768));
            bladerf_metadata meta{};
            meta.flags = BLADERF_META_FLAG_RX_NOW;
            ASSERT_EQ(0, bladerf_sync_rx(rx, samples.data(), 8192, &meta, 3000));
            bladerf_close(devices[sender]);
            devices[sender] = nullptr;
            const std::string command = "timeout --kill-after=5 20 \""
                BLADERF_CLI_TEST_COMMANDS
                "\" -d '*:serial=" + serials[sender] +
                "' -e 'set tuning_mode host; set bitmode " +
                std::to_string(bits) +
                "; set samplerate tx 7680000; set frequency tx 915000000; "
                "set bandwidth tx 7680000; set gain tx1 30; "
                "tx config file=\"" + filename +
                "\" format=bin repeat=1 channel=1; tx start; tx wait; quit' "
                ">\"" + filename + ".log\" 2>&1";
            std::atomic<bool> finished{false};
            int cli_status = -1;
            std::thread writer([&] {
                cli_status = std::system(command.c_str());
                finished = true;
            });
            unsigned trailing = 0;
            int result = 0;
            const auto deadline = std::chrono::steady_clock::now() +
                                  capture_duration;
            while (result == 0 && trailing < 64 * 32768 &&
                   std::chrono::steady_clock::now() < deadline) {
                result = bladerf_sync_rx(rx, samples.data(), 8192, &meta, 3000);
                EXPECT_EQ(0, result);
                EXPECT_EQ(8192u, meta.actual_count);
                EXPECT_EQ(0u, meta.status & BLADERF_META_STATUS_OVERRUN);
                recording.insert(recording.end(), samples.begin(), samples.end());
                if (finished) {
                    trailing += 8192;
                }
            }
            writer.join();
            EXPECT_EQ(0, cli_status) << filename << ".log";
            ASSERT_EQ(0, bladerf_open(&devices[sender],
                         ("*:serial=" + serials[sender]).c_str()));
            ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), false));
            EXPECT_GE(trailing, 64u * 32768u);
            uint64_t peak = 0;
            for (size_t i = 0; i < recording.size(); i += 2) {
                const int64_t real = recording[i], imag = recording[i + 1];
                peak = std::max(peak, uint64_t(real * real + imag * imag));
            }
            unsigned emitting = 0;
            for (size_t i = 0; i < recording.size(); i += 2) {
                const int64_t real = recording[i], imag = recording[i + 1];
                if (uint64_t(real * real + imag * imag) > peak / 4) {
                    ++emitting;
                }
            }
            EXPECT_GT(peak, 4096u);
            EXPECT_GE(emitting, expected * .98);
            EXPECT_LE(emitting, expected * 1.02);
            RecordProperty("emitting_" + suffix, emitting);
            RecordProperty("peak_" + suffix, std::to_string(peak));
            std::ofstream captured(filename + ".sc16", std::ios::binary);
            captured.write(reinterpret_cast<const char *>(recording.data()),
                           recording.size() * sizeof(recording[0]));
            EXPECT_TRUE(captured.good());
        }
    }
}

TEST_F(hil, active_rate_cli) {
    for (size_t index = 0; index < devices.size(); ++index) {
        bladerf_tuning_mode mode;
        ASSERT_EQ(0, bladerf_get_tuning_mode(devices[index], &mode));
        std::string tuning = "host";
        if (mode == BLADERF_TUNING_MODE_FPGA) {
            tuning = "fpga";
        }
        bladerf_close(devices[index]);
        devices[index] = nullptr;
        const std::string command = "BLADERF_DEFAULT_TUNING_MODE=" + tuning +
            " \"" BLADERF_CLI_TEST_COMMANDS "\" -d '*:serial=" +
            serials[index] +
            "' -e 'set frequency rx 1G; set samplerate rx 1M; "
            "rx config file=/dev/null format=bin n=100M; rx start; "
            "rx wait 100ms; set samplerate rx 10M; rx wait 100ms; "
            "set samplerate rx 2M; rx wait 100ms; set samplerate rx 40M; "
            "rx wait 100ms; set samplerate rx 6M; rx wait 100ms; "
            "set samplerate rx 60M; rx stop; rx wait' 2>&1";
        FILE *output = popen(command.c_str(), "r");
        std::string text;
        int status = -1;
        if (output != nullptr) {
            char line[1024];
            while (fgets(line, sizeof(line), output) != nullptr) {
                text += line;
            }
            status = pclose(output);
        }
        ASSERT_EQ(0, bladerf_open(&devices[index],
                                 ("*:serial=" + serials[index]).c_str()));
        EXPECT_EQ(0, status) << text;
        EXPECT_EQ(std::string::npos, text.find("[ERROR")) << text;
        EXPECT_EQ(std::string::npos, text.find("Error:")) << text;
    }
}
#endif

TEST_F(hil, x2_flush_timestamps) {
    std::array<int16_t, 128> zeros{};
    for (auto *device : devices) {
        ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_TX_X2,
                     BLADERF_FORMAT_SC16_Q11_META, 16, 8192, 8, 3000));
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(1), true));
        bladerf_metadata meta{};
        ASSERT_EQ(0, bladerf_get_timestamp(device, BLADERF_TX, &meta.timestamp));
        meta.timestamp += 1000000;
        meta.flags = BLADERF_META_FLAG_TX_BURST_START |
                     BLADERF_META_FLAG_TX_BURST_END;
        ASSERT_EQ(0, bladerf_sync_tx(device, zeros.data(), 64, &meta, 3000));
        meta.timestamp += 6000;
        EXPECT_EQ(0, bladerf_sync_tx(device, zeros.data(), 64, &meta, 3000));
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(0), false));
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_TX(1), false));
    }
}

TEST_F(hil, direction_isolation) {
    for (size_t sender = 0; sender < devices.size(); ++sender) {
        const size_t receiver = 1 - sender;
        auto *rx = devices[receiver];
        configure(devices[sender], 2000000);
        ASSERT_FALSE(HasFatalFailure());
        configure(rx, 2000000);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_RX_X2,
                     BLADERF_FORMAT_SC16_Q11_META, 32, 8192, 8, 3000));
        start_tx(sender, -1);
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_RX(1), true));
        bladerf_metadata meta{};
        meta.flags = BLADERF_META_FLAG_RX_NOW;
        ASSERT_FALSE(capture(receiver, 32768, &meta).empty());
        ASSERT_EQ(0, bladerf_sync_config(rx, BLADERF_TX_X1,
                     BLADERF_FORMAT_SC16_Q11_META, 16, 8192, 8, 3000));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_TX(0), true));
        ASSERT_EQ(0, bladerf_enable_module(rx, BLADERF_CHANNEL_TX(0), false));
        for (unsigned block = 0; block < 8; ++block) {
            meta = {};
            meta.flags = BLADERF_META_FLAG_RX_NOW;
            const auto samples = capture(receiver, 32768, &meta);
            ASSERT_FALSE(samples.empty());
            EXPECT_GT(power(samples, 0), -60);
            EXPECT_GT(power(samples, 1), -60);
        }
        stop_tx();
    }
}

TEST_F(hil, unlimited_rx_transfer)
{
    std::array<int16_t, 8192> samples{};
    for (auto *device : devices) {
        for (unsigned timeout : { 0u, 4999u, 5000u, 7000u }) {
            SCOPED_TRACE(::testing::Message() << "stream timeout=" << timeout);
            ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X1,
                                             BLADERF_FORMAT_SC16_Q11,
                                             16, 4096, 8, timeout));
            const unsigned wait_ms = timeout == 0 ? 6200 : 2000;
            const auto start = std::chrono::steady_clock::now();
            EXPECT_EQ(BLADERF_ERR_TIMEOUT,
                      bladerf_sync_rx(device, samples.data(), 4096, nullptr, wait_ms));
            const auto elapsed = std::chrono::steady_clock::now() - start;
            EXPECT_GE(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(),
                      wait_ms - 200);
        }
        ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X1, BLADERF_FORMAT_SC16_Q11,
                                         16, 4096, 8, 1000));
        ASSERT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), true));
        EXPECT_EQ(0, bladerf_sync_rx(device, samples.data(), 4096, nullptr, 1000));
        EXPECT_EQ(0, bladerf_enable_module(device, BLADERF_CHANNEL_RX(0), false));
    }
}

TEST_F(hil, stream_timeouts)
{
    std::array<int16_t, 8192> samples{};
    for (auto *device : devices) {
        for (unsigned timeout : {0u, 1000u, 7000u}) {
            SCOPED_TRACE("stream_timeout=" + std::to_string(timeout));
            ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X1,
                         BLADERF_FORMAT_SC16_Q11, 16, 4096, 8, timeout));
            unsigned actual;
            ASSERT_EQ(0, bladerf_get_stream_timeout(device, BLADERF_RX,
                                                    &actual));
            EXPECT_EQ(timeout, actual);
            const auto before = std::chrono::steady_clock::now();
            EXPECT_EQ(BLADERF_ERR_TIMEOUT,
                      bladerf_sync_rx(device, samples.data(), 4096,
                                       nullptr, 100));
            EXPECT_LT(std::chrono::steady_clock::now() - before,
                      std::chrono::seconds(1));
            ASSERT_EQ(0, bladerf_sync_config(device, BLADERF_RX_X1,
                         BLADERF_FORMAT_SC16_Q11, 16, 4096, 8, timeout));
            ASSERT_EQ(0, bladerf_enable_module(device,
                         BLADERF_CHANNEL_RX(0), true));
            EXPECT_EQ(0, bladerf_sync_rx(device, samples.data(), 4096,
                                         nullptr, 1000));
            ASSERT_EQ(0, bladerf_enable_module(device,
                         BLADERF_CHANNEL_RX(0), false));
        }
    }
}

static int get_test_board(std::string &board) {
    struct bladerf *dev = nullptr;
    int result = bladerf_open(&dev, nullptr);
    if (result != 0) {
        return result;
    }
    board = bladerf_get_board_name(dev);
    bladerf_close(dev);
    return 0;
}

TEST(TEST_LIBBLADERF, version) {
    status = std::system("./output/libbladeRF_test_version");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, c) {
    status = std::system("./output/libbladeRF_test_c");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, cpp) {
    status = std::system("./output/libbladeRF_test_cpp");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, parse) {
    status = std::system("./output/libbladeRF_test_parse");
    ASSERT_EQ(0, status);
}

#ifdef BLADERF_TEST_BOOTLOADER_HANDOFF
TEST(TEST_LIBBLADERF, updater_versions) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_BOOTLOADER_HANDOFF "\" --versions"));
}

TEST(TEST_LIBBLADERF, bootloader_handoff) {
    FILE *output = popen("\"" BLADERF_TEST_BOOTLOADER_HANDOFF "\" 2>&1", "r");
    ASSERT_NE(nullptr, output);
    char line[512];
    std::string report;
    while (fgets(line, sizeof(line), output)) {
        report += line;
    }
    ASSERT_EQ(0, pclose(output)) << report;
    EXPECT_EQ(std::string::npos, report.find("rerun bladeRF-update -y"));
    EXPECT_NE(std::string::npos, report.find("bladeRF-cli -d"));
    EXPECT_NE(std::string::npos, report.find("--flash-firmware"));
}
#endif

#ifdef BLADERF_TEST_RX_SWITCHOVER
TEST(TEST_LIBBLADERF, rx_switchover) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RX_SWITCHOVER "\""));
}
#endif

TEST(TEST_LIBBLADERF, interleaver) {
    status = std::system("./output/libbladeRF_test_interleaver");
    ASSERT_EQ(0, status);
    ASSERT_EQ(0,
              std::system("./output/libbladeRF_test_interleaver --geometry"));
}

#ifdef BLADERF_TEST_DIGITAL_PATTERNS
TEST(TEST_LIBBLADERF, digital_patterns) {
    std::string command = "\"" BLADERF_TEST_DIGITAL_PATTERNS "\"";
#ifdef BLADERF_TEST_VALGRIND
    command = "\"" BLADERF_TEST_VALGRIND "\" --quiet --leak-check=full "
              "--errors-for-leak-kinds=definite,indirect,possible "
              "--error-exitcode=99 " + command;
#endif
    ASSERT_EQ(0, std::system(command.c_str()));
    ASSERT_EQ(0, std::system((command + " --restore-routing").c_str()));
    ASSERT_EQ(0, std::system((command + " --rfic-start-timeout").c_str()));
}
#endif

#ifdef BLADERF_TEST_GAIN_MODE_FAILURES
TEST(TEST_LIBBLADERF, gain_mode_failures)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_GAIN_MODE_FAILURES "\""));
    for (const char *option : {"--tx-calibration-errors",
                               "--tx-calibration-status", "--gain-errors",
                               "--tracking-errors", "--retune-errors",
                               "--tx-calibration-poll", "--bandwidth-errors",
                               "--spi-disconnect",
                               "--bandwidth-calibration-errors",
                               "--bandwidth-recovery-errors",
                               "--bandwidth-state-errors",
                               "--sample-clock-errors", "--sample-clock-recovery"}) {
        std::string command = "\"" BLADERF_TEST_GAIN_MODE_FAILURES "\" ";
        command += option;
#ifdef BLADERF_TEST_VALGRIND
        command = "\"" BLADERF_TEST_VALGRIND "\" --quiet --leak-check=full "
                  "--errors-for-leak-kinds=definite,indirect "
                  "--error-exitcode=99 " + command;
#endif
        ASSERT_EQ(0, std::system(command.c_str())) << option;
    }
}
#endif

#ifdef BLADERF_TEST_FLASH_FPGA_COMPRESSION
TEST(TEST_LIBBLADERF, flash_fpga_compression)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_FLASH_FPGA_COMPRESSION "\""));
}
#endif

#ifdef BLADERF_TEST_CLOSE
TEST(TEST_LIBBLADERF, quick_update_errors)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --quick-update"));
}

TEST(TEST_LIBBLADERF, close_rate_admission)
{
    ASSERT_EQ(0,
              std::system("\"" BLADERF_TEST_CLOSE "\" --close-rate-admission"));
}

TEST(TEST_LIBBLADERF, usb_flash_pages) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --flash-errors"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --flash-read-range"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --flash-write-range"));
}

TEST(TEST_LIBBLADERF, stream_throughput) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --throughput"));
}

TEST(TEST_LIBBLADERF, sample_format_conflicts) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --format-conflicts"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --async-rx-format"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --sync-rx-format"));
}

TEST(TEST_LIBBLADERF, close_disconnect)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\""));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --tuning-mode"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --tuning-nodev"));
#ifdef BLADERF_TEST_DEVICE_CLEANUP
    ASSERT_EQ(0,
              std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --disconnect"));
#endif
}
#endif

#ifdef BLADERF_TEST_DEVICE_CLEANUP
TEST(TEST_LIBBLADERF, micro_count_queries)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --micro-counts"));
}
TEST(TEST_LIBBLADERF, gain_csv_conversion)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --gain-csv-errors"));
}
TEST(TEST_LIBBLADERF, gain_calibration_path)
{
    ASSERT_EQ(0,
              std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --gain-path"));
}
TEST(TEST_LIBBLADERF, stream_counter_readiness)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --counter-readiness"));
}

TEST(TEST_LIBBLADERF, device_cleanup) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\""));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --async-init"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --reload-recovery"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --reset"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --allocation"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --calibration"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --calibration-errors"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --calibration-bounds"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP "\" --bootloader"));
#ifdef BLADERF_TEST_USB_CLEANUP
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --usb-stream-owner"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --bootloader-interfaces"));
#endif
#ifdef BLADERF_TEST_CLOSE
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --fpga-reload-failure"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --fpga-progress"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CLOSE "\" --control-progress"));
#endif
}
#endif

#ifdef BLADERF_TEST_DEVICE_CLEANUP
TEST(TEST_LIBBLADERF, bandwidth_idempotence)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --bandwidth-idempotence"));
}

TEST(TEST_LIBBLADERF, calibration_route_retry) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --calibration-route-retry"));
}
#endif

#ifdef BLADERF_TEST_TUNING_MODES
#ifdef BLADERF_TEST_DEVICE_CLEANUP
TEST(TEST_LIBBLADERF, stream_timeout_lifetime)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --timeout-lifetime"));
}

TEST(TEST_LIBBLADERF, x2_enable_frequency) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_DEVICE_CLEANUP
                             "\" --x2-enable-frequency"));
}
#endif

TEST(TEST_LIBBLADERF, tx_deferred_reconfiguration)
{
    ASSERT_EQ(0,
              std::system("\"" BLADERF_TEST_TUNING_MODES "\" --tx-deferred"));
}

TEST(TEST_LIBBLADERF, scheduled_tx_retirement)
{
    ASSERT_EQ(0,
              std::system("\"" BLADERF_TEST_TUNING_MODES "\" --tx-scheduled"));
}

TEST(TEST_LIBBLADERF, rx_format_order)
{
    ASSERT_EQ(
        0, std::system("\"" BLADERF_TEST_TUNING_MODES "\" --rx-format-order"));
}

TEST(TEST_LIBBLADERF, tx_format_order)
{
    ASSERT_EQ(
        0, std::system("\"" BLADERF_TEST_TUNING_MODES "\" --tx-format-order"));
}

TEST(TEST_LIBBLADERF, reconfiguration_deadline)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODES
                             "\" --reconfiguration-deadline"));
}

TEST(TEST_LIBBLADERF, waiting_reconfiguration)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODES
                             "\" --waiting-reconfiguration"));
}

TEST(TEST_LIBBLADERF, rejected_sync_config) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODES
                             "\" --rejected-sync-config"));
}

TEST(TEST_LIBBLADERF, reload_stream_config)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODES
                             "\" --reload-stream-config"));
}

TEST(TEST_LIBBLADERF, partial_reload_rfic)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODES
                             "\" --partial-reload-rfic"));
}

TEST(TEST_LIBBLADERF, tuning_capabilities) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODES
                             "\" --configured-tuning-mode"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODES "\" --configured-reload"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_NIOS_TUNING_HOST "\""));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_NIOS_TUNING_BOTH "\""));
}
#endif

#ifdef BLADERF_TEST_NIOS_VCTCXO
TEST(TEST_LIBBLADERF, nios_vctcxo) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_NIOS_VCTCXO "\""));
}
#endif

TEST(TEST_LIBBLADERF, sync_config_retry)
{
    struct bladerf_sync sync = {};
    MUTEX_INIT(&sync.lock);
    sync.admission = &sync.lock;
    const auto idle = sync.config_state;
    sync_config_changing(&sync, true);
    EXPECT_NE(idle, sync.config_state);
    sync_config_changing(&sync, false);
    EXPECT_EQ(idle, sync.config_state);
    EXPECT_EQ(0u, sync.generation);
    MUTEX_DESTROY(&sync.lock);
}

#ifdef BLADERF_TEST_SYNC_INIT
TEST(TEST_LIBBLADERF, sync_init) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_INIT "\""));
}
#endif

#ifdef BLADERF_TEST_SYNC_TS_REMAINING
TEST(TEST_LIBBLADERF, tx_timestamp_padding)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                             "\" --tx-timestamp-padding"));
}
TEST(TEST_LIBBLADERF, tx_sparse_timestamp)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                             "\" --tx-sparse-timestamp"));
}
TEST(TEST_LIBBLADERF, tx_burst_tail)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                             "\" --tx-burst-tail"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                             "\" --tx-burst-budget"));
}
TEST(TEST_LIBBLADERF, sync_timestamp_steps) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING "\""));
}
TEST(TEST_LIBBLADERF, sync_packed) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING "\" --packed"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                              "\" --packet-bounds"));
}
TEST(TEST_LIBBLADERF, packet_empty_transfers) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                             "\" --packet-empty-transfers"));
}
TEST(TEST_LIBBLADERF, sync_disconnect) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                              "\" --buffer-deadline"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                              "\" --worker-deadline"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                              "\" --startup-deadline"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                              "\" --rx-restart"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                              "\" --startup-error"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                              "\" --disconnect"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                              "\" --disconnect-infinite"));
}
TEST(TEST_LIBBLADERF, rx_loss_status) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING "\" --rx-status"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING "\" --rx-seek"));
}
TEST(TEST_LIBBLADERF, rx_reorder_backpressure) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                             "\" --rx-reorder"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING
                             "\" --rx-reorder-partial"));
}
TEST(TEST_LIBBLADERF, rx_hardware_status) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_SYNC_TS_REMAINING "\" --rx-hardware"));
}
#endif

#ifdef BLADERF_TEST_RFIC_PORT
TEST(TEST_LIBBLADERF, rfic_port) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_PORT "\""));
}
#endif

#ifdef BLADERF_TEST_LMS_DC
TEST(TEST_LIBBLADERF, lms_dc) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_LMS_DC "\""));
}
TEST(TEST_LIBBLADERF, dc_calibration) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_LMS_DC "\" --calibration"));
}
#endif

#ifdef BLADERF_TEST_RFIC_QUEUE
TEST(TEST_LIBBLADERF, rfic_queue) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE "\""));
}
TEST(TEST_LIBBLADERF, fpga_calibrated_rx_route)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE
                             "\" --calibrated-rx-route"));
}
TEST(TEST_LIBBLADERF, rfic_responses) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE "\" --responses"));
}
TEST(TEST_LIBBLADERF, late_nios_reply) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE "\" --late-reply"));
}
TEST(TEST_LIBBLADERF, rx_enable_idempotent) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE "\" --rx-enable"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE "\" --rx-x2-live"));
}
TEST(TEST_LIBBLADERF, mimo_frequency)
{
    ASSERT_EQ(0,
              std::system("\"" BLADERF_TEST_RFIC_QUEUE "\" --mimo-frequency"));
}

TEST(TEST_LIBBLADERF, rx_x2_disable_retry) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE
                             "\" --rx-x2-disable-retry"));
}
TEST(TEST_LIBBLADERF, rx_enable_retry) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE
                              "\" --rx-enable-retry"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE
                              "\" --rx-enable-frontend-retry"));
}
TEST(TEST_LIBBLADERF, rx_enable_latency) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RFIC_QUEUE
                              "\" --rx-startup-latency"));
}
#endif

#ifdef BLADERF_TEST_QUICK_READBACK
TEST(TEST_LIBBLADERF, quick_readback) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_QUICK_READBACK "\""));
}
#endif

#ifdef BLADERF_TEST_STREAM_EVENTS
TEST(TEST_LIBBLADERF, async_submit_restart)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                             "\" --submit-restart"));
}

TEST(TEST_LIBBLADERF, async_submission) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --submit-stop"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --submit-idle"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --submit-multiple"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --submit-before-stop"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --sync-startup"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --sync-submit-deadline"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --sync-terminal-errors"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --event-recovery"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --event-wait-timeout"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --submit-retry"));
}
TEST(TEST_LIBBLADERF, primed_rx_teardown)
{
    ASSERT_EQ(
        0, std::system("\"" BLADERF_TEST_STREAM_EVENTS "\" --primed-teardown"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS "\" --slow-reap"));
}

TEST(TEST_LIBBLADERF, stream_events) {
    const std::string command = "\"" BLADERF_TEST_STREAM_EVENTS "\" ";
    for (const char *option : {"", "--init-transfer-failures", "--init-capabilities",
                               "--submit-deadline", "--submit-start-deadline",
                               "--tx-completion-race",
                               "--submit-cancel-race"}) {
        SCOPED_TRACE(option);
        ASSERT_EQ(0, std::system((command + option).c_str()));
    }
    for (const char *option : {"--init-host-allocations",
                               "--sync-submit-recovery"}) {
        std::string allocations = command + option;
#ifdef BLADERF_TEST_VALGRIND
        allocations = "\"" BLADERF_TEST_VALGRIND "\" --quiet --leak-check=full "
                      "--errors-for-leak-kinds=definite,indirect "
                      "--error-exitcode=99 " + allocations;
#endif
        ASSERT_EQ(0, std::system(allocations.c_str()));
    }
    ASSERT_EQ(0, std::system((command + "--init-resource-failures").c_str()));
    ASSERT_EQ(0, std::system((command + "--event-failures").c_str()));
}
TEST(TEST_LIBBLADERF, stream_disconnect) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --disconnect"));
}
TEST(TEST_LIBBLADERF, rx_startup_order) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-restart-order"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-startup"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-startup-handoff"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-startup-sync"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-startup-progress"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-startup-progress-release"));
}
TEST(TEST_LIBBLADERF, rx_cancel_timeout)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                             "\" --rx-cancel-timeout"));
}

TEST(TEST_LIBBLADERF, duplex_rx_stop) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-duplex-stop"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-startup-retry"));
}
TEST(TEST_LIBBLADERF, rx_startup_error) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-startup-error"));
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --rx-startup-pending-errors"));
}
TEST(TEST_LIBBLADERF, tx_reconfigure_drain) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_STREAM_EVENTS
                              "\" --tx-reconfigure"));
}
#endif

#ifdef BLADERF_TEST_COMPONENTS
#ifdef BLADERF_TEST_OVERSAMPLE
TEST(TEST_LIBBLADERF, oversample_options) {
    ASSERT_EQ(0, std::system("sh \"" BLADERF_TEST_COMPONENTS
                             "\" oversample_options \"" BLADERF_TEST_OVERSAMPLE "\""));
}
#endif
#ifdef __ELF__
TEST(TEST_LIBBLADERF, calibration_math_link) {
    ASSERT_EQ(0, std::system("sh \"" BLADERF_TEST_COMPONENTS "\" library_math"));
}
#endif
TEST(TEST_LIBBLADERF, optional_tuning_fixture) {
    ASSERT_EQ(0, std::system("BLADERF_TEST_GTEST=\"" BLADERF_TEST_GTEST_SOURCE
                            "\" sh \"" BLADERF_TEST_COMPONENTS "\" library_no_tuning"));
}
TEST(TEST_LIBBLADERF, timing_reports) {
    ASSERT_EQ(0, std::system("sh \"" BLADERF_TEST_COMPONENTS "\" timing"));
}
TEST(TEST_LIBBLADERF, patch_pipelines) {
    ASSERT_EQ(0, std::system("sh \"" BLADERF_TEST_COMPONENTS "\" patches"));
}
#ifdef BLADERF_TEST_OCTAVE
TEST(TEST_LIBBLADERF, matlab_bindings)
{
    std::ostringstream cmd;
    cmd << "sh \"" BLADERF_TEST_COMPONENTS "\" matlab_bindings \""
           BLADERF_TEST_OCTAVE "\" "
        << BLADERF_FORMAT_SC16_Q11 << " " << BLADERF_FORMAT_SC16_Q11_PACKED
        << " " << BLADERF_FORMAT_SC16_Q11_META << " " << BLADERF_FORMAT_PACKET_META
        << " " << BLADERF_FORMAT_SC8_Q7 << " " << BLADERF_FORMAT_SC8_Q7_META;
    ASSERT_EQ(0, std::system(cmd.str().c_str()));
}
#endif
TEST(TEST_LIBBLADERF, matlab_quick_tune)
{
    ASSERT_EQ(
        0, std::system("sh \"" BLADERF_TEST_COMPONENTS "\" matlab_quick_tune"));
}
TEST(TEST_LIBBLADERF, windows_gain) {
    ASSERT_EQ(0, std::system("sh \"" BLADERF_TEST_COMPONENTS "\" windows_gain"));
}
TEST(TEST_LIBBLADERF, windows_usb) {
    ASSERT_EQ(0, std::system("sh \"" BLADERF_TEST_COMPONENTS "\" windows_usb"));
}
#ifdef BLADERF_TEST_MINGW_CC
TEST(TEST_LIBBLADERF, windows_imports) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CMAKE "\" -E env "
        "\"BLADERF_TEST_MINGW_CC=" BLADERF_TEST_MINGW_CC "\" "
        "\"BLADERF_TEST_MINGW_NM=" BLADERF_TEST_MINGW_NM "\" "
        "sh \"" BLADERF_TEST_COMPONENTS "\" windows_imports"));
}
TEST(TEST_LIBBLADERF, windows_headers) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CMAKE "\" -E env "
        "\"BLADERF_TEST_MINGW_CC=" BLADERF_TEST_MINGW_CC "\" "
        "\"BLADERF_TEST_AD936X_DIR=" BLADERF_TEST_AD936X_DIR "\" "
        "sh \"" BLADERF_TEST_COMPONENTS "\" windows_headers"));
}
#endif
#endif

#ifdef BLADERF_TEST_TUNING_MODE
TEST(TEST_LIBBLADERF, tx_gain_without_frequency)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                             "\" --tx-gain-without-frequency"));
}
TEST(TEST_LIBBLADERF, tuning_mode) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE "\""));
}
TEST(TEST_LIBBLADERF, oversample_timing) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                            "\" --oversample-timing"));
}

TEST(TEST_LIBBLADERF, oversample_rx_bandwidth) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                            "\" --oversample-bandwidth"));
}

TEST(TEST_LIBBLADERF, stream_admission) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                              "\" --stream-admission"));
}

TEST(TEST_LIBBLADERF, rate_admission_deadline)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                             "\" --rate-admission-deadline"));
}

TEST(TEST_LIBBLADERF, armed_rate_idempotence) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                             "\" --armed-stable-rate"));
    ASSERT_EQ(0,
              std::system("\"" BLADERF_TEST_TUNING_MODE "\" --armed-controls"));
}

TEST(TEST_LIBBLADERF, rate_idempotence) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                              "\" --rate-idempotent"));
}

TEST(TEST_LIBBLADERF, spi_read_errors)
{
    ASSERT_EQ(
        0, std::system("\"" BLADERF_TEST_TUNING_MODE "\" --spi-read-errors"));
}

TEST(TEST_LIBBLADERF, rx_dc_fields) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                              "\" --rx-dc-fields"));
}

TEST(TEST_LIBBLADERF, fir_rate_readback)
{
    ASSERT_EQ(
        0, std::system("\"" BLADERF_TEST_TUNING_MODE "\" --fir-rate-readback"));
}

TEST(TEST_LIBBLADERF, sample_rate_limits) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                              "\" --sample-rate-limits"));
}

TEST(TEST_LIBBLADERF, rational_ranges) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE
                              "\" --rational-ranges"));
}

TEST(TEST_LIBBLADERF, loopback_modes) {
#ifdef BLADERF_TEST_VALGRIND
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_VALGRIND "\" --tool=helgrind "
                            "--error-exitcode=99 \"" BLADERF_TEST_TUNING_MODE
                            "\" --loopbacks"));
#else
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_TUNING_MODE "\" --loopbacks"));
#endif
}
#endif

#ifdef BLADERF_TEST_PYTHON
TEST(TEST_LIBBLADERF, python_formats) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CMAKE "\" -E env "
        "\"PYTHONPATH=" BLADERF_TEST_BINDINGS "\" "
        "\"BLADERF_LIBRARY=" BLADERF_TEST_LIBRARY "\" "
        "\"LD_LIBRARY_PATH=" BLADERF_TEST_LIBRARY_DIR "\" "
        "\"DYLD_LIBRARY_PATH=" BLADERF_TEST_LIBRARY_DIR "\" "
        "\"" BLADERF_TEST_PYTHON "\" -B -m unittest discover -s "
        "\"" BLADERF_TEST_BINDINGS "/tests\" -p 'test_[!h]*.py' -v"));
}
#endif

#ifdef BLADERF_TEST_THREAD_LAUNCH
TEST(TEST_LIBBLADERF, thread_launch) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_THREAD_LAUNCH "\""));
}
#endif

#ifdef BLADERF_TEST_CONFIG_LOCK
TEST(TEST_LIBBLADERF, configuration_ranges) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CONFIG_LOCK "\""));
#ifdef BLADERF_TEST_FREQUENCY_RANGE
#ifdef BLADERF_TEST_VALGRIND
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_VALGRIND "\" --tool=helgrind "
                            "--error-exitcode=99 \"" BLADERF_TEST_FREQUENCY_RANGE
                            "\""));
#else
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_FREQUENCY_RANGE "\""));
#endif
#endif
}
TEST(TEST_LIBBLADERF, trigger_errors) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CONFIG_LOCK "\" --trigger-errors"));
}

TEST(TEST_LIBBLADERF, feature_assignments) {
#ifdef BLADERF_TEST_VALGRIND
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_VALGRIND "\" --tool=helgrind "
                            "--error-exitcode=99 \"" BLADERF_TEST_CONFIG_LOCK
                            "\" --features"));
#else
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CONFIG_LOCK "\" --features"));
#endif
}
#endif

TEST(TEST_LIBBLADERF, open) {
    status = std::system("./output/libbladeRF_test_open");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, frequency_hop) {
    status = std::system("./output/libbladeRF_test_freq_hop -i 200");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, peripheral_timing) {
    status = std::system("./output/libbladeRF_test_peripheral_timing");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, repeated_stream) {
    status = std::system("./output/libbladeRF_test_repeated_stream --tx -r 10");
    ASSERT_EQ(0, status);
    status = std::system("./output/libbladeRF_test_repeated_stream --rx -r 10");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, quick_retune) {
    status = std::system("./output/libbladeRF_test_quick_retune -i 100");
    ASSERT_EQ(0, status);
    std::string board;
    ASSERT_EQ(0, get_test_board(board));
    if (board == "bladerf2") {
        status = std::system("./output/libbladeRF_test_quick_retune -i 1 -u");
        ASSERT_EQ(0, status);
    }
}

TEST(TEST_LIBBLADERF, tune_timing) {
    status = std::system("./output/libbladeRF_test_tune_timing -i 200");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, rx_discont) {
    std::string board;
    ASSERT_EQ(0, get_test_board(board));
    status = std::system("./output/libbladeRF_test_rx_discont -b 16 -i 1000");
    ASSERT_EQ(0, status);
    if (board != "bladerf1") {
        status = std::system("./output/libbladeRF_test_rx_discont -b 8 -i 1000");
        ASSERT_EQ(0, status);
    }
}

#ifdef BLADERF_TEST_CYAPI_SHUTDOWN
TEST(TEST_LIBBLADERF, cyapi_sync_tx_start)
{
    ASSERT_EQ(0,
              std::system("\"" BLADERF_TEST_CYAPI_SHUTDOWN "\" --sync-start"));
}

TEST(TEST_LIBBLADERF, cyapi_shutdown)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_CYAPI_SHUTDOWN "\""));
}
TEST(TEST_LIBBLADERF, cyapi_stream_init_cleanup)
{
    ASSERT_EQ(
        0, std::system("\"" BLADERF_TEST_CYAPI_SHUTDOWN "\" --init-ownership"));
}
#endif

#ifdef BLADERF_TEST_LOOPBACK_ERRORS
TEST(TEST_LIBBLADERF, digital_loopback_worker_errors) {
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_LOOPBACK_ERRORS "\""));
}
#endif

TEST(TEST_LIBBLADERF, unused_sync) {
    status = std::system("./output/libbladeRF_test_unused_sync");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, enable_module) {
    status = std::system("./output/libbladeRF_test_ctrl -t enable_module");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, loopback) {
    status = std::system("./output/libbladeRF_test_ctrl -t loopback");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, rx_mux) {
    status = std::system("./output/libbladeRF_test_ctrl -t rx_mux");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, gain) {
    status = std::system("./output/libbladeRF_test_ctrl -t gain");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, bandwidth) {
    status = std::system("./output/libbladeRF_test_ctrl -t bandwidth --fast");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, frequency) {
    status = std::system("./output/libbladeRF_test_ctrl -t frequency --fast");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, samplerate) {
    status = std::system("./output/libbladeRF_test_ctrl -t samplerate --fast");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, DISABLED_threads) {
    status = std::system("./output/libbladeRF_test_ctrl -t threads --fast");
    ASSERT_EQ(0, status);
}

TEST(TEST_XB200, DISABLED_xb200) {
    status = std::system("./output/libbladeRF_test_ctrl --xb200 -t xb200");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, tx_onoff_nowsched) {
    status = std::system("./output/libbladeRF_test_timestamps -t tx_onoff_nowsched");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, print) {
    status = std::system("./output/libbladeRF_test_timestamps -t print -f");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, rx_gaps) {
    status = std::system("./output/libbladeRF_test_timestamps -t rx_gaps -f");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, rx_scheduled) {
    status = std::system("./output/libbladeRF_test_timestamps -t rx_scheduled -f");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, digital_loopback) {
    std::string board;
    ASSERT_EQ(0, get_test_board(board));
    std::string command;
    std::string sample_formats[] = {"8", "16"};
    std::string loopback_modes[] = {"fw", "fpga", "rfic"};

    int num_formats = sizeof(sample_formats) / sizeof(sample_formats[0]);
    int num_loopback_modes = sizeof(loopback_modes) / sizeof(loopback_modes[0]);

    for (int i = 0; i < num_formats; i++) {
        for (int j = 0; j < num_loopback_modes; j++) {
            if (board == "bladerf1" &&
                (sample_formats[i] == "8" || loopback_modes[j] == "rfic")) {
                continue;
            }
            command = "./output/libbladeRF_test_digital_loopback -c 20000000";
            command += " -b " + sample_formats[i];
            command += " -l " + loopback_modes[j];

            std::cout << command << std::endl;
            status = std::system(command.c_str());
            ASSERT_EQ(0, status);
        }
    }
}

TEST(TEST_LIBBLADERF, async) {
    status = std::system("./output/libbladeRF_test_async tx 2048 16");
    ASSERT_EQ(0, status);
    status = std::system("./output/libbladeRF_test_async rx 2048 16");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, sync) {
    status = std::system("./output/libbladeRF_test_sync --verbosity debug -o temp.bin -c 5000");
    ASSERT_EQ(0, status);
    status = std::system("./output/libbladeRF_test_sync --verbosity debug -i temp.bin -c 5000");
    ASSERT_EQ(0, status);
    status = std::system("rm temp.bin");
    if (status != 0) {
        printf("Failed to remove temp.bin");
    }
}

TEST(TEST_LIBBLADERF, rx_meta) {
    std::string board;
    ASSERT_EQ(0, get_test_board(board));
    std::string command;
    std::string sample_formats[] = {"8", "16"};
    std::string mimo_enable[] = {"", "-m"};

    int num_formats = sizeof(sample_formats) / sizeof(sample_formats[0]);
    int num_mimo_states = sizeof(mimo_enable) / sizeof(mimo_enable[0]);

    for (int i = 0; i < num_formats; i++) {
        for (int j = 0; j < num_mimo_states; j++) {
            if (board == "bladerf1" &&
                (sample_formats[i] == "8" || mimo_enable[j] == "-m")) {
                continue;
            }
            command = "./output/libbladeRF_test_rx_meta";
            command += " -b " + sample_formats[i];
            command += " " + mimo_enable[j];
            std::cout << command << std::endl;
            status = std::system(command.c_str());
            ASSERT_EQ(0, status);
        }
    }
}

#ifdef BLADERF_TEST_RETUNE_STARTUP
TEST(TEST_LIBBLADERF, scheduled_retune_startup)
{
    ASSERT_EQ(0, std::system("\"" BLADERF_TEST_RETUNE_STARTUP "\""));
}
#endif

TEST(TEST_LIBBLADERF, scheduled_retune) {
    std::string command;
    std::string direction[] = {"tx", "rx"};
    std::string speed[] = {"quick"};

    int num_formats = sizeof(direction) / sizeof(direction[0]);
    int num_mimo_states = sizeof(speed) / sizeof(speed[0]);

    for (int i = 0; i < num_formats; i++) {
        for (int j = 0; j < num_mimo_states; j++) {
            command = "./output/libbladeRF_test_scheduled_retune ";
            command += direction[i] + " ";
            command += "hop.csv ";
            command += speed[j];
            std::cout << command << std::endl;
            status = std::system(command.c_str());
            ASSERT_EQ(0, status);
        }
    }
}

TEST(TEST_LIBBLADERF, gain_calibration_endpoints)
{
    struct GainState {
        bladerf_frequency frequency;
        int gain;
    } state{};
    board_fns board{};
    board.set_frequency = [](bladerf *dev, bladerf_channel,
                             bladerf_frequency f) {
        static_cast<GainState *>(dev->board_data)->frequency = f;
        return 0;
    };
    board.get_frequency = [](bladerf *dev, bladerf_channel,
                             bladerf_frequency *f) {
        *f = static_cast<GainState *>(dev->board_data)->frequency;
        return 0;
    };
    board.set_gain = [](bladerf *dev, bladerf_channel, int gain) {
        static_cast<GainState *>(dev->board_data)->gain = gain;
        return 0;
    };
    bladerf dev{};
    dev.board      = &board;
    dev.board_data = &state;
    MUTEX_INIT(&dev.lock);
    const auto ch                    = BLADERF_CHANNEL_TX(0);
    bladerf_gain_cal_entry entries[] = { { 100, 2 }, { 200, 8 } };
    auto &table                      = dev.gain_tbls[ch];
    table.entries                    = entries;
    table.enabled                    = true;
    table.n_entries                  = 2;
    table.gain_target                = 30;

    const struct {
        bladerf_frequency frequency;
        int correction;
    } cases[] = { { 99, 2 }, { 100, 2 }, { 150, 5 }, { 200, 8 }, { 201, 8 } };
    for (const auto &test : cases) {
        SCOPED_TRACE(test.frequency);
        EXPECT_EQ(0, bladerf_set_frequency(&dev, ch, test.frequency));
        EXPECT_EQ(table.gain_target - test.correction, state.gain);
        EXPECT_EQ(0, bladerf_set_gain(&dev, ch, table.gain_target + 1));
        EXPECT_EQ(table.gain_target - test.correction, state.gain);
    }
    table.n_entries = 1;
    EXPECT_EQ(0, bladerf_set_gain(&dev, ch, 30));
    EXPECT_EQ(28, state.gain);
    table.n_entries = 0;
    EXPECT_EQ(BLADERF_ERR_UNEXPECTED, bladerf_set_gain(&dev, ch, 30));
    MUTEX_DESTROY(&dev.lock);
}

TEST(TEST_LIBBLADERF, shared_lo_gain_calibration)
{
    struct GainState {
        int tune_status;
        std::array<int, 4> gain, write_status;
    } state{};
    board_fns board{};
    board.set_frequency = [](bladerf *dev, bladerf_channel, bladerf_frequency) {
        return static_cast<GainState *>(dev->board_data)->tune_status;
    };
    board.set_gain = [](bladerf *dev, bladerf_channel ch, int gain) {
        auto &state    = *static_cast<GainState *>(dev->board_data);
        state.gain[ch] = gain;
        return state.write_status[ch];
    };
    bladerf dev{};
    dev.board      = &board;
    dev.board_data = &state;
    MUTEX_INIT(&dev.lock);
    bladerf_gain_cal_entry entries[4][2];
    for (int ch = 0; ch < 4; ++ch) {
        entries[ch][0]    = { 2400000000ULL, double(ch) };
        entries[ch][1]    = { 2450000000ULL, double(4 + ch) };
        auto &table       = dev.gain_tbls[ch];
        table.entries     = entries[ch];
        table.n_entries   = 2;
        table.gain_target = 20 + 3 * ch;
        table.enabled     = true;
    }

    for (int source = 0; source < 4; ++source) {
        for (bool addressed_enabled : { false, true }) {
            dev.gain_tbls[source].enabled = addressed_enabled;
            state.gain.fill(-1);
            EXPECT_EQ(0, bladerf_set_frequency(&dev, source, 2450000000ULL));
            for (int ch = 0; ch < 4; ++ch) {
                const bool shares_lo =
                    BLADERF_CHANNEL_IS_TX(ch) == BLADERF_CHANNEL_IS_TX(source);
                int expected = -1;
                if (shares_lo && dev.gain_tbls[ch].enabled) {
                    expected = dev.gain_tbls[ch].gain_target - (4 + ch);
                }
                EXPECT_EQ(expected, state.gain[ch])
                    << "retuned " << source << ", channel " << ch;
            }
        }
    }

    state.gain.fill(-1);
    state.tune_status = BLADERF_ERR_TIMEOUT;
    EXPECT_EQ(
        BLADERF_ERR_TIMEOUT,
        bladerf_set_frequency(&dev, BLADERF_CHANNEL_RX(0), 2400000000ULL));
    EXPECT_EQ((std::array<int, 4>{ -1, -1, -1, -1 }), state.gain);

    state.tune_status                         = 0;
    state.write_status[BLADERF_CHANNEL_RX(0)] = BLADERF_ERR_IO;
    EXPECT_EQ(BLADERF_ERR_IO, bladerf_set_frequency(&dev, BLADERF_CHANNEL_RX(1),
                                                    2400000000ULL));
    EXPECT_EQ(24, state.gain[BLADERF_CHANNEL_RX(1)]);
    state.write_status[BLADERF_CHANNEL_RX(0)] = 0;
    EXPECT_EQ(
        0, bladerf_set_frequency(&dev, BLADERF_CHANNEL_RX(1), 2400000000ULL));
    EXPECT_EQ(20, state.gain[BLADERF_CHANNEL_RX(0)]);
    MUTEX_DESTROY(&dev.lock);
}

TEST(TEST_LIBBLADERF, gain_target_mode_error)
{
    bladerf dev{};
    board_fns board{};
    int mode_status = BLADERF_ERR_TIMEOUT;
    dev.board = &board;
    dev.board_data = &mode_status;
    board.get_gain_mode = [](bladerf *dev, bladerf_channel, bladerf_gain_mode *mode) {
        *mode = BLADERF_GAIN_MGC;
        return *static_cast<int *>(dev->board_data);
    };
    const auto ch = BLADERF_CHANNEL_RX(1);
    dev.gain_tbls[ch].state = bladerf_gain_cal_tbl::BLADERF_GAIN_CAL_LOADED;
    dev.gain_tbls[ch].gain_target = 17;
    MUTEX_INIT(&dev.lock);
    int target = -1;
    EXPECT_EQ(BLADERF_ERR_TIMEOUT, bladerf_get_gain_target(&dev, ch, &target));
    EXPECT_EQ(-1, target);
    mode_status = 0;
    EXPECT_EQ(0, bladerf_get_gain_target(&dev, ch, &target));
    EXPECT_EQ(17, target);
    MUTEX_DESTROY(&dev.lock);
}

TEST(TEST_LIBBLADERF, calibrated_gain_errors)
{
    struct GainState {
        int read_status;
        int write_status;
        int assigned;
    } state{};
    board_fns board{};
    board.get_frequency = [](bladerf *dev, bladerf_channel,
                             bladerf_frequency *freq) {
        *freq = 1000000000;
        return static_cast<GainState *>(dev->board_data)->read_status;
    };
    board.get_gain_range = [](bladerf *, bladerf_channel,
                              const bladerf_range **) {
        ADD_FAILURE() << "The board setter owns gain clamping";
        return BLADERF_ERR_UNEXPECTED;
    };
    board.set_gain = [](bladerf *dev, bladerf_channel, int gain) {
        auto &state    = *static_cast<GainState *>(dev->board_data);
        state.assigned = gain;
        return state.write_status;
    };
    bladerf dev{};
    dev.board      = &board;
    dev.board_data = &state;
    MUTEX_INIT(&dev.lock);
    const auto ch     = BLADERF_CHANNEL_TX(0);
    auto &table       = dev.gain_tbls[ch];
    table.enabled     = true;
    table.gain_target = 10;
    state.read_status = BLADERF_ERR_TIMEOUT;
    EXPECT_EQ(BLADERF_ERR_TIMEOUT, bladerf_set_gain(&dev, ch, 30));
    EXPECT_EQ(10, table.gain_target);
    EXPECT_EQ(0, state.assigned);

    state.read_status = 0;
    EXPECT_EQ(BLADERF_ERR_UNEXPECTED, bladerf_set_gain(&dev, ch, 30));
    EXPECT_EQ(10, table.gain_target);
    EXPECT_EQ(0, state.assigned);

    bladerf_gain_cal_entry entry{ 1000000000, 3.0 };
    table.entries      = &entry;
    table.n_entries    = 1;
    state.write_status = BLADERF_ERR_IO;
    EXPECT_EQ(BLADERF_ERR_IO, bladerf_set_gain(&dev, ch, 30));
    EXPECT_EQ(10, table.gain_target);
    EXPECT_EQ(27, state.assigned);

    state.write_status = 0;
    EXPECT_EQ(0, bladerf_set_gain(&dev, ch, 30));
    EXPECT_EQ(30, table.gain_target);
    EXPECT_EQ(27, state.assigned);
    entry.gain_corr = -3;
    EXPECT_EQ(0, bladerf_set_gain(&dev, ch, INT_MAX));
    EXPECT_EQ(INT_MAX, state.assigned);
    entry.gain_corr = 3;
    EXPECT_EQ(0, bladerf_set_gain(&dev, ch, INT_MIN));
    EXPECT_EQ(INT_MIN, state.assigned);
    entry.gain_corr = NAN;
    EXPECT_EQ(BLADERF_ERR_INVAL, bladerf_set_gain(&dev, ch, 30));
    EXPECT_EQ(INT_MIN, table.gain_target);
    MUTEX_DESTROY(&dev.lock);
}

TEST(TEST_LIBBLADERF, calibrated_rx_route_rollback)
{
    struct State {
        bool measured;
        int gain_status;
    } state{};
    board_fns board{};
    board.get_frequency = [](bladerf *, bladerf_channel,
                             bladerf_frequency *freq) {
        *freq = 2700000000ULL;
        return 0;
    };
    board.set_frequency = [](bladerf *dev, bladerf_channel ch,
                             bladerf_frequency) {
        static_cast<State *>(dev->board_data)->measured =
            dev->gain_tbls[ch].enabled;
        return 0;
    };
    board.get_gain_mode = [](bladerf *, bladerf_channel,
                             bladerf_gain_mode *mode) {
        *mode = BLADERF_GAIN_MGC;
        return 0;
    };
    board.set_gain = [](bladerf *dev, bladerf_channel, int) {
        return static_cast<State *>(dev->board_data)->gain_status;
    };
    bladerf dev{};
    dev.board      = &board;
    dev.board_data = &state;
    MUTEX_INIT(&dev.lock);
    const auto ch = BLADERF_CHANNEL_RX(1);
    auto &table   = dev.gain_tbls[ch];
    bladerf_gain_cal_entry entry{ 2700000000ULL, 3.0 };
    table.entries       = &entry;
    table.n_entries     = 1;
    table.version.major = 1;
    table.state         = bladerf_gain_cal_tbl::BLADERF_GAIN_CAL_LOADED;
    for (bool requested : { true, false }) {
        state.gain_status = BLADERF_ERR_IO;
        EXPECT_EQ(BLADERF_ERR_IO,
                  bladerf_enable_gain_calibration(&dev, ch, requested));
        EXPECT_EQ(!requested, state.measured);
        EXPECT_EQ(!requested, table.enabled);
        state.gain_status = 0;
        EXPECT_EQ(0, bladerf_enable_gain_calibration(&dev, ch, requested));
        EXPECT_EQ(requested, state.measured);
        EXPECT_EQ(requested, table.enabled);
    }
    MUTEX_DESTROY(&dev.lock);
}

TEST(TEST_LIBBLADERF, calibration_toggle_restores_rx_mode)
{
    bladerf dev{};
    board_fns board{};
    bladerf_gain_mode mode = BLADERF_GAIN_FASTATTACK_AGC;
    dev.board = &board;
    dev.board_data = &mode;
    board.get_gain_mode = [](bladerf *dev, bladerf_channel, bladerf_gain_mode *value) {
        *value = *static_cast<bladerf_gain_mode *>(dev->board_data);
        return 0;
    };
    board.set_gain_mode = [](bladerf *dev, bladerf_channel, bladerf_gain_mode value) {
        *static_cast<bladerf_gain_mode *>(dev->board_data) = value;
        return 0;
    };
    board.get_frequency = [](bladerf *, bladerf_channel, bladerf_frequency *) {
        return BLADERF_ERR_TIMEOUT;
    };
    board.set_gain = [](bladerf *, bladerf_channel, int) { return BLADERF_ERR_IO; };
    auto ch = BLADERF_CHANNEL_RX(0);
    auto &table = dev.gain_tbls[ch];
    table.state = bladerf_gain_cal_tbl::BLADERF_GAIN_CAL_LOADED;
    MUTEX_INIT(&dev.lock);
    for (bool enabled : {false, true}) {
        mode = BLADERF_GAIN_FASTATTACK_AGC;
        table.enabled = enabled;
        EXPECT_EQ(enabled ? BLADERF_ERR_IO : BLADERF_ERR_TIMEOUT,
                  bladerf_enable_gain_calibration(&dev, ch, !enabled));
        EXPECT_EQ(enabled, table.enabled);
        EXPECT_EQ(BLADERF_GAIN_FASTATTACK_AGC, mode);
    }
    MUTEX_DESTROY(&dev.lock);
}

TEST(TEST_LIBBLADERF, calibration_reload_preserves_table)
{
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("bladerf-gain-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(fs::create_directory(dir));
    const auto csv = (dir / "gain.csv").string();
    auto write_table = [&](int correction) {
        std::ofstream file(csv);
        file << "Serial: fixture\n"
             << "TX Chain,TX Gain,Frequency of Signal (Hz),Frequency of bladeRF+PXI (Hz),VSA Measured Power (dBm)\n"
             << "0,60,1000000000,1000000000," << correction << "\n";
        return file.good();
    };

    bladerf dev{};
    board_fns board{};
    bladerf_flash_arch flash{};
    flash.psize_bytes = 256;
    flash.tsize_bytes = 1 << 20;
    dev.flash_arch = &flash;
    board.name = "bladerf2";
    dev.board = &board;
    int write_status = 0;
    dev.board_data = &write_status;
    strcpy(dev.ident.serial, "fixture");
    board.get_frequency = [](bladerf *, bladerf_channel, bladerf_frequency *freq) {
        *freq = 1000000000;
        return 0;
    };
    board.set_gain = [](bladerf *dev, bladerf_channel, int) {
        return *static_cast<int *>(dev->board_data);
    };
    MUTEX_INIT(&dev.lock);
    auto ch = BLADERF_CHANNEL_TX(0);
    auto &table = dev.gain_tbls[ch];
    ASSERT_TRUE(write_table(3));
    ASSERT_EQ(0, bladerf_load_gain_calibration(&dev, ch, csv.c_str()));
    ASSERT_EQ(0, bladerf_set_gain(&dev, ch, 12));
    ASSERT_TRUE(write_table(5));
    write_status = BLADERF_ERR_IO;
    EXPECT_EQ(BLADERF_ERR_IO, bladerf_load_gain_calibration(&dev, ch, csv.c_str()));
    EXPECT_EQ(12, table.gain_target);
    EXPECT_EQ(3.0, table.entries[0].gain_corr);
    write_status = 0;
    EXPECT_EQ(0, bladerf_load_gain_calibration(&dev, ch, csv.c_str()));
    EXPECT_EQ(5.0, table.entries[0].gain_corr);
    const auto binary = (dir / "gain.tbl").string();
    auto *image = bladerf_alloc_image(&dev, BLADERF_IMAGE_TYPE_GAIN_CAL, 0, 0);
    ASSERT_NE(nullptr, image);
    ASSERT_EQ(0, bladerf_image_read(image, binary.c_str()));
    image->version.minor = 9;
    ASSERT_EQ(0, bladerf_image_write(&dev, image, binary.c_str()));
    bladerf_free_image(image);
#if defined(BLADERF_TEST_LOGGING) && GTEST_HAS_STREAM_REDIRECTION
    ::testing::internal::CaptureStderr();
#endif
    const int load_status =
        bladerf_load_gain_calibration(&dev, ch, binary.c_str());
#if defined(BLADERF_TEST_LOGGING) && GTEST_HAS_STREAM_REDIRECTION
    const auto warning = ::testing::internal::GetCapturedStderr();
    EXPECT_NE(std::string::npos, warning.find("WARNING"));
    EXPECT_NE(std::string::npos, warning.find("1.9.0"));
    EXPECT_NE(std::string::npos, warning.find("1.0.0"));
#endif
    EXPECT_EQ(BLADERF_ERR_INVAL, load_status);
    EXPECT_EQ(0, table.version.minor);
    EXPECT_EQ(5.0, table.entries[0].gain_corr);
    free(table.entries);
    free(table.file_path);
    MUTEX_DESTROY(&dev.lock);
    fs::remove_all(dir);
}

TEST(TEST_LIBBLADERF, gain_calibration) {
    std::string board;
    ASSERT_EQ(0, get_test_board(board));
    if (board == "bladerf1") {
        GTEST_SKIP() << "Gain calibration requires bladeRF 2.0";
    }
    status = std::system("./output/libbladeRF_test_gain_calibration");
    ASSERT_EQ(0, status);
}

TEST(TEST_LIBBLADERF, flash_id) {
    status = std::system("./output/libbladeRF_test_flash_id -v verbose");
    ASSERT_EQ(0, status);
}

// ===============================
// HDL
// ===============================

TEST(environment, hdl) {
    status = std::system("vsim -version");
    if (status != 0) {
        FAIL() << "Questa is not available in PATH. Run this target from the "
               << "intended Quartus Nios II command shell:\n"
               << "  <quartus-install>/nios2eds/nios2_command_shell.sh "
               << "make test_hdl";
    }
}

TEST(environment, synthesis) {
    if (std::getenv("QUARTUS_ROOTDIR") == nullptr) {
        FAIL() << "The Quartus environment is not active. Run this target from "
               << "the intended Quartus Nios II command shell:\n"
               << "  <quartus-install>/nios2eds/"
               << "nios2_command_shell.sh make test_synthesis";
    }

    status = std::system("quartus_sh --version");
    if (status != 0) {
        FAIL() << "quartus_sh is not available in PATH. Reactivate the Quartus "
               << "Nios II command shell.";
    }
}

class hdl : public ::testing::Test {
protected:
    char build_dir[PATH_MAX];
    void SetUp() override {
        if (getcwd(build_dir, PATH_MAX) == NULL) {
            perror("Failed to get current directory\n");
        }

        ASSERT_EQ(0, chdir(BLADERF_MODELSIM_DIR));
    }

    void TearDown() override {
        if (chdir(build_dir) != 0) {
            perror("Failed to move out of " BLADERF_MODELSIM_DIR "\n");
        }
    }
};

TEST_F(hdl, vsim_version) {
    status = std::system("vsim -version");
    EXPECT_EQ(status, 0);
}

TEST_F(hdl, rx_mux_corrections) {
    status = std::system("vsim -c -do \"cd ../../bladerf/modelsim; "
                         "do rx_mux_corrections.do\"");
    ASSERT_EQ(0, status);
}

TEST_F(hdl, classic_examples) {
    if (std::getenv("NVC")) {
        status = std::system("tclsh ../../bladerf/modelsim/classic_examples.do");
    } else {
        status = std::system("vsim -c -do \"cd ../../bladerf/modelsim; "
                             "do classic_examples.do\"");
    }
    ASSERT_EQ(0, status);
}

TEST_F(hdl, classic_adsb_stream) {
    if (!std::filesystem::exists("../../../ip/nuand/adsb/vhdl/adsb_decoder.vhd")) {
	GTEST_SKIP() << "Requires the bladeRF-adsb decoder in hdl/fpga/ip/nuand/adsb";
    }
    status = std::system("vsim -c -do \"cd ../../bladerf/modelsim; "
			 "do adsb_stream.do\"");
    ASSERT_EQ(0, status);
}

TEST_F(hdl, micro_adsb_stream) {
    if (!std::filesystem::exists("../../../ip/nuand/adsb/vhdl/adsb_decoder.vhd")) {
        GTEST_SKIP() << "Requires the bladeRF-adsb decoder in hdl/fpga/ip/nuand/adsb";
    }
    const char *capture = "work/micro_adsb_sim/gpif.hex";
    std::filesystem::remove(capture);
    status = std::system("vsim -c -do \"do micro_adsb_stream.do\"");
    ASSERT_EQ(0, status);
    std::ifstream words(capture);
    ASSERT_EQ(1024, std::count(std::istreambuf_iterator<char>(words), {}, '\n'));
}

TEST_F(hdl, rx_loopback_fifo) {
    const std::string output = std::string(build_dir) +
        "/output/classic-loopback-fifo.log";
    const std::string command = "CLASSIC_LOOPBACK_EVIDENCE=" +
        shell_quote(std::string(build_dir) + "/output/classic-loopback-fifo") +
        " timeout --kill-after=5 600 vsim -c -do "
        "\"cd ../../bladerf/modelsim; do rx_loopback_fifo.do\" > " +
        shell_quote(output) + " 2>&1";
    status = std::system(command.c_str());
    ASSERT_EQ(0, status);
    std::ifstream input(output);
    ASSERT_TRUE(input.good());
    bool completed = false;
    std::string line;
    while (std::getline(input, line)) {
        std::cout << line << '\n';
        if (line == "CLASSIC_FIFO_SUMMARY cases=8 failed=0") {
            completed = true;
        }
    }
    ASSERT_TRUE(completed);
}

TEST_F(hdl, agc_responses) {
    FILE *simulation = popen("vsim -c -do \"set agc_response_cdc 1; "
                             "cd ../../bladerf/modelsim; "
                             "do rx_mux_corrections.do\" 2>&1", "r");
    ASSERT_NE(nullptr, simulation);
    bool completed = false;
    char chunk[1024];
    std::string line;
    while (fgets(chunk, sizeof(chunk), simulation)) {
        std::cout << chunk << std::flush;
        line += chunk;
        if (line.back() == '\n') {
            if (line == "AGC response crossing: 36/36 cases passed\n") {
                completed = true;
            }
            line.clear();
        }
    }
    EXPECT_EQ(0, pclose(simulation));
    EXPECT_TRUE(completed) << "Missing AGC response crossing summary";
}

TEST_F(hdl, iq_controls) {
    status = std::system("vsim -c -do \"set iq_control_cdc 1; "
                         "cd ../../bladerf/modelsim; "
                         "do rx_mux_corrections.do\"");
    ASSERT_EQ(0, status);
}

TEST_F(hdl, stream_counters_readback) {
    status = std::system("vsim -c -do \"set counter_read_latency 1; "
                         "do stream_counters_tb.do\"");
    ASSERT_EQ(0, status);
}

TEST_F(hdl, rx_overrun_events) {
    status = std::system("vsim -c -do \"do fifo_writer_overrun.do\"");
    ASSERT_EQ(0, status);
}

class verify : public hdl,
               public testing::WithParamInterface<std::tuple<bool,bool,bool>> {
};

INSTANTIATE_TEST_SUITE_P(hdl, verify,
    testing::Combine(
        testing::Bool(),
        testing::Bool(),
        testing::Bool()),
    [](const testing::TestParamInfo<verify::ParamType>& info) {
        std::string name = std::get<0>(info.param) ? "8b" : "16b";
        name += std::to_string(std::get<1>(info.param)) +
                std::to_string(std::get<2>(info.param));
        std::replace_if(name.begin(), name.end(),
                        [](char c) { return !std::isalnum(c); }, '_');
        return name;
    });

TEST_HDL_COMPILE(compile)
TEST_HDL_COMPILE(adi_lvds_clock)
TEST_HDL_COMPILE(adsb_rx_fifo)
TEST_HDL_COMPILE(wlan_dsss_preamble)
TEST_HDL_COMPILE(fx3_gpif_iq_tb)
TEST_HDL_COMPILE(fx3_gpif_iq_packed_tb)
TEST_HDL_COMPILE(fx3_gpif_iq_8bit_tb)
TEST_HDL_COMPILE(fx3_gpif_iq_8bit_round_tb)
TEST_HDL_COMPILE(fx3_gpif_meta_8bit_tb)
TEST_HDL_COMPILE(fx3_gpif_meta_tb)
TEST_HDL_COMPILE(fx3_gpif_packet_tb)
TEST_HDL_COMPILE(fx3_gpif_tb)
TEST_HDL_COMPILE(loopback)
TEST_HDL_COMPILE(rx_counter_8bit_tb)
TEST_HDL_COMPILE(rx_timestamp_tb)

TEST_HDL_VERIFY(fx3_gpif_iq_8bit_round_tb, ch10, -gENABLE_CHANNEL_0=1 -gENABLE_CHANNEL_1=0, 1200);
TEST_HDL_VERIFY(fx3_gpif_iq_8bit_round_tb, ch01, -gENABLE_CHANNEL_0=0 -gENABLE_CHANNEL_1=1, 1200);
TEST_HDL_VERIFY(fx3_gpif_iq_8bit_round_tb, ch11, -gENABLE_CHANNEL_0=1 -gENABLE_CHANNEL_1=1, 1200);

TEST_HDL_VERIFY(fx3_gpif_iq_tb, 16b00, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_iq_tb, 16b01, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='1', 1000);
TEST_HDL_VERIFY(fx3_gpif_iq_tb, 16b10, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_iq_tb, 16b11, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='1', 1000);

TEST_HDL_VERIFY(fx3_gpif_iq_packed_tb, 16b01, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='1', 1000);
TEST_HDL_VERIFY(fx3_gpif_iq_packed_tb, 16b10, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_iq_packed_tb, 16b11, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='1', 1000);

TEST_HDL_VERIFY(packet_reader_tb, continuous, -gGATED=false, 5);
TEST_HDL_VERIFY(packet_reader_tb, gated, -gGATED=true, 5);
TEST_HDL_VERIFY(packet_reader_tb, dma_boundary, -gFIRST_WORDS=2048, 70);
TEST_HDL_VERIFY(packet_reader_tb, over_dma_boundary, -gFIRST_WORDS=2049, 70);
TEST_HDL_VERIFY(packet_reader_tb, max_length, -gFIRST_WORDS=65535 -gGATED=true, 2000);
TEST_HDL_VERIFY(fx3_gpif_packet_tb, 16b00, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_packet_tb, 16b01, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='1', 1000);
TEST_HDL_VERIFY(fx3_gpif_packet_tb, 16b10, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_packet_tb, 16b11, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='1', 1000);

TEST_HDL_VERIFY(fx3_gpif_tb, 16b00, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_tb, 16b01, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='1', 1000);
TEST_HDL_VERIFY(fx3_gpif_tb, 16b10, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_tb, 16b11, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='1', 1000);

TEST_HDL_VERIFY(fx3_gpif_meta_tb, 16b00, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, 16b01, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='1', 1000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, 16b10, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='0', 1000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, 16b11, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='1', 1000);

TEST_F(hdl, verify_sc8_holdoff_phases)
{
    ASSERT_EQ(0, std::system(
                     "vsim -c -do \"do test.do vsim nuand.sc8_holdoff_tb 4\""));
}

TEST_HDL_VERIFY(fx3_gpif_meta_8bit_tb, overflow8b10,
    -gRX_OVERRUN=true -gRX_BLOCKS_PER_ITERATION=32
    -gEIGHT_BIT_MODE_EN=1 -gENABLE_CHANNEL_0=1
    -gENABLE_CHANNEL_1=0, 3500);

TEST_HDL_VERIFY(fx3_gpif_meta_8bit_tb, overflow8b01,
    -gRX_OVERRUN=true -gRX_BLOCKS_PER_ITERATION=32
    -gEIGHT_BIT_MODE_EN=1 -gENABLE_CHANNEL_0=0
    -gENABLE_CHANNEL_1=1, 3500);

TEST_HDL_VERIFY(fx3_gpif_meta_8bit_tb, overflow8b11,
    -gRX_OVERRUN=true -gRX_BLOCKS_PER_ITERATION=32
    -gEIGHT_BIT_MODE_EN=1 -gENABLE_CHANNEL_0=1
    -gENABLE_CHANNEL_1=1, 3500);

TEST_HDL_VERIFY(fx3_gpif_meta_8bit_tb, overflow16b10,
    -gRX_OVERRUN=true -gRX_BLOCKS_PER_ITERATION=32
    -gEIGHT_BIT_MODE_EN=0 -gENABLE_CHANNEL_0=1
    -gENABLE_CHANNEL_1=0, 3500);

TEST_HDL_VERIFY(fx3_gpif_meta_8bit_tb, overflow16b01,
    -gRX_OVERRUN=true -gRX_BLOCKS_PER_ITERATION=32
    -gEIGHT_BIT_MODE_EN=0 -gENABLE_CHANNEL_0=0
    -gENABLE_CHANNEL_1=1, 3500);

TEST_HDL_VERIFY(fx3_gpif_meta_8bit_tb, overflow16b11,
    -gRX_OVERRUN=true -gRX_BLOCKS_PER_ITERATION=32
    -gEIGHT_BIT_MODE_EN=0 -gENABLE_CHANNEL_0=1
    -gENABLE_CHANNEL_1=1, 3500);

TEST_HDL_VERIFY(fx3_gpif_meta_tb, queued10,
    -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='0'
    -gTX_ZERO_TAIL=6 -gTX_TIMESTAMP_STEP=5000, 3000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, queued01,
    -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='1'
    -gTX_ZERO_TAIL=6 -gTX_TIMESTAMP_STEP=5000, 3000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, queued11,
    -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='1'
    -gTX_ZERO_TAIL=6 -gTX_TIMESTAMP_STEP=5000, 3000);

TEST_HDL_VERIFY(fx3_gpif_meta_tb, contiguous10,
    -gTX_ZERO_TAIL=1024 -gTX_TIMESTAMP_STEP=5000
    -gTX_BLOCK_TIMESTAMP_STEP=2044 -gTX_ITERATION_PAUSE_US=100, 8000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, contiguous01,
    -gENABLE_CHANNEL_0=0 -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=1024
    -gTX_TIMESTAMP_STEP=5000 -gTX_BLOCK_TIMESTAMP_STEP=2044
    -gTX_ITERATION_PAUSE_US=100, 8000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, contiguous11,
    -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=1024 -gTX_TIMESTAMP_STEP=5000
    -gTX_BLOCK_TIMESTAMP_STEP=1022 -gTX_ITERATION_PAUSE_US=100, 6000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, contiguous11_period4,
    -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=1024 -gTX_TIMESTAMP_STEP=5000
    -gTX_BLOCK_TIMESTAMP_STEP=2044 -gTX_ITERATION_PAUSE_US=100
    -gDAC_REQUEST_PERIOD=4, 8000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, drained11,
    -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=1024 -gTX_TIMESTAMP_STEP=5000
    -gTX_BLOCK_TIMESTAMP_STEP=1022, 8000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, drained11_period4,
    -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=1024 -gTX_TIMESTAMP_STEP=5000
    -gTX_BLOCK_TIMESTAMP_STEP=2044 -gDAC_REQUEST_PERIOD=4, 8000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, prime11,
    -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=6 -gTX_TIMESTAMP_STEP=5000
    -gTX_START_TIMESTAMP=0, 4000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, prime11_period4,
    -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=6 -gTX_TIMESTAMP_STEP=5000
    -gTX_START_TIMESTAMP=0 -gDAC_REQUEST_PERIOD=4, 6000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, odd11,
    -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=6 -gTX_TIMESTAMP_STEP=5000
    -gTX_START_TIMESTAMP=401, 3000);
TEST_HDL_VERIFY(fx3_gpif_meta_tb, odd11_period4,
    -gENABLE_CHANNEL_1=1 -gTX_ZERO_TAIL=6 -gTX_TIMESTAMP_STEP=5000
    -gTX_START_TIMESTAMP=401 -gDAC_REQUEST_PERIOD=4, 6000);

TEST_HDL_VERIFY(loopback_tb, 16b00, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='0', 1300);
TEST_HDL_VERIFY(loopback_tb, 16b01, -gENABLE_CHANNEL_0='0' -gENABLE_CHANNEL_1='1', 1300);
TEST_HDL_VERIFY(loopback_tb, 16b10, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='0', 1300);
TEST_HDL_VERIFY(loopback_tb, 16b11, -gENABLE_CHANNEL_0='1' -gENABLE_CHANNEL_1='1', 1300);

TEST_P(verify, fx3_gpif_iq_8bit_tb) {
    std::string bitmode  = std::get<0>(GetParam()) ? "1" : "0";
    std::string channel0 = std::get<1>(GetParam()) ? "1" : "0";
    std::string channel1 = std::get<2>(GetParam()) ? "1" : "0";

    std::string command = "vsim -c -do \"do test.do vsim nuand.fx3_gpif_iq_8bit_tb ";
    command += "-gEIGHT_BIT_MODE_EN='" + bitmode + "' ";
    command += "-gENABLE_CHANNEL_0='" + channel0 + "' ";
    command += "-gENABLE_CHANNEL_1='" + channel1 + "' ";
    command += "1000\"";

    status = std::system(command.c_str());
    EXPECT_EQ(status, 0);
}

TEST_P(verify, fx3_gpif_meta_8bit_tb) {
    std::string bitmode  = std::get<0>(GetParam()) ? "1" : "0";
    std::string channel0 = std::get<1>(GetParam()) ? "1" : "0";
    std::string channel1 = std::get<2>(GetParam()) ? "1" : "0";

    std::string command = "vsim -c -do \"do test.do vsim nuand.fx3_gpif_meta_8bit_tb ";
    command += "-gEIGHT_BIT_MODE_EN='" + bitmode + "' ";
    command += "-gENABLE_CHANNEL_0='" + channel0 + "' ";
    command += "-gENABLE_CHANNEL_1='" + channel1 + "' ";
    command += "1000\"";

    status = std::system(command.c_str());
    EXPECT_EQ(status, 0);
}

TEST_P(verify, rx_counter_8bit_tb) {
    std::string bitmode  = std::get<0>(GetParam()) ? "1" : "0";
    std::string channel0 = std::get<1>(GetParam()) ? "1" : "0";
    std::string channel1 = std::get<2>(GetParam()) ? "1" : "0";

    std::string command = "vsim -c -do \"do test.do vsim nuand.rx_counter_8bit_tb ";
    command += "-gEIGHT_BIT_MODE_EN='" + bitmode + "' ";
    command += "-gENABLE_CHANNEL_0='" + channel0 + "' ";
    command += "-gENABLE_CHANNEL_1='" + channel1 + "' ";
    command += "1000\"";

    status = std::system(command.c_str());
    EXPECT_EQ(status, 0);
}

TEST_P(verify, rx_timestamp_tb) {
    std::string bitmode  = std::get<0>(GetParam()) ? "1" : "0";
    std::string channel0 = std::get<1>(GetParam()) ? "1" : "0";
    std::string channel1 = std::get<2>(GetParam()) ? "1" : "0";

    std::string command = "vsim -c -do \"do test.do vsim nuand.rx_timestamp_tb ";
    command += "-gEIGHT_BIT_MODE_EN='" + bitmode + "' ";
    command += "-gENABLE_CHANNEL_0='" + channel0 + "' ";
    command += "-gENABLE_CHANNEL_1='" + channel1 + "' ";
    command += "900\"";

    status = std::system(command.c_str());
    EXPECT_EQ(status, 0);
}

#ifdef BLADERF_TEST_FOXHUNT
TEST(hdl_foxhunt, firmware_timing) {
    ASSERT_EQ(0, std::system(shell_quote(BLADERF_TEST_FOXHUNT).c_str()));
}
#endif

// ===============================
// Synthesis
// ===============================

#if defined(BLADERF_TEST_PYTHON) && !defined(_WIN32)
TEST(build_bladerf, all) {
    const auto command = shell_quote(BLADERF_TEST_PYTHON) +
        " -B " BLADERF_QUARTUS_DIR "test_build_all.py";
    EXPECT_EQ(0, std::system(command.c_str()));
}

TEST(build_bladerf, test_all_target) {
    const auto command = shell_quote(BLADERF_TEST_PYTHON) + " -B " +
        shell_quote(BLADERF_TEST_ALL_TARGET) + " " + shell_quote(BLADERF_TEST_CMAKE) +
        " " + shell_quote(BLADERF_TEST_RUNNER);
    EXPECT_EQ(0, std::system(command.c_str()));
}
#endif

const std::vector<std::tuple<std::string, std::string, std::string>> fpga_images_defaults = {
    {"bladeRF",         "hosted",       "40"},
    {"bladeRF",         "hosted",       "115"},
    {"bladeRF-micro",   "hosted",       "A4"},
    {"bladeRF-micro",   "hosted",       "A5"},
    {"bladeRF-micro",   "hosted",       "A9"},
    {"bladeRF-micro",   "wlan",         "A9"}
};

const std::vector<std::tuple<std::string, std::string, std::string>> fpga_images_all = {
    {"bladeRF",         "hosted",       "40"},
    {"bladeRF",         "hosted",       "115"},
    {"bladeRF",         "adsb",         "40"},
    {"bladeRF",         "adsb",         "115"},
    {"bladeRF",         "atsc_tx",      "40"},
    {"bladeRF",         "atsc_tx",      "115"},
    {"bladeRF",         "fsk_bridge",   "40"},
    {"bladeRF",         "fsk_bridge",   "115"},
    {"bladeRF",         "headless",     "40"},
    {"bladeRF",         "headless",     "115"},
    {"bladeRF",         "qpsk_tx",      "40"},
    {"bladeRF",         "qpsk_tx",      "115"},
    {"bladeRF-micro",   "hosted",       "A4"},
    {"bladeRF-micro",   "hosted",       "A5"},
    {"bladeRF-micro",   "hosted",       "A9"},
    {"bladeRF-micro",   "adsb",         "A4"},
    {"bladeRF-micro",   "adsb",         "A5"},
    {"bladeRF-micro",   "adsb",         "A9"},
    {"bladeRF-micro",   "foxhunt",      "A4"},
    {"bladeRF-micro",   "foxhunt",      "A5"},
    {"bladeRF-micro",   "foxhunt",      "A9"},
    {"bladeRF-micro",   "wlan",         "A9"}
};

const std::vector<std::tuple<std::string, std::string, std::string>> fpga_images_ci = {
    {"bladeRF",         "hosted",       "40"},
    {"bladeRF",         "hosted",       "115"},
    {"bladeRF",         "fsk_bridge",   "40"},
    {"bladeRF",         "fsk_bridge",   "115"},
    {"bladeRF",         "qpsk_tx",      "40"},
    {"bladeRF",         "qpsk_tx",      "115"},
    {"bladeRF-micro",   "hosted",       "A4"},
    {"bladeRF-micro",   "hosted",       "A5"},
    {"bladeRF-micro",   "hosted",       "A9"},
    {"bladeRF-micro",   "foxhunt",      "A4"},
    {"bladeRF-micro",   "foxhunt",      "A5"},
    {"bladeRF-micro",   "foxhunt",      "A9"},
    {"bladeRF-micro",   "wlan",         "A9"}
};

class synth: public ::testing::TestWithParam<std::tuple<std::string, std::string, std::string>> {
    char build_dir[PATH_MAX];
    void SetUp() override {
        if (getcwd(build_dir, PATH_MAX) == NULL) {
            perror("Failed to get current directory\n");
        }

        ASSERT_EQ(0, chdir(BLADERF_QUARTUS_DIR));
    }

    void TearDown() override {
        if (chdir(build_dir) != 0) {
            perror("Failed to move out of " BLADERF_QUARTUS_DIR"\n");
        }
    }
};

class synth_ci : public synth {};

TEST_P(synth, synthesis) {
    std::string board    = std::get<0>(GetParam());
    std::string revision = std::get<1>(GetParam());
    std::string size     = std::get<2>(GetParam());

    std::string command = "./build_bladerf.sh ";
    command += " -b " + board;
    command += " -r " + revision;
    command += " -s " + size;

    status = std::system(command.c_str());
    EXPECT_EQ(status, 0);
}

TEST_P(synth_ci, synthesis) {
    std::string board    = std::get<0>(GetParam());
    std::string revision = std::get<1>(GetParam());
    std::string size     = std::get<2>(GetParam());

    std::string command = "./build_bladerf.sh ";
    command += " -b " + board;
    command += " -r " + revision;
    command += " -s " + size;
    command += " -D ";

    status = std::system(command.c_str());
    EXPECT_EQ(status, 0);
}


/**
 * @brief      Convert a tuple into a build output folder used by build_bladerf.sh
 * This is only valid when -o is passed to build_bladerf.sh
 *
 * @param[in]  row   The tuple
 *
 * @return     The output folder name
 */
std::string build_folder_name(const std::tuple<std::string, std::string, std::string>& row) {
    std::string name = std::get<1>(row) + "x" + std::get<2>(row);
    std::replace_if(name.begin(), name.end(),
                    [](char c) { return !std::isalnum(c); }, '_');
    return name;
}

/**
 * @brief      Convert a tuple into a test name.
 *
 * @param[in]  row   The tuple
 *
 * @return     The name of the test
 */
std::string test_name(const std::tuple<std::string, std::string, std::string>& row) {
    std::string name = std::get<0>(row) + "_" + std::get<1>(row) + "_" +
                       std::get<2>(row);
    std::replace_if(name.begin(), name.end(),
                    [](char c) { return !std::isalnum(c); }, '_');
    return name;
}

/**
 * @brief      Convert a TestParamInfo into a test name.
 *
 * @param[in]  row   The TestParamInfo
 *
 * @return     The name of the test
 */
std::string info_test_name(const testing::TestParamInfo<synth::ParamType>& info) {
    return test_name(info.param);
}

INSTANTIATE_TEST_SUITE_P(synthesize_defaults, synth,
    ::testing::ValuesIn(fpga_images_defaults),
    info_test_name);

INSTANTIATE_TEST_SUITE_P(DISABLED_synthesize_all, synth,
    ::testing::ValuesIn(fpga_images_all),
    info_test_name);

INSTANTIATE_TEST_SUITE_P(bitfile_ci, synth_ci,
    ::testing::ValuesIn(fpga_images_ci),
    info_test_name);

/**
 * @brief      Not a test, writes out an artifacts file to disk so CI can pick it up.
 *
 */
TEST(dump_tests, disk) {
    std::vector<std::string> out;
    for(const auto& row : fpga_images_ci) {
        out.push_back(test_name(row));
        out.push_back(std::string(BLADERF_QUARTUS_CI_DIR) + build_folder_name(row));
    }

    std::ofstream file("ci_artifacts.txt"); // Create an ofstream object and open "ci_artifacts.txt" for writing

    if (!file.is_open()) {
        std::cerr << "Failed to open file." << std::endl;
        FAIL();
    }

    file << "[";

    for(size_t i = 0; i < out.size(); ++i) {
        file << "\"" << out[i] << "\"";
        if (i < out.size() - 1) {
            file << ", ";
        }
    }

    file << "]" << std::endl;
    file.close();
}

/**
 * @brief      Convert argc/argv into a vector, and filter out gtest_ args
 *
 * @param[in]  argc  The number of arguments
 * @param[in]  argv  The arguments
 *
 * @return     A vector of arguments
 */
std::vector<std::string> filter_gtest_args(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) {
        std::string arg(argv[i]);

        // skip all arguments that are for gtest
        if (i == 0 || arg.find("--gtest_") != 0) {
            std::cout << "adding " << arg << "\n";
            args.push_back(arg);
        }
    }
    return args;
}

#define OPTARG "v:h"
static struct option long_options[] = {
    { "verbosity",  required_argument,  NULL,   'v' },
    { "help",       no_argument,        NULL,   'h' },
    { NULL,         0,                  NULL,   0   },
};

int main(int argc, char** argv) {
    bool ok = true;
    int opt = 0;
    int opt_ind = 0;
    bladerf_log_level log_level;

    auto filtered = filter_gtest_args(argc, argv);
    const int argc_filt = filtered.size();
    std::vector<const char*> argv_filt(argc_filt);

    // copy back into a c-style array for getopt_long
    for (size_t i = 0; i < filtered.size(); ++i) {
        argv_filt[i] = filtered[i].c_str();
    }

    while (opt != -1) {
        opt = getopt_long(argc_filt, const_cast<char* const*>(argv_filt.data()), OPTARG, long_options, &opt_ind);

        switch (opt) {
            case 'v':
                log_level = str2loglevel(optarg, &ok);
                if (!ok) {
                    fprintf(stderr, "Invalid log level: %s\n", optarg);
                    return EXIT_FAILURE;
                }
                bladerf_log_set_verbosity(log_level);
                break;

            case 'h':
                printf("Usage: %s [options]\n", argv[0]);
                printf("  -v, --verbosity <l>          Set libbladeRF verbosity level.\n");
                printf("  -h, --help                   Show this text.\n");
                printf("\n");
                printf("  --gtest_list_tests                List all available tests without running them.\n");
                printf("  --gtest_filter=<filter>           Run only the tests matching the filter.\n");
                printf("                                        Example filters: \"libbladeRF*\", \"hdl*\", \"synthesis*\"\n");
                printf("  --gtest_also_run_disabled_tests   Run only the tests matching the filter.\n");
                printf("  --gtest_output=\"json\"           Generates JSON report of test run.\n");
                printf("  --gtest_help                      View gtest specific help menu.\n");
                printf("\n");
                return EXIT_SUCCESS;

            default:
                break;
        }
    }

    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
