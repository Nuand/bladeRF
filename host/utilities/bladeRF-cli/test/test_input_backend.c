/*
 * This file is part of the bladeRF project
 *
 * Copyright (C) 2026 Nuand LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <stdio.h>
#include <string.h>
#include "input_impl.h"

int main(void)
{
    FILE *file = tmpfile();
    int status = 1;
    char *line;
    char comment[CLI_MAX_LINE_LEN + 32];

    if (file == NULL) {
        return 1;
    }
    snprintf(comment, sizeof(comment), "#%*secho tail", CLI_MAX_LINE_LEN - 1, "");
    fprintf(file, "echo first\r\n%s\r\necho second\necho last", comment);
    rewind(file);
    if (input_init() != 0 || input_set_input(file) != 0) {
        goto out;
    }
    const char *expected[] = { "echo first", comment, "echo second", "echo last" };
    unsigned int i;
    for (i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        line = input_get_line(CLI_DEFAULT_PROMPT);
        if (line == NULL || strcmp(line, expected[i]) != 0) {
            if (line == NULL) {
                line = "EOF";
            }
            fprintf(stderr, "script line %u: expected '%s', got '%s'\n",
                    i + 1, expected[i], line);
            goto out;
        }
    }
    if (input_get_line(CLI_DEFAULT_PROMPT) != NULL) {
        fprintf(stderr, "script did not reach EOF\n");
        goto out;
    }
    status = 0;
out:
    input_deinit();
    fclose(file);
    return status;
}
