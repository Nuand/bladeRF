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

set -u

SAMPLE_ERROR=$(
    "$@" --exec 'set samplerate rx1 61.440001M; quit' 2>&1
)

if [[ "$SAMPLE_ERROR" != \
      *"Invalid sample rate 61440001 Hz, allowable range is ["* ]] ||
   [[ "$SAMPLE_ERROR" == *"Invalid parameter provided"* ]] ||
   [[ "$SAMPLE_ERROR" == *"Description of set command"* ]]; then
    echo "$SAMPLE_ERROR" >&2
    exit 1
fi

BANDWIDTH_ERROR=$(
    "$@" --exec 'set bandwidth rx1 1; quit' 2>&1
)

if [[ "$BANDWIDTH_ERROR" != \
      *"Invalid bandwidth 1 Hz, allowable range is ["* ]] ||
   [[ "$BANDWIDTH_ERROR" == *"Invalid parameter provided"* ]] ||
   [[ "$BANDWIDTH_ERROR" == *"Description of set command"* ]]; then
    echo "$BANDWIDTH_ERROR" >&2
    exit 1
fi

SAMPLE_HELP=$(
    "$@" --exec 'set samplerate; quit' 2>&1
)

if [[ "$SAMPLE_HELP" == *"set samplerate 270833 1 3"* ]] ||
   [[ "$SAMPLE_HELP" != *"set samplerate tx 20M"* ]]; then
    echo "$SAMPLE_HELP" >&2
    exit 1
fi

SAMPLE_RESULT=$(
    "$@" --exec 'set samplerate rx1 20M; quit' 2>&1
)

if [[ "$SAMPLE_RESULT" != *"Range: ["* ]]; then
    echo "$SAMPLE_RESULT" >&2
    exit 1
fi

FRACTION_ERROR=$("$@" --exec 'set samplerate rx1 61440000 1 2; quit' 2>&1)
if [[ "$FRACTION_ERROR" != *"allowable range is ["* ]]; then
    echo "$FRACTION_ERROR" >&2
    exit 1
fi
