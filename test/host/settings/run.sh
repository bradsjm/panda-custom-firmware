#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests for pd_settings.c, the printer name tables (pd_printer_names.c), and the pd_state.c event log.
# ESP-IDF headers are replaced by the small stubs in stubs/. cJSON is vendored in test/host/vendor/cjson.
# Usage: test/host/settings/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
MAIN="$HERE/../../../components/pd_common"
PRODUCTS="$HERE/../../../products"
# The firmware sets the cJSON nesting limit as a build property of each product. Read that value from the product build
# files, so this suite compiles the parser with the same limit as the firmware instead of a copy of the number. The
# suite fails when a product omits the property, when a product sets two different values, or when the products
# disagree. A commented-out line does not count, because CMake ignores it too.
LIMITS=""
for product_cmake in "$PRODUCTS"/*/CMakeLists.txt; do
    values="$(grep -vE '^[[:space:]]*#' "$product_cmake" 2>/dev/null | grep -oE -- '-DCJSON_NESTING_LIMIT=[0-9]+' | sed 's/.*=//' | sort -u || true)"
    if [ -z "$values" ]; then
        echo "settings suite: $product_cmake does not set CJSON_NESTING_LIMIT" >&2
        exit 1
    fi
    if [ "$(printf '%s\n' "$values" | wc -l)" -ne 1 ]; then
        echo "settings suite: $product_cmake sets CJSON_NESTING_LIMIT more than once: $(echo $values)" >&2
        exit 1
    fi
    LIMITS="$LIMITS$values"$'\n'
done
LIMITS="$(printf '%s' "$LIMITS" | sort -u)"
if [ "$(printf '%s\n' "$LIMITS" | wc -l)" -ne 1 ]; then
    echo "settings suite: the products disagree on CJSON_NESTING_LIMIT: $(echo $LIMITS)" >&2
    exit 1
fi
# Use the broker headers only for the HA handler. Drop its uncalled network and task code.
"$CC" $HOST_CFLAGS -Wno-unused-function -ffunction-sections -DPD_FAMILY_LIGHT=1 \
    -I"$HERE/../pwr_ha/stubs" -I"$CJSON" -I"$MAIN" -I"$COMMON/stubs" \
    -c "$HERE/ha_restart.c" -o "$OUT/ha_restart.o"
"$CC" $HOST_CFLAGS -Wno-unused-function -Wl,--gc-sections "$OUT/ha_restart.o" \
    -DPD_FAMILY_LIGHT=1 "-DCJSON_NESTING_LIMIT=$LIMITS" -I"$HERE/stubs" -I"$CJSON" -I"$MAIN" -I"$COMMON/stubs" \
    "$HERE/test_settings.c" "$MAIN/pd_state.c" "$MAIN/pd_settings_codec.c" "$MAIN/pd_light_settings.c" "$MAIN/pd_light_names.c" "$MAIN/pd_printer_names.c" "$MAIN/pd_printer_settings.c" "$HERE/stubs/stubs.c" "$CJSON/cJSON.c" \
    -lm -o "$OUT/test_settings"
"$OUT/test_settings"
