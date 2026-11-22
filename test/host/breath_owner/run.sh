#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the owner simulation tests: the fixed 60 s blower postrun, the 100 ms heater lease, a late
# ISR-off record that a renewed arm must not overwrite, the blower pre-run, the RAM fault model and the Off path,
# the printer reconnect wait, and the refusal of the probe output commands. The second binary drives the real
# breath_outputs_apply() and the real 1 ms deadline callback over GPIO, GPTimer, and register stubs. Needs only gcc.
# Usage: test/host/breath_owner/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -I"$BREATH" \
    "$HERE/test_breath_owner.c" "$BREATH/breath_control_logic.c" "$BREATH/breath_policy.c" \
    "$BREATH/breath_panel_logic.c" "$BREATH/breath_safety.c" "$BREATH/breath_thermostat.c" \
    "$BREATH/breath_sensor_logic.c" -lm \
    -o "$OUT/test_breath_owner"
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -I"$HERE/stubs" -I"$BREATH" \
    "$HERE/test_breath_apply.c" "$BREATH/breath_control_logic.c" "$BREATH/breath_policy.c" \
    "$BREATH/breath_panel_logic.c" "$BREATH/breath_safety.c" "$BREATH/breath_thermostat.c" \
    "$BREATH/breath_sensor_logic.c" \
    "$HERE/stubs/stubs.c" -lm -o "$OUT/test_breath_apply"
"$OUT/test_breath_owner"
"$OUT/test_breath_apply"
