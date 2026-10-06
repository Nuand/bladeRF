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

if [ "$#" -eq 0 ]; then
    echo "Usage: $0 [valgrind options...] <bladeRF-cli_test_input>" >&2
    exit 2
fi

TEST_DIR=$(mktemp -d /tmp/bladerf-comments-XXXXXX)
trap 'pwd >/dev/null; rm -rf -- "$TEST_DIR"' EXIT

if [[ $1 == --error-lines ]]; then
    shift
    for line in 1 4; do
        : > "$TEST_DIR/script"
        for ((i=1; i<line; i++)); do echo '# comment' >> "$TEST_DIR/script"; done
        echo invalid-command >> "$TEST_DIR/script"
        if (cd "$TEST_DIR" && "$@" script script) >"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr"; then
            exit 1
        fi
        grep -F "Unrecognized command (script:$line): invalid-command" "$TEST_DIR/stderr"
        printf 'run script\nquit\n' | (cd "$TEST_DIR" && "$@" stdin) \
            >"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr"
        grep -F "Unrecognized command (script:$line): invalid-command" "$TEST_DIR/stderr"
    done
    exit 0
fi

cat > "$TEST_DIR/input" <<'EOF'
echo inline # ; issue1106_invalid
# ; issue1106_invalid " '
; # ; issue1106_invalid
echo plain # no delimiter
echo before1; echo before2 # ; issue1106_invalid
; ; echo leading;; echo trailing;
echo "double # ; literal"; echo double_next
echo 'single # ; literal'; echo single_next
echo "apostrophe ' # ; literal"; echo apostrophe_next
echo 'doublequote " # ; literal'; echo doublequote_next
echo embedded#hash; echo embedded_next
echo "joined"#hash; echo joined_next
echo '#quoted'#hash; echo quoted_next
echo end # "'; issue1106_invalid
echo "#prefix";# ; issue1106_invalid
EOF
printf 'echo tab\t# ; issue1106_invalid\nquit\n' >> "$TEST_DIR/input"

cat > "$TEST_DIR/expected" <<'EOF'
inline
plain
before1
before2
leading
trailing
double # ; literal
double_next
single # ; literal
single_next
apostrophe ' # ; literal
apostrophe_next
doublequote " # ; literal
doublequote_next
embedded#hash
embedded_next
joined#hash
joined_next
#quoted#hash
quoted_next
end
#prefix
tab
EOF

EXEC_ARGS=()
while IFS= read -r LINE; do
    EXEC_ARGS+=("$LINE")
done < "$TEST_DIR/input"

for MODE in script exec stdin; do
    ARGS=()
    case "$MODE" in
        script) ARGS=("$TEST_DIR/input");;
        exec) ARGS=("${EXEC_ARGS[@]}");;
    esac
    "$@" "$MODE" "${ARGS[@]}" < "$TEST_DIR/input" \
        > "$TEST_DIR/stdout" 2> "$TEST_DIR/stderr"
    sed 's/bladeRF> //g' "$TEST_DIR/stdout" > "$TEST_DIR/actual"
    if ! diff -u "$TEST_DIR/expected" "$TEST_DIR/actual"; then
        cat "$TEST_DIR/stderr" >&2
        echo "FAIL: $MODE comments and quoted delimiters" >&2
        exit 1
    fi
    if grep -Eq 'Unrecognized command|unterminated quote|Error \(' \
        "$TEST_DIR/stderr"; then
        cat "$TEST_DIR/stderr" >&2
        exit 1
    fi
    echo "PASS: $MODE comments and quoted delimiters"
done
