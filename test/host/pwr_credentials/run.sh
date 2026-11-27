#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the power-family settings store seams: the atomic empty-network save, the always-
# replacing credential write, and the explicit countdown duration-write notification. It compiles pd_settings.c with
# PD_FAMILY_POWER, the PWR settings codec, and the ESP-IDF stubs of the settings suite. The writer lock is a real
# mutex, so the empty-network test can insert another writer before the save takes the lock. Needs only gcc.
# Usage: test/host/pwr_credentials/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$HERE/../../.."
PWR="$ROOT/products/pwr/main"
CORE="$ROOT/components/pd_common"
SET="$HERE/../settings"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DPD_FAMILY_POWER=1 -I"$HERE/stubs" -I"$SET/stubs" -I"$SET/vendor" -I"$CORE" -I"$PWR" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_credentials.c" "$CORE/pd_settings.c" "$CORE/pd_settings_codec.c" "$CORE/pd_state.c" \
    "$PWR/pwr_settings.c" "$SET/stubs/stubs.c" "$HERE/stubs/semphr_test.c" "$SET/vendor/cJSON.c" -pthread \
    -lm -o "$OUT/test_pwr_credentials"
"$OUT/test_pwr_credentials"
