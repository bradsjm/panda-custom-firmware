#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for pd_settings.c, pd_settings_codec.c, and the shared printer settings built as a heater product
# (PD_FAMILY_HEATER=1): the defaults and document shape, the shared printer settings member, the heater settings
# member, and the refusal of every light, power, Touch, and probe root member. ESP-IDF headers are replaced by the
# small stubs in stubs/. cJSON is vendored in test/host/vendor/cjson. The product extension hooks come from the real
# products/breath/main/breath_ext.c.
# Usage: test/host/heater_settings/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
MAIN="$HERE/../../../components/pd_common"
# Breath product component: the real settings hooks.
PROD="$HERE/../../../products/breath/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -DPD_FAMILY_HEATER=1 -DCJSON_NESTING_LIMIT=16 -I"$HERE/stubs" -I"$CJSON" -I"$MAIN" -I"$PROD" -I"$COMMON/stubs" \
    "$HERE/test_heater_settings.c" "$PROD/breath_ext.c" "$PROD/breath_settings.c" "$PROD/breath_policy.c" "$MAIN/pd_settings_codec.c" "$MAIN/pd_printer_settings.c" "$MAIN/pd_printer_names.c" "$HERE/stubs/stubs.c" "$CJSON/cJSON.c" \
    -lm -o "$OUT/test_heater_settings"
"$OUT/test_heater_settings"
