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
    oversample_options)
        "$2" -c 2 -h
        "$2" --channel=1 --help
        if "$2" -c 3 -h > "$COMPONENT_BUILD/invalid" 2>&1; then
            exit 1
        fi
        grep -F 'Channel must be 1 or 2' "$COMPONENT_BUILD/invalid"
        exit
        ;;
    matlab_bindings)
        octave=$2
        shift 2
        cd "$COMPONENT_BUILD"
        : > libbladeRF_thunk_glnxa64.so
        "$octave" -qfH --path "$COMPONENT_ROOT/host/libraries/libbladeRF_bindings/matlab" \
            "$COMPONENT_ROOT/host/libraries/libbladeRF_test/test_regression/test_matlab.m" "$@"
        exit
        ;;
    matlab_quick_tune)
        awk '
            /^fcns\./ && /bladerf_get_quick_tune/ { getters++; getter = $0 }
            /^fcns\./ && /bladerf_update_quick_tune/ {
                updates++
                sub(/bladerf_update_quick_tune/, "bladerf_get_quick_tune")
                update = $0
            }
            END {
                if (getters != 1 || updates != 1 || getter != update) {
                    print "MATLAB quick-tune getter and updater need matching signatures"
                    exit 1
                }
            }' "$COMPONENT_ROOT/host/libraries/libbladeRF_bindings/matlab/libbladeRF_proto.m"
        exit
        ;;
    windows_gain)
        cmake -S "$COMPONENT_ROOT/host/libraries/libbladeRF_test/test_dual_channel_gain" \
            -B "$COMPONENT_BUILD" -DMSVC=ON \
            -DCMAKE_DISABLE_FIND_PACKAGE_LibPThreadsWin32=ON
        exit
        ;;
    windows_wait)
        "${BLADERF_TEST_MINGW_CC:-x86_64-w64-mingw32-gcc}" \
            -Wall -Wextra -Werror -I "$COMPONENT_ROOT/host/common/include" \
            -x c - -o "$COMPONENT_BUILD/wait.exe" <<'EOF'
#include <stdio.h>
#include "thread.h"
int main(void)
{
    MUTEX lock;
    COND cond;
    MUTEX_INIT(&lock);
    (void)COND_INIT(&cond);
    MUTEX_LOCK(&lock);
    int status = COND_TIMED_WAIT(&cond, &lock, 1);
    MUTEX_UNLOCK(&lock);
    MUTEX_DESTROY(&lock);
    printf("Timed wait returned %d, expected %d\n", status, (int)THREAD_TIMEOUT);
    return status != THREAD_TIMEOUT;
}
EOF
        "${2:-wine}" "$COMPONENT_BUILD/wait.exe"
        exit
        ;;
    windows_headers)
        "${BLADERF_TEST_MINGW_CC:-x86_64-w64-mingw32-gcc}" \
            -Wall -Wextra -Werror -DNUAND_MODIFICATIONS=1 \
            -I "$COMPONENT_ROOT/host/common/include" \
            -I "$COMPONENT_ROOT/host/libraries/libbladeRF/include" \
            -I "${BLADERF_TEST_AD936X_DIR:?Set the generated AD9361 header directory}" \
            -fsyntax-only -x c - <<'EOF'
#include <libbladeRF.h>
#include <ad9361.h>
#include "thread.h"
_Static_assert(THREAD_TIMEOUT == ERROR_TIMEOUT,
               "SleepConditionVariableCS reports ERROR_TIMEOUT");
