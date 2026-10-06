#!/bin/sh
#
# This file is part of the bladeRF project:
#   http://www.github.com/nuand/bladeRF
#
# Copyright (C) 2026 Nuand LLC
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

set -eu

COMPONENT_ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
COMPONENT_BUILD=$(mktemp -d /tmp/bladerf-component-test-XXXXXX)
COMPONENT_MODE=${1:-all}
COMPONENT_REGRESSION=OFF

trap 'pwd >/dev/null; cmake -E remove_directory "$COMPONENT_BUILD"' EXIT HUP INT TERM

case "$COMPONENT_MODE" in
    all)
        COMPONENT_PREFIX="$COMPONENT_BUILD/install" \
            sh "$0" library
        PKG_CONFIG_PATH="$COMPONENT_BUILD/install/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}" \
            sh "$0" cli
        exit
        ;;
    cli)
        COMPONENT_OPTION=BUILD_BLADERF_CLI
        COMPONENT_TARGET=bladeRF-cli
        COMPONENT_FORBIDDEN='libbladerf_shared|bladeRF-update|bladeRF-power|bladeRF-fsk'
        ;;
    library)
        COMPONENT_REGRESSION=${BLADERF_TEST_REGRESSION:-OFF}
        COMPONENT_OPTION=BUILD_LIBBLADERF
        COMPONENT_TARGET=libbladerf_shared
        COMPONENT_FORBIDDEN='bladeRF-cli|bladeRF-update|bladeRF-power|bladeRF-fsk'
        ;;
    *)
        printf 'Usage: %s {cli|library}\n' "$0" >&2
        exit 2
        ;;
esac

cmake -S "$COMPONENT_ROOT/host" -B "$COMPONENT_BUILD" \
    -DENABLE_FULL_HOST_BUILD=OFF \
    -D"$COMPONENT_OPTION"=ON \
    -DTEST_LIBBLADERF="$COMPONENT_REGRESSION" \
    -DTEST_REGRESSION="$COMPONENT_REGRESSION" \
    -DINSTALL_GTEST=OFF \
    -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="${BLADERF_TEST_GTEST:-}" \
    -DFETCHCONTENT_SOURCE_DIR_ABSEIL="${BLADERF_TEST_ABSEIL:-}" \
    -DBUILD_DOCUMENTATION=OFF \
    -DINSTALL_UDEV_RULES=OFF \
    -DINSTALL_SHELL_COMPLETIONS=OFF \
    -DCMAKE_INSTALL_PREFIX="${COMPONENT_PREFIX:-$COMPONENT_BUILD/install}" \
    -DCMAKE_INSTALL_LIBDIR=lib

COMPONENT_TARGETS=$(cmake --build "$COMPONENT_BUILD" --target help)

if ! printf '%s\n' "$COMPONENT_TARGETS" |
    grep -Eq "^\.\.\. $COMPONENT_TARGET$"
then
    printf 'FAIL: missing %s target\n' "$COMPONENT_TARGET" >&2
    exit 1
fi

if printf '%s\n' "$COMPONENT_TARGETS" |
    grep -Eq "^\.\.\. ($COMPONENT_FORBIDDEN)$"
then
    printf '%s\n' "$COMPONENT_TARGETS" >&2
    printf 'FAIL: unrelated host targets remain enabled\n' >&2
    exit 1
fi

cmake --build "$COMPONENT_BUILD" --target "$COMPONENT_TARGET" \
    --parallel "${COMPONENT_JOBS:-4}"

if [ "$COMPONENT_REGRESSION" = ON ]; then
    cmake --build "$COMPONENT_BUILD" --target libbladeRF_test_regression \
        --parallel "${COMPONENT_JOBS:-4}"
fi

if [ "$COMPONENT_MODE" = library ] && [ -n "${COMPONENT_PREFIX:-}" ]; then
    cmake --install "$COMPONENT_BUILD"
fi

printf 'PASS: %s component builds independently\n' "$COMPONENT_MODE"
