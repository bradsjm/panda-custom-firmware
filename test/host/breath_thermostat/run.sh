#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the pure Breath thermostat tests: the 2 C on band, the 2 s minimum off, and the immediate release
# on a missing demand, a zero target, or an invalid or stale chamber. Needs only gcc.
# Usage: test/host/breath_thermostat/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_thermostat.c" "$BREATH/breath_thermostat.c" -lm -o "$OUT/test_breath_thermostat"
"$OUT/test_breath_thermostat"
