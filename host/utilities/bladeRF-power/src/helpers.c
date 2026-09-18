/*
 * This file is part of the bladeRF project:
 *   http://www.github.com/nuand/bladeRF
 *
 * Copyright (C) 2024 Nuand LLC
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
 *
 * This program is intended to verify that C programs build against
 * libbladeRF without any unintended dependencies.
 */
#include <stdio.h>
#include <ncurses.h>
#include <math.h>
#include <fcntl.h>
#include <string.h>
#include "window.h"
#include "helpers.h"
#include "libbladeRF.h"
#include "log.h"
#include "filter.h"

#define INT12_MAX 2047

static const int16_t fs4_samples[][2] = {
    {  INT12_MAX,          0 },
    {          0,  INT12_MAX },
    { -INT12_MAX,          0 },
    {          0, -INT12_MAX },
};

#define CHECK(fn) do { \
    status = fn; \
    if (status != 0) { \
        fprintf(stderr, "[Error] %s:%d: %s - %s\n", __FILE__, __LINE__, #fn, bladerf_strerror(status)); \
        fprintf(stderr, "Exiting.\n"); \
        goto error; \
    } \
} while (0)

#define CHECK_NULL(...) do { \
    const void* _args[] = { __VA_ARGS__, NULL }; \
    for (size_t _i = 0; _args[_i] != NULL; ++_i) { \
        if (_args[_i] == NULL) { \
            log_error("%s:%d: Argument %zu is a NULL pointer\n", __FILE__, __LINE__, _i + 1); \
            return BLADERF_ERR_INVAL; \
        } \
    } \
} while (0)

bladerf_direction ask_direction() {
    char direction;
    printf("Enter direction (tx/rx/q[uit]): ");

    int ret = scanf("%c", &direction);
    if (ret == EOF || ret == 0) {
        printf("Error reading direction. Exiting...\n");
        exit(1);
    }
    while (getchar() != '\n');

    if (direction == 't' || direction == 'r') {
        return (direction == 't') ? BLADERF_TX : BLADERF_RX;
    } else if (direction == 'q') {
        printf("Exiting...\n");
        exit(0);
    } else {
        bladerf_direction dir = ask_direction();
        return dir;
    }
}

static int calculate_power(struct bladerf *dev, const int16_t *samples, size_t num_samples, double *power) {
    CHECK_NULL(dev, samples, power);
    int status = 0;
    double sum = 0;
    int16_t *samples_filtered = NULL;

    samples_filtered = malloc(2 * num_samples * sizeof(int16_t));
    CHECK_NULL(samples_filtered);

    CHECK(flatten_noise_figure(dev, samples, num_samples, samples_filtered));

    for (size_t i = 0; i < num_samples; i++) {
        sum += (samples_filtered[2*i] * samples_filtered[2*i]) + (samples_filtered[2*i+1] * samples_filtered[2*i+1]);
    }

    const double avg_power = sum / num_samples;
    const double max_power = INT12_MAX * INT12_MAX;
    const double avg_power_dbfs = 10 * log10(avg_power / max_power);
    *power = avg_power_dbfs;

error:
    if (samples_filtered != NULL)
        free(samples_filtered);

    return status;
}

