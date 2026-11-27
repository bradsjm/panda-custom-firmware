#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure Panda Touch link logic and the real pwr_touch.c adapter: the independent
# length AA codec and both dispatch tables, the magic-only envelope, the R1 to R7 receive matrix, the S1 to S7 send
# matrix and local unbind, the bind sweep and hello round, the ten-second loss and probes, the deferred immutable
# status queue, the 3 x 5 s retries, all 60 status bytes, and the version 2 record with version 1 read. The adapter is
# included by the test source, so each adapter test resets its file-scope state and the stub globals and passes alone.
# It is compiled against host stubs at the ESP-NOW, NVS, clock, Wi-Fi, settings, and network-status boundaries.
# Needs only gcc.
# Usage: test/host/pwr_touch/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PWR="$HERE/../../../products/pwr/main"
CORE="$HERE/../../../components/pd_common"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DPD_FAMILY_POWER=1 -I"$HERE/stubs" -I"$PWR" -I"$CORE" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_touch.c" "$PWR/pwr_touch_logic.c" "$HERE/stubs/stubs.c" \
    -lm -o "$OUT/test_pwr_touch"
"$OUT/test_pwr_touch"
