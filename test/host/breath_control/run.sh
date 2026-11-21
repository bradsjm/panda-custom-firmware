#!/usr/bin/env bash
# Builds and runs the host tests of the pure Breath output state machine and request hub: every transition, the
# one-pulse rule, the 80 C boundary, either-sensor faults, staleness, no deadline extension, the 30 s blower bound,
# stop and post-run behavior, OTA cancellation, expired requests, and completion-slot generations. Needs only gcc.
# Usage: test/host/breath_control/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_control.c" "$BREATH/breath_control_logic.c" "$BREATH/breath_probe_logic.c" -lm \
    -o "$OUT/test_breath_control"
"$OUT/test_breath_control"
