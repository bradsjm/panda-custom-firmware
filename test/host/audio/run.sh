#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the pure sound analysis. Builds components/pd_common/pd_audio_dsp.c with the host gcc and runs it.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"
OUT="$(cd "$HERE/.." && pwd)/out"
CC="${CC:-gcc}"

mkdir -p "$OUT"
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror \
    -I "$MAIN" \
    "$MAIN/pd_audio_dsp.c" "$HERE/test_audio_dsp.c" -o "$OUT/ps_audio_test"
"$OUT/ps_audio_test"
