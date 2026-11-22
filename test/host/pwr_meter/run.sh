#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure PWR meter logic: HLW8110 frame codec, conversion vectors, per-field
# freshness, init retry, and the energy counter modes. Needs only gcc.
# Usage: test/host/pwr_meter/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PWR="$HERE/../../../products/pwr/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$PWR" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_meter.c" "$PWR/pwr_meter_logic.c" -lm -o "$OUT/test_pwr_meter"
"$OUT/test_pwr_meter"
