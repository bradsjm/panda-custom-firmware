#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the pure sound analysis. Builds components/pd_common/pd_audio_dsp.c with the host gcc and runs it.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"

"$CC" $HOST_CFLAGS -Werror \
    -I "$MAIN" -I"$COMMON/stubs" \
    "$MAIN/pd_audio_dsp.c" "$HERE/test_audio_dsp.c" -o "$OUT/ps_audio_test"
"$OUT/ps_audio_test"