int main(void) { return NUM_TX_CLOCKS == 0; }
EOF
        exit
        ;;
    windows_imports)
        COMPONENT_CC=${BLADERF_TEST_MINGW_CC:-x86_64-w64-mingw32-gcc}
        "$COMPONENT_CC" -I "$COMPONENT_ROOT/host/libraries/libbladeRF/include" \
            -c "$COMPONENT_ROOT/host/libraries/libbladeRF_test/test_c/main.c" \
            -o "$COMPONENT_BUILD/consumer.o"
        "${BLADERF_TEST_MINGW_NM:-x86_64-w64-mingw32-nm}" \
            -u "$COMPONENT_BUILD/consumer.o" |
            awk '$NF ~ /^__imp__?bladerf_version$/ { found = 1 } END { exit !found }'
        for COMPONENT_DEFINE in BLADERF_STATIC BLADERF_DLL_EXPORTS; do
            "$COMPONENT_CC" -dM -E -D"$COMPONENT_DEFINE" \
                -I "$COMPONENT_ROOT/host/libraries/libbladeRF/include" \
                -include libbladeRF.h -x c /dev/null > "$COMPONENT_BUILD/macros"
            COMPONENT_EXPORT=$(sed -n 's/^#define API_EXPORT //p' "$COMPONENT_BUILD/macros")
            case "$COMPONENT_DEFINE:$COMPONENT_EXPORT" in
                BLADERF_STATIC:|BLADERF_DLL_EXPORTS:'__declspec(dllexport)') ;;
                *) printf 'Wrong export mode: %s\n' "$COMPONENT_EXPORT" >&2; exit 1 ;;
            esac
        done
        exit
        ;;
    windows_usb)
        cat > "$COMPONENT_BUILD/usb.cmake" <<'EOF'
cmake_minimum_required(VERSION 3.10...3.27)
set(CMAKE_SYSTEM_NAME Windows)
set(WIN32 TRUE)
set(CMAKE_COMPILER_IS_GNUCC TRUE)
set(CMAKE_CROSSCOMPILING TRUE)
set(CMAKE_DISABLE_FIND_PACKAGE_PkgConfig TRUE)
set(CMAKE_FIND_LIBRARY_PREFIXES lib)
set(CMAKE_FIND_LIBRARY_SUFFIXES .a)
set(LIBUSB_PATH "${SDK}" CACHE PATH "")
file(MAKE_DIRECTORY "${SDK}/include" "${SDK}/MinGW32/dll" "${SDK}/MinGW64/dll")
file(WRITE "${SDK}/include/libusb.h" "")
file(WRITE "${SDK}/MinGW32/dll/libusb-1.0.a" "")
file(WRITE "${SDK}/MinGW64/dll/libusb-1.0.a" "")
include("${MODULE}")
math(EXPR bits "${CMAKE_SIZEOF_VOID_P} * 8")
if(NOT LIBUSB_LIBRARIES STREQUAL "${SDK}/MinGW${bits}/dll/libusb-1.0.a")
    message(FATAL_ERROR "Wrong ${bits}-bit libusb: ${LIBUSB_LIBRARIES}")
