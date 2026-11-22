#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the PWR meter logic and driver: HLW8110 frame codec, conversion vectors, per-field
# freshness, init retry, the energy counter modes, the stock 0x42 status word, the stock-facing telemetry gate, and
# the real pwr_meter.c step machine against a scripted UART device, including its non-blocking read deadline. Needs
# only gcc.
# Usage: test/host/pwr_meter/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PWR="$HERE/../../../products/pwr/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$HERE/stubs" -I"$PWR" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_meter.c" "$PWR/pwr_meter_logic.c" "$PWR/pwr_meter.c" "$HERE/stubs/uart_stub.c" -lm \
    -o "$OUT/test_pwr_meter"
"$OUT/test_pwr_meter"
