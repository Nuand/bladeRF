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

CLI=("$@" --exec)
RESTORE=$("${CLI[@]}" 'print samplerate rx1; print samplerate tx1; print loopback; quit' | sed -n -e 's/^  \(RX1\|TX1\) sample rate: \([0-9]*\) \([0-9]*\)\/\([0-9]*\).*/set samplerate \1 \2 \3 \4;/p' -e 's/^  Loopback mode: \(.*\)$/set loopback \1;/p' | tr '\n' ' ')
TEST_DIR=$(mktemp -d)
trap '"${CLI[@]}" "$RESTORE quit" >/dev/null 2>&1; pwd >/dev/null; rm -rf -- "$TEST_DIR"' EXIT

for CASE in 8:1:20:20 16:1:20:20 8:1,2:19:38 16:1,2:19:38; do
    IFS=: read -r BITS CHANNELS RATE DELAY_PAIRS <<< "$CASE"
    if [[ "$BITS" == 8 ]]; then
        printf '\001\002\003\004\005\006\007\010' > "$TEST_DIR/input"
    else
        printf '\001\000\002\000\003\000\004\000\005\000\006\000\007\000\010\000' > "$TEST_DIR/input"
    fi
    cat "$TEST_DIR/input" > "$TEST_DIR/expected"
    dd if=/dev/zero bs=$((2 * BITS / 8)) count="$DELAY_PAIRS" status=none >> "$TEST_DIR/expected"
    cat "$TEST_DIR/input" >> "$TEST_DIR/expected"
    dd if=/dev/zero bs=$((2 * BITS / 8)) count=$((32768 - 8 - DELAY_PAIRS)) status=none >> "$TEST_DIR/expected"
    if ! "${CLI[@]}" \
        "set loopback firmware; set samplerate rx ${RATE}M; set samplerate tx ${RATE}M; set bitmode $BITS; rx config channel=$CHANNELS file=\"$TEST_DIR/actual\" n=32768 samples=32768 buffers=8 xfers=4 timeout=5s; rx start; tx config channel=$CHANNELS file=\"$TEST_DIR/input\" samples=32768 buffers=8 xfers=4 repeat=2 delay=1; tx start; rx wait; tx wait; quit" \
        > "$TEST_DIR/output" 2>&1; then
        cat "$TEST_DIR/output" >&2
        exit 1
    fi
    if ! cmp "$TEST_DIR/expected" "$TEST_DIR/actual"; then
        cat "$TEST_DIR/output" >&2
        exit 1
    fi
done
