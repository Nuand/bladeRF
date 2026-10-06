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

for SERIAL in gggggggggggggggggggggggggggggggg 0123456789abcdef0123456789abcde; do
    OUTPUT=$("$@" exec "flash_image ignored.img serial=$SERIAL" 2>&1 || true)
    if [[ "$OUTPUT" != *"Serial number must be 32 hexadecimal digits"* ]]; then
        echo "$OUTPUT" >&2
        exit 1
    fi
done

OUTPUT=$("$@" exec 'flash_image ignored.img serial=0123456789aBcDeF0123456789AbCdEf' 2>&1 || true)
if [[ "$OUTPUT" == *"Serial number must"* ]] ||
   [[ "$OUTPUT" != *"A data input file is required"* ]]; then
    echo "$OUTPUT" >&2
    exit 1
fi
