#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the project check of POST /ota: own project and stock project accepted, other projects refused.
# Builds components/pd_common/pd_ota_check.c with the host gcc.
# The last case reads the real image build/status/panda_status_open.bin when it exists.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"

"$CC" $HOST_CFLAGS -Werror \
    -I "$MAIN" -I"$COMMON/stubs" \
    "$MAIN/pd_ota_check.c" "$HERE/test_ota.c" -o "$OUT/ota_test"
"$OUT/ota_test" "$HERE/../../../build/status/panda_status_open.bin"
