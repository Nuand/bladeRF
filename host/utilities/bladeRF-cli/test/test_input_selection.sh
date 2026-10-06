#!/usr/bin/env bash
#
# This file is part of the bladeRF project
#
# Copyright (C) 2026 Nuand LLC
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

set -euo pipefail

SOURCE_ROOT=$(cd "$(dirname "$0")/../../../.." && pwd)
TEST_DIR=$(mktemp -d)
trap 'pwd >/dev/null; rm -rf -- "$TEST_DIR"' EXIT

cmake -S "$SOURCE_ROOT/host" -B "$TEST_DIR" -G 'Unix Makefiles' \
    -DENABLE_FULL_HOST_BUILD=OFF -DBUILD_LIBBLADERF=ON \
    -DBUILD_BLADERF_CLI=ON -DBUILD_BLADERF_POWER=ON \
    -DTEST_LIBBLADERF=OFF -DBUILD_DOCUMENTATION=OFF \
    -DINSTALL_UDEV_RULES=OFF -DINSTALL_SHELL_COMPLETIONS=OFF

FAILED=0
if grep -q 'LIBEDIT_FOUND:INTERNAL=TRUE' "$TEST_DIR/CMakeCache.txt" &&
   ! grep -Fq 'src/input/editline.c.o:' "$TEST_DIR/utilities/bladeRF-cli/CMakeFiles/bladeRF-cli.dir/build.make"; then
    echo 'FAIL: detected libedit was not selected by default' >&2
    FAILED=1
fi

cmake --build "$TEST_DIR" --target bladeRF-power --parallel 4
if grep -Eq '(^|[[:space:]])-lncurses([[:space:]]|$)' "$TEST_DIR/utilities/bladeRF-power/CMakeFiles/bladeRF-power.dir/link.txt"; then
    echo 'FAIL: bladeRF-power adds ncurses outside the selected Curses libraries' >&2
    FAILED=1
fi

if grep -q 'LIBTECLA_FOUND:INTERNAL=TRUE' "$TEST_DIR/CMakeCache.txt"; then
    cmake -S "$SOURCE_ROOT/host" -B "$TEST_DIR" -DENABLE_LIBTECLA=ON
    if ! grep -Fq 'src/input/tecla.c.o:' "$TEST_DIR/utilities/bladeRF-cli/CMakeFiles/bladeRF-cli.dir/build.make"; then
        echo 'FAIL: explicit libtecla selection was ignored' >&2
        FAILED=1
    fi
    if grep -q 'LIBEDIT_FOUND:INTERNAL=TRUE' "$TEST_DIR/CMakeCache.txt"; then
        cmake --build "$TEST_DIR" --target bladeRF-cli_test_editline --parallel 4
    fi
fi
exit "$FAILED"
