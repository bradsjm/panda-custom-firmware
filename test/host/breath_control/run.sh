#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure Breath probe state machine and request hub: every transition, the
# one-pulse rule, either-sensor faults, staleness, no deadline extension, the 30 s blower bound, stop and post-run
# behavior, OTA cancellation, expired requests, and completion-slot generations. There is no software temperature
# cutoff; the bonded thermal cutoff covers the element. Needs only gcc.
# Usage: test/host/breath_control/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_control.c" "$BREATH/breath_control_logic.c" "$BREATH/breath_probe_logic.c" "$BREATH/breath_policy.c" "$BREATH/breath_panel_logic.c" "$BREATH/breath_safety.c" "$BREATH/breath_thermostat.c" -lm \
    -o "$OUT/test_breath_control"
"$OUT/test_breath_control"
