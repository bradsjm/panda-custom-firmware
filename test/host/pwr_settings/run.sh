#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the PWR settings codec (pwr_settings.c) with the shared codec readers
# (pd_settings_codec.c), cJSON, and the ESP-IDF stubs of the settings suite. Needs only gcc.
# Usage: test/host/pwr_settings/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
ROOT="$HERE/../../.."
PWR="$ROOT/products/pwr/main"
CORE="$ROOT/components/pd_common"
SET="$HERE/../settings"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -DPD_FAMILY_POWER=1 -I"$SET/stubs" -I"$CJSON" -I"$CORE" -I"$PWR" -I"$HERE/../pwr_common" -I"$COMMON/stubs" \
    "$HERE/test_pwr_settings.c" "$PWR/pwr_settings.c" "$CORE/pd_settings_codec.c" "$CJSON/cJSON.c" \
    -lm -o "$OUT/test_pwr_settings"
"$OUT/test_pwr_settings"