int start_streaming(struct bladerf *dev, struct test_params *test) {
    int status = 0;
    WINDOW *main_win = NULL;
    WINDOW *overlay_win = NULL;
    size_t num_samples = test->samp_rate / 30; // 30Hz
    const struct bladerf_gain_cal_tbl *gain_tbl = NULL;
    size_t fs4_phase = 0;

    bladerf_channel ch = (test->direction == BLADERF_TX)
        ? BLADERF_CHANNEL_TX(test->channel)
        : BLADERF_CHANNEL_RX(test->channel);

    if (test->format == BLADERF_FORMAT_SC16_Q11_PACKED)
        num_samples -= num_samples % 2;

    if (test->direction == BLADERF_TX)
        test->gain_mode = BLADERF_GAIN_MGC;

    // Set up stderr redirection
    int pipefd[2];
    int stderr_copy = dup(STDERR_FILENO);
    if (pipe(pipefd) == -1) {
        perror("pipe");
        return -1;
    }
    dup2(pipefd[1], STDERR_FILENO);
    close(pipefd[1]);
    fcntl(pipefd[0], F_SETFL, O_NONBLOCK);

    int16_t *samples = malloc(2 * num_samples * sizeof(int16_t));
    if (samples == NULL) {
        fprintf(stderr, "Error allocating memory for samples. Exiting...\n");
        return BLADERF_ERR_INVAL;
    }

    if (test->direction == BLADERF_TX && test->waveform == WAVEFORM_CW) {
        for (size_t i = 0; i < num_samples; i++) {
            samples[2*i]   = INT12_MAX;
            samples[2*i+1] = INT12_MAX;
        }
    }

    CHECK(bladerf_get_gain_calibration(dev, ch, &gain_tbl));
    test->gain_cal_enabled = gain_tbl->enabled;

    CHECK(bladerf_enable_module(dev, ch, true));
    CHECK(bladerf_get_gain(dev, ch, &test->gain_actual));
    CHECK(bladerf_get_frequency(dev, ch, &test->frequency_actual));

    int cmd = 0;
    init_curses(&main_win);
    bool entering_frequency = false;
    char freq_str[32] = "";
    test->show_messages = false;
    memset(test->message_buffer, 0, sizeof(test->message_buffer));
    while (status == 0 && cmd != 'q') {
        cmd = getch();

        if (overlay_win != NULL && cmd != ERR) {
            delwin(overlay_win);
            overlay_win = NULL;
            touchwin(main_win);
            cmd = ERR;
        } else if (entering_frequency) {
            size_t len = strlen(freq_str);
            if (cmd == '\n' || cmd == '\r' || cmd == KEY_ENTER) {
                bool ok;
                bladerf_frequency frequency = str2bladerf_frequency(
                    freq_str, test->freq_min, test->freq_max, &ok);
                if (ok) {
                    CHECK(bladerf_set_frequency(dev, ch, frequency));
                    CHECK(bladerf_get_frequency(dev, ch, &test->frequency_actual));
                    test->frequency = frequency;
                    entering_frequency = false;
                } else {
                    beep();
                }
            } else if (cmd == 27) {
                entering_frequency = false;
            } else if (cmd == KEY_BACKSPACE || cmd == 127 || cmd == '\b') {
                if (len > 0) {
                    freq_str[len - 1] = '\0';
                }
            } else if (cmd >= ' ' && cmd <= '~' && len + 1 < sizeof(freq_str)) {
                freq_str[len] = (char)cmd;
                freq_str[len + 1] = '\0';
            }
            cmd = ERR;
        } else if (cmd == 'f') {
            entering_frequency = true;
            freq_str[0] = '\0';
        }

        if (cmd == 'l' || cmd == KEY_RIGHT) {
            if (test->freq_step <= test->freq_max - test->frequency) {
                test->frequency = test->frequency + test->freq_step;
                CHECK(bladerf_set_frequency(dev, ch, test->frequency));
                CHECK(bladerf_get_frequency(dev, ch, &test->frequency_actual));
            }
            /* else stay at current frequency */
        }

        if (cmd == 'm') {
            test->show_messages = !test->show_messages;
        }

        // Read from stderr pipe
        char temp_buffer[1024];
        ssize_t bytes_read;
        while ((bytes_read = read(pipefd[0], temp_buffer, sizeof(temp_buffer) - 1)) > 0) {
            temp_buffer[bytes_read] = '\0';
            strncat(test->message_buffer, temp_buffer, sizeof(test->message_buffer) - strlen(test->message_buffer) - 1);
        }

        // Truncate message buffer if it gets too long
        if (strlen(test->message_buffer) > sizeof(test->message_buffer) / 2) {
            memmove(test->message_buffer, test->message_buffer + strlen(test->message_buffer) / 2, strlen(test->message_buffer) / 2);
            test->message_buffer[strlen(test->message_buffer) / 2] = '\0';
        }

        if (cmd == 'h' || cmd == KEY_LEFT) {
            if (test->freq_step <= test->frequency - test->freq_min) {
                test->frequency = test->frequency - test->freq_step;
                CHECK(bladerf_set_frequency(dev, ch, test->frequency));
                CHECK(bladerf_get_frequency(dev, ch, &test->frequency_actual));
            }
            /* else stay at current frequency */
        }

        if ((cmd == 'k' || cmd == KEY_UP) && test->gain + 1 <= test->gain_max) {
            CHECK(bladerf_set_gain(dev, ch, test->gain + 1));
            CHECK(bladerf_get_gain(dev, ch, &test->gain_actual));
        }

        if ((cmd == 'j' || cmd == KEY_DOWN) && test->gain - 1 >= test->gain_min) {
            CHECK(bladerf_set_gain(dev, ch, test->gain - 1));
            CHECK(bladerf_get_gain(dev, ch, &test->gain_actual));
        }

        if (cmd == 'c') {
            CHECK(bladerf_get_gain_calibration(dev, ch, &gain_tbl));
            CHECK(bladerf_enable_gain_calibration(dev, ch, !gain_tbl->enabled));
            CHECK(bladerf_get_gain_calibration(dev, ch, &gain_tbl));
            test->gain_cal_enabled = gain_tbl->enabled;
        }

        if (cmd == 'a' && BLADERF_CHANNEL_IS_TX(ch) == false) {
            bladerf_gain_mode next_mode;

            next_mode = (test->gain_mode == BLADERF_GAIN_MGC)
                            ? BLADERF_GAIN_DEFAULT
                            : BLADERF_GAIN_MGC;

            CHECK(bladerf_set_gain_mode(dev, ch, next_mode));
            CHECK(bladerf_get_gain_mode(dev, ch, &test->gain_mode));
        }

        if (cmd == 'i') {
            CHECK(bladerf_get_gain_calibration(dev, ch, &gain_tbl));
            overlay_win = display_overlay(main_win, gain_tbl);
        }

        if (BLADERF_CHANNEL_IS_TX(ch) == false) {
            CHECK(bladerf_get_gain_mode(dev, ch, &test->gain_mode));
        }

        CHECK(bladerf_get_gain(dev, ch, &test->gain_actual));
        CHECK(bladerf_get_gain_target(dev, ch, &test->gain));

        if (entering_frequency) {
            int row = getmaxy(main_win) - 2;
            mvwhline(main_win, row, 1, ' ', getmaxx(main_win) - 2);
            mvwprintw(main_win, row, 1, "Frequency (Hz/kHz/MHz/GHz, Esc cancels): %s", freq_str);
            wrefresh(main_win);
        } else if (overlay_win == NULL) {
            update_window(main_win, test);
        }

        if (test->direction == BLADERF_RX) {
            CHECK(bladerf_sync_rx(dev, samples, num_samples, NULL, 1000));
            CHECK(calculate_power(dev, samples, num_samples, &test->rx_power));
        } else {
            if (test->waveform == WAVEFORM_FS4) {
                for (size_t i = 0; i < num_samples; i++) {
                    samples[2*i] = fs4_samples[fs4_phase][0];
                    samples[2*i+1] = fs4_samples[fs4_phase][1];
                    fs4_phase = (fs4_phase + 1) % ARRAY_SIZE(fs4_samples);
                }
            }
            CHECK(bladerf_sync_tx(dev, samples, num_samples, NULL, 1000));
        }
    }

error:
    free(samples);
    if (overlay_win != NULL) {
        delwin(overlay_win);
    }
    delwin(main_win);
    endwin();

    // Restore original stderr
    dup2(stderr_copy, STDERR_FILENO);
    close(stderr_copy);
    close(pipefd[0]);

    return status;
}
