#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the Breath filter record: explicit 25-byte layout and cap, version, length, and
# checksum rejection, usage accounting and the 900 s gate, synchronous save and load through the NVS stub, missing
# versus corrupt records, a failed checkpoint that keeps the record dirty, a reset that keeps the old baseline until a
# save reports success, the disabled-idle checkpoint rule, and a literal 25-byte golden record with its CRC-32. Needs
# only gcc.
# Usage: test/host/breath_persist/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
CFLAGS=(-std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined)
gcc "${CFLAGS[@]}" -I"$BREATH" "$HERE/test_breath_persist.c" "$BREATH/breath_persist.c" -lm \
    -o "$OUT/test_breath_persist"
gcc "${CFLAGS[@]}" -I"$HERE/stubs" -I"$BREATH" "$HERE/test_breath_filter.c" "$BREATH/breath_persist.c" \
    "$BREATH/breath_store.c" "$HERE/stubs/stubs.c" -lm -o "$OUT/test_breath_filter"
"$OUT/test_breath_persist"
"$OUT/test_breath_filter"