endif()
EOF
        for COMPONENT_BYTES in 4 8; do
            cmake -D"CMAKE_SIZEOF_VOID_P=$COMPONENT_BYTES" \
                -D"SDK=$COMPONENT_BUILD/sdk" \
                -D"MODULE=$COMPONENT_ROOT/host/cmake/modules/FindLibUSB.cmake" \
                -P "$COMPONENT_BUILD/usb.cmake"
        done
        exit
        ;;
    patches)
        mkdir -p "$COMPONENT_BUILD/source"
        git -C "$COMPONENT_ROOT" archive HEAD |
            tar -x -C "$COMPONENT_BUILD/source"
        cmake -E copy "$COMPONENT_ROOT/host/common/thirdparty/ad936x/CMakeLists.txt" \
            "$COMPONENT_BUILD/source/host/common/thirdparty/ad936x/CMakeLists.txt"
        cmake -E copy_directory \
            "$COMPONENT_ROOT/thirdparty/analogdevicesinc/no-OS/ad9361/sw" \
            "$COMPONENT_BUILD/source/thirdparty/analogdevicesinc/no-OS/ad9361/sw"
        COMPONENT_ROOT="$COMPONENT_BUILD/source"
        export GIT_CONFIG_GLOBAL="$COMPONENT_BUILD/gitconfig"
        git config --file "$GIT_CONFIG_GLOBAL" apply.whitespace fix
        git config --file "$GIT_CONFIG_GLOBAL" core.whitespace indent-with-non-tab
        for COMPONENT_GIT_PATCH in OFF ON; do
            cmake -S "$COMPONENT_ROOT/host" \
                -B "$COMPONENT_BUILD/$COMPONENT_GIT_PATCH" \
                -DENABLE_FULL_HOST_BUILD=OFF -DBUILD_LIBBLADERF=ON \
                -DBUILD_DOCUMENTATION=OFF \
                -DCMAKE_DISABLE_FIND_PACKAGE_Patch="$COMPONENT_GIT_PATCH"
        done
        for COMPONENT_SOURCE in ad9361.c ad9361.h ad9361_api.c ad9361_api.h \
                                ad9361_conv.c common.h util.c util.h; do
            cmp "$COMPONENT_BUILD/OFF/common/thirdparty/ad936x/$COMPONENT_SOURCE" \
                "$COMPONENT_BUILD/ON/common/thirdparty/ad936x/$COMPONENT_SOURCE"
        done
        COMPONENT_HEADER="$COMPONENT_BUILD/OFF/common/thirdparty/ad936x/util.h"
        COMPONENT_FIRST_LINE=$(sed -n '1p' "$COMPONENT_HEADER")
        COMPONENT_CONTEXT=$(sed -n '2p' "$COMPONENT_HEADER")
        printf '%s\n' '' \
            'diff --git a/ad9361/sw/util.h b/ad9361/sw/util.h' \
            '--- a/ad9361/sw/util.h' '+++ b/ad9361/sw/util.h' \
            '@@ -1,2 +1,2 @@' "-$COMPONENT_FIRST_LINE" \
            "+$COMPONENT_FIRST_LINE BLADERF_PATCH_INPUT_CHANGED" \
            " $COMPONENT_CONTEXT" \
            >> "$COMPONENT_ROOT/thirdparty/analogdevicesinc/no-OS_local/patches/0006-0bba46e-compilefix.patch"
        for COMPONENT_GIT_PATCH in OFF ON; do
            cmake --build "$COMPONENT_BUILD/$COMPONENT_GIT_PATCH" --target ad936x \
                --parallel "${COMPONENT_JOBS:-4}"
            if ! grep -q BLADERF_PATCH_INPUT_CHANGED \
                "$COMPONENT_BUILD/$COMPONENT_GIT_PATCH/common/thirdparty/ad936x/util.h"; then
                printf 'FAIL: changed patch did not regenerate driver (git=%s)\n' \
                    "$COMPONENT_GIT_PATCH" >&2
                exit 1
            fi
        done
        printf 'PASS: both patch backends regenerate changed driver inputs\n'
        exit
        ;;
    timing)
        COMPONENT_TIMING_GATE=$(sed -n '/^    RBF=/,/^    echo ""/p' \
            "$COMPONENT_ROOT/hdl/quartus/build_bladerf.sh" | sed '/^    pushd /,/^    popd$/d')
        test -n "$COMPONENT_TIMING_GATE"
        cd "$COMPONENT_BUILD"
        mkdir output_files published
        printf 'new\n' > output_files/timing.rbf
        touch output_files/timing.fit.rpt output_files/timing.fit.summary
        COMPONENT_FAILURES=0
        for COMPONENT_CASE in valid negative missing_slack missing_summary pll loop loop_node \
                              missing_report empty_report clock_sync clock_sync_vector \
                              clock_sync_params tx_reset vendor_fifo unused_ip; do
            printf 'old\n' > published/timing.rbf
            printf 'Slack : 0.100\n' > "$COMPONENT_BUILD/timing.sta.summary"
            printf 'TimeQuest timing report\n' > "$COMPONENT_BUILD/timing.sta.rpt"
            cp timing.sta.* published/
            COMPONENT_EXPECTED=1
            case "$COMPONENT_CASE" in
                valid) COMPONENT_EXPECTED=0 ;;
                negative) printf 'Slack : -0.001\n' > "$COMPONENT_BUILD/timing.sta.summary" ;;
                missing_slack) : > "$COMPONENT_BUILD/timing.sta.summary" ;;
                pll) printf 'Critical Warning (332056): PLL cross checking found inconsistent PLL clock settings\n' >> "$COMPONENT_BUILD/timing.sta.rpt" ;;
                loop) printf 'Critical Warning (332081): Design contains combinational loop of 507 nodes.\n' >> "$COMPONENT_BUILD/timing.sta.rpt" ;;
                loop_node) printf 'Warning (332125): Found combinational loop containing node U_dsss|future.consecutive_ones\n' >> "$COMPONENT_BUILD/timing.sta.rpt" ;;
                clock_sync) printf 'Warning (332174): Ignored filter at qsta_default_script.tcl(1297): *clock_sync_logic|*_r* could not be matched with a register\n' >> "$COMPONENT_BUILD/timing.sta.rpt" ;;
                clock_sync_vector) printf 'Warning (332174): Ignored filter at qsta_default_script.tcl(1297): *clock_sync_logic_vector|*_r* could not be matched with a register\n' >> "$COMPONENT_BUILD/timing.sta.rpt" ;;
                clock_sync_params) printf 'Warning (332174): Ignored filter at qsta_default_script.tcl(1297): *clock_sync_params|*_r* could not be matched with a register\n' >> "$COMPONENT_BUILD/timing.sta.rpt" ;;
                tx_reset) printf 'Warning (332174): Ignored filter at bladerf.sdc(89): tx:U_tx|tx_sample_fifo|common_dcfifo|dffpipe_3dc:wraclr|dffe12a[0] could not be matched\n' >> "$COMPONENT_BUILD/timing.sta.rpt" ;;
                vendor_fifo)
                    COMPONENT_EXPECTED=0
                    printf 'Warning (332174): Ignored filter at qsta_default_script.tcl(1297): *ws_dgrp|dffpipe_jd9:dffpipe9|dffe10a* could not be matched\n' >> "$COMPONENT_BUILD/timing.sta.rpt"
                    ;;
                unused_ip)
                    COMPONENT_EXPECTED=0
                    printf 'Warning (20013): Ignored assignments for entity "fft64" -- entity does not exist in design\n' >> "$COMPONENT_BUILD/timing.sta.rpt"
                    ;;
                missing_summary) unlink "$COMPONENT_BUILD/timing.sta.summary" ;;
                missing_report) unlink "$COMPONENT_BUILD/timing.sta.rpt" ;;
                empty_report) : > "$COMPONENT_BUILD/timing.sta.rpt" ;;
            esac
            mv timing.sta.* output_files/
            COMPONENT_RESULT=0
            work_dir=. rev=timing BUILD_OUTPUT_DIR=published BUILD_NAME=timing \
                sh -ec "$COMPONENT_TIMING_GATE" \
                > "$COMPONENT_BUILD/$COMPONENT_CASE.log" 2>&1 || COMPONENT_RESULT=$?
            mv output_files/timing.sta.* .
            if [ "$COMPONENT_RESULT" -ne "$COMPONENT_EXPECTED" ]; then
                printf 'FAIL: timing case=%s exit=%s expected=%s\n' \
                    "$COMPONENT_CASE" "$COMPONENT_RESULT" "$COMPONENT_EXPECTED" >&2
                COMPONENT_FAILURES=$((COMPONENT_FAILURES + 1))
            fi
            COMPONENT_IMAGE=old
            if [ "$COMPONENT_EXPECTED" -eq 0 ]; then COMPONENT_IMAGE=new; fi
            if ! grep -qx "$COMPONENT_IMAGE" published/timing.rbf; then
                printf 'FAIL: timing case=%s expected %s image\n' "$COMPONENT_CASE" "$COMPONENT_IMAGE" >&2
                COMPONENT_FAILURES=$((COMPONENT_FAILURES + 1))
            fi
        done
        test "$COMPONENT_FAILURES" -eq 0
        printf 'PASS: timing report negative controls\n'
        "${BLADERF_TEST_TCLSH:-tclsh}" \
            "$COMPONENT_ROOT/host/test_fifo_timing.tcl" \
            "$COMPONENT_ROOT/hdl/quartus/check_fifo_timing.tcl" \
            "$COMPONENT_BUILD" \
            "$COMPONENT_ROOT/hdl/fpga/ip/altera/common_dcfifo/common_dcfifo.vhd"
        exit
        ;;
    all)
        COMPONENT_PREFIX="$COMPONENT_BUILD/install" \
            sh "$0" library
        export PKG_CONFIG_PATH="$COMPONENT_BUILD/install/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
        sh "$0" cli
        if [ -f "$COMPONENT_ROOT/host/utilities/bladeRF-fsk/c/CMakeLists.txt" ]; then
            COMPONENT_LIBDIR="$COMPONENT_BUILD/install/lib" sh "$0" fsk
        fi
        exit
        ;;
    cli)
        COMPONENT_OPTION=BUILD_BLADERF_CLI
        COMPONENT_TARGET=bladeRF-cli
        COMPONENT_FORBIDDEN='libbladerf_shared|bladeRF-update|bladeRF-power|bladeRF-fsk'
        ;;
    fsk)
        COMPONENT_OPTION=BUILD_BLADERF_FSK
        COMPONENT_TARGET=bladeRF-fsk
        COMPONENT_FORBIDDEN='libbladerf_shared|bladeRF-cli|bladeRF-update|bladeRF-power'
        ;;
    library_math)
        # Exercise platforms where finite classification calls into libm.
        cat > "$COMPONENT_BUILD/classify.h" <<'EOF'
