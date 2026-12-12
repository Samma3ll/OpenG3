#!/usr/bin/env sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 OpenG3 contributors
# Build and run host-side unit & shared-library lifecycle tests for mod_analog.
set -eu

DIR=$(cd "$(dirname "$0")" && pwd)
CC="${CC:-cc}"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

CFLAGS="-std=c11 -O2 -Wall -Wextra -Werror"

echo "[analog-test] building host mod_analog_host.so..."
"$CC" $CFLAGS -shared -fPIC -DOPENG3_ANALOG_HOST_TEST \
    -o "$TMP/mod_analog_host.so" \
    "$DIR/mod.c" "$DIR/analog_core.c" "$DIR/odji_adapter.c" -ldl

echo "[analog-test] building test_analog..."
"$CC" $CFLAGS \
    -o "$TMP/test_analog" \
    "$DIR/test_analog.c" "$DIR/analog_core.c" "$DIR/odji_adapter.c" -ldl

echo "[analog-test] running test_analog..."
"$TMP/test_analog" "$TMP/mod_analog_host.so"
