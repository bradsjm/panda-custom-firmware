#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests for the light engine: the output pipeline of pd_light.c and the
# pure policy of pd_light_logic.c, with the real pd_fx.c and pd_state.c.
# ESP-IDF headers and the LED strip driver are replaced by the small stubs in stubs/.
# Usage: test/host/light/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MAIN="$HERE/../../../components/pd_common"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -DPD_FAMILY_LIGHT -I"$HERE/stubs" -I"$MAIN" \
    "$HERE/test_light.c" "$MAIN/pd_light_logic.c" "$MAIN/pd_fx.c" "$MAIN/pd_state.c" "$HERE/stubs/stubs.c" \
    -lm -o "$OUT/test_light"
"$OUT/test_light"
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -DPD_FAMILY_LIGHT -I"$HERE/stubs" -I"$MAIN" \
    "$HERE/test_light_logic.c" "$MAIN/pd_light_logic.c" "$MAIN/pd_fx.c" "$MAIN/pd_state.c" "$HERE/stubs/stubs.c" \
    -lm -o "$OUT/test_light_logic"
"$OUT/test_light_logic"
