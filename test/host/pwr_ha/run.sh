#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the power Home Assistant parts in pwr_ha.c: the 30 discovery components with the
# additive pause button and the full-u32 duration number, the finite inbound topic list, the exact start/pause/cancel
# owner routes with no duration resend, the retained-command refusal, and the settings number patch and its rejections.
# The suite compiles the shipped pd_ha.c, so the topic and unique-id builders, the payload matcher, and the inbound
# dispatcher are the real code; the extension is linked against fakes of the settings store, the owner seams, the
# broker client, and FreeRTOS. The linker keeps only the core functions that the tests reach. Needs only gcc.
# Usage: test/host/pwr_ha/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
PWR="$HERE/../../../products/pwr/main"
CORE="$HERE/../../../components/pd_common"
"$CC" $HOST_CFLAGS -Wno-unused-function -ffunction-sections \
    -DPD_FAMILY_POWER=1 -I"$HERE/stubs" -I"$CJSON" -I"$PWR" -I"$CORE" -I"$HERE/../pwr_common" -I"$COMMON/stubs" \
    "$HERE/test_pwr_ha.c" "$PWR/pwr_ha.c" "$HERE/stubs/stubs.c" "$CJSON/cJSON.c" \
    -Wl,--gc-sections -lm -o "$OUT/test_pwr_ha"
"$OUT/test_pwr_ha"
