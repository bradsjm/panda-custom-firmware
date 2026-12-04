#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for products/breath/main/breath_settings.c: every documented member and range, foreign-member refusal,
# migration clamps, JSON round-trip, change bits, and the 3072-byte record bound. cJSON is taken from test/host/vendor/cjson; the frozen enum names come from the pure breath_policy.c.
# Usage: test/host/breath_settings/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
PROD="$HERE/../../../products/breath/main"
VENDOR="$CJSON"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$VENDOR" -I"$PROD" -I"$COMMON" -I"$COMMON/stubs" \
    "$HERE/test_breath_settings.c" "$PROD/breath_settings.c" "$PROD/breath_policy.c" "$VENDOR/cJSON.c" \
    -lm -o "$OUT/test_breath_settings"
"$OUT/test_breath_settings"
