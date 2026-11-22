#!/usr/bin/env bash
# Builds and runs the pure Breath thermostat tests: one-second means, slope, predicted overshoot, 2 C on band, 2 s
# minimum off, and 74/68 C element foldback. Needs only gcc.
# Usage: test/host/breath_thermostat/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_thermostat.c" "$BREATH/breath_thermostat.c" -lm -o "$OUT/test_breath_thermostat"
"$OUT/test_breath_thermostat"
