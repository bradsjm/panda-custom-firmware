#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Runs every host suite and the offline tool tests, then prints one pass/fail
# line per suite. Exits nonzero when any suite fails.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PASS=0
FAIL=0
for suite in "$HERE"/host/*/run.sh; do
    name="$(basename "$(dirname "$suite")")"
    if out="$(bash "$suite" 2>&1)"; then
        echo "ok   $name"
        PASS=$((PASS + 1))
    else
        echo "FAIL $name"
        printf '%s\n' "$out"
        FAIL=$((FAIL + 1))
    fi
done
if out="$(bash "$HERE/tools/run.sh" 2>&1)"; then
    echo "ok   tools"
    PASS=$((PASS + 1))
else
    echo "FAIL tools"
    printf '%s\n' "$out"
    FAIL=$((FAIL + 1))
fi
echo "passed: $PASS, failed: $FAIL"
[ "$FAIL" -eq 0 ]
