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

#include <err.h>
#include <stdlib.h>
#include <unistd.h>

#include "devices.h"
#include "devices_rfic.h"

/* PARIS in dot units. Negative entries are the spaces after each mark. */
static const int paris[] = {
    1, -1, 3, -1, 3, -1, 1, -3,
    1, -1, 3, -3,
    1, -1, 3, -1, 1, -3,
    1, -1, 1, -3,
    1, -1, 1, -1, 1, -7
};
static unsigned int count, phase, duration;
static uint64_t gap_us;
static bool cleared, in_gap;

void foxhunt_write(uint32_t base, uint32_t offset, uint32_t value)
{
    if (base != TONE_GENERATOR_0_BASE) {
        return;
    }
    if (offset == 4) {
        phase = value;
    } else if (offset == 8) {
        duration = value;
    } else if (offset != 0) {
        errx(1, "Unexpected tone register offset %u", offset);
    } else if (!cleared) {
        if (value != 2) {
            errx(1, "First tone queue command must clear the FIFO");
        }
        cleared = true;
    } else {
        unsigned int expected_phase = 0;
        unsigned int expected_duration = 1536000;
        if (count > 0 && count <= 2 * ARRAY_SIZE(paris)) {
            int dots = paris[(count - 1) % ARRAY_SIZE(paris)];
            expected_phase = dots > 0 ? 5 : 0;
            expected_duration = abs(dots) * 368640;
        }
        if (value != 1 || phase != expected_phase || duration != expected_duration) {
            errx(1, "Tone %u: expected append, phase %u, %u clocks; got %u, %u, %u",
                 count, expected_phase, expected_duration, value, phase, duration);
        }
        ++count;
    }
}

uint64_t alt_nticks(void)
{
    return UINT32_MAX - 5ull + gap_us / 1000;
}

uint32_t alt_ticks_per_second(void)
{
    return 1000;
}

int usleep(useconds_t us)
{
    if (in_gap) {
        gap_us += (uint64_t)us * 14 / 10;
        if (gap_us >= 10001400) {
            errx(1, "Repeat gap exceeded 10 s plus one polling interval");
        }
    }
    return 0;
}

void ad56x1_vctcxo_trim_dac_write(uint16_t value)
{
    (void)value;
}

bool rfic_command_write_immed(bladerf_rfic_command command,
                              bladerf_channel channel, uint64_t value)
{
    if (command == BLADERF_RFIC_COMMAND_ENABLE && channel == BLADERF_CHANNEL_TX(0)) {
        if (!value) {
            in_gap = true;
        } else if (in_gap) {
            if (count != 2 * ARRAY_SIZE(paris) + 2 || gap_us < 10000000) {
                errx(1, "Expected PARIS PARIS at 5 WPM and a 10 s RF-off gap");
            }
            exit(0);
        }
    }
    return true;
}

int foxhunt_main(void);

int main(void)
{
    alarm(5);
    foxhunt_main();
    errx(1, "Firmware returned before its second message");
}
