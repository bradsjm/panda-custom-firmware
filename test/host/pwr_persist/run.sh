#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure PWR persistence logic: relay_last scheduling, the lockout record codec
# and generations, and the energy checkpoint rules, driven through the owner-loop simulator. Needs only gcc.
# Usage: test/host/pwr_persist/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PWR="$HERE/../../../products/pwr/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$PWR" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_persist.c" "$PWR/pwr_persist.c" "$PWR/pwr_control_logic.c" "$PWR/pwr_protect.c" \
    "$PWR/pwr_meter_logic.c" -lm -o "$OUT/test_pwr_persist"
"$OUT/test_pwr_persist"
