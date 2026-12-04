#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the pure effect engine. Builds components/pd_common/pd_fx.c with the host gcc and runs it,
# under AddressSanitizer and UndefinedBehaviorSanitizer.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"
"$CC" $HOST_CFLAGS -Werror \
    -DPD_FAMILY_LIGHT=1 -I "$MAIN" -I "$HERE/stub" -I"$COMMON/stubs" \
    "$MAIN/pd_fx.c" "$HERE/test_fx.c" -o "$OUT/ps_fx_test"
"$OUT/ps_fx_test"
