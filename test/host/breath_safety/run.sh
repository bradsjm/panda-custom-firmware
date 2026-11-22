#!/usr/bin/env bash
# Builds and runs the pure Breath safety detector tests: cutoffs, staleness, sensor faults, foldback, failed heater,
# not-warming, welded suspicion, and fault-clear preconditions. Needs only gcc.
# Usage: test/host/breath_safety/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_safety.c" "$BREATH/breath_safety.c" -lm -o "$OUT/test_breath_safety"
"$OUT/test_breath_safety"
