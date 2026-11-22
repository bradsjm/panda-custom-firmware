#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the pure boot-loop guard. Builds components/pd_common/pd_bootguard.c with the host gcc and runs it.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"
OUT="$(cd "$HERE/.." && pwd)/out"
CC="${CC:-gcc}"

mkdir -p "$OUT"
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror \
    -I "$MAIN" \
    "$MAIN/pd_bootguard.c" "$HERE/test_bootguard.c" -o "$OUT/bootguard_test"
"$OUT/bootguard_test"