#include <math.h>
#undef isfinite
#define isfinite(value) (fabs(value) < INFINITY)
EOF
        CFLAGS="${CFLAGS:-} -fno-builtin-fabs -include $COMPONENT_BUILD/classify.h" \
            LDFLAGS="${LDFLAGS:-} -Wl,-z,defs" sh "$0" library
        exit
        ;;
    library_no_tuning)
        BLADERF_TEST_REGRESSION=ON \
            CXXFLAGS="${CXXFLAGS:-} -UBLADERF_TEST_TUNING_MODE" sh "$0" library
        exit
        ;;
    library)
        COMPONENT_REGRESSION=${BLADERF_TEST_REGRESSION:-OFF}
        COMPONENT_OPTION=BUILD_LIBBLADERF
        COMPONENT_TARGET=libbladerf_shared
        COMPONENT_FORBIDDEN='bladeRF-cli|bladeRF-update|bladeRF-power|bladeRF-fsk'
        ;;
    *)
        printf 'Usage: %s {all|cli|fsk|library|library_math|library_no_tuning|windows_gain|windows_headers|windows_imports|windows_usb|patches|timing}\n' "$0" >&2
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

if [ "$COMPONENT_MODE" = fsk ] && [ -n "${COMPONENT_LIBDIR:-}" ]; then
    if ! grep -Fq "$COMPONENT_LIBDIR/" \
        "$COMPONENT_BUILD/utilities/bladeRF-fsk/c/CMakeFiles/bladeRF-fsk.dir/link.txt"; then
        printf 'FAIL: bladeRF-fsk ignored the libbladeRF pkg-config directory\n' >&2
        exit 1
    fi
fi

if [ "$COMPONENT_REGRESSION" = ON ]; then
    cmake --build "$COMPONENT_BUILD" --target libbladeRF_test_regression \
        --parallel "${COMPONENT_JOBS:-4}"
    cmake --build "$COMPONENT_BUILD" --parallel "${COMPONENT_JOBS:-4}"
    if [ -e "$COMPONENT_BUILD/shared-lo-gain.json" ]; then
        printf 'FAIL: default build ran the shared-LO gain tests\n' >&2
        exit 1
    fi
fi

if [ "$COMPONENT_MODE" = library ] && [ -n "${COMPONENT_PREFIX:-}" ]; then
    cmake --install "$COMPONENT_BUILD"
fi

printf 'PASS: %s component builds independently\n' "$COMPONENT_MODE"
