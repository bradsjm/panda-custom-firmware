#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host test of the pure PWR button logic: debounce and the gesture classifier.
# Needs only gcc.
# Usage: test/host/pwr_button/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PWR="$HERE/../../../products/pwr/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$PWR" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_button.c" "$PWR/pwr_button_logic.c" -lm -o "$OUT/test_pwr_button"
"$OUT/test_pwr_button"
