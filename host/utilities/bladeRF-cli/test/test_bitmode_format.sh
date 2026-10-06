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

OUTPUT=$("$@" --exec 'set bitmode 8; rx config; tx config; set bitmode 16; rx config; tx config; set bitmode packed; rx config; tx config; rx config format=csv; tx config format=csv; set bitmode 8; rx config; tx config; set bitmode 16; rx config; tx config; quit')
FORMATS=$(printf '%s\n' "$OUTPUT" | sed -n 's/^  File format: //p')
EXPECTED=$(printf '%s\n' 'SC8 Q7, Binary' 'SC8 Q7, Binary' 'SC16 Q11, Binary' 'SC16 Q11, Binary' 'SC16 Q11, Binary' 'SC16 Q11, Binary' 'CSV' 'CSV' 'CSV' 'CSV')
if [[ "$FORMATS" != "$EXPECTED" ]]; then
    printf 'Expected:\n%s\nActual:\n%s\n' "$EXPECTED" "$FORMATS" >&2
    exit 1
fi
