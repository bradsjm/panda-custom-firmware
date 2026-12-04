#!/bin/sh
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Shared host-test compiler setup. Every test/host/*/run.sh sources this file
# right after it sets HERE (or changes to its own directory for the POSIX sh
# suites). It pins the compiler and the strict flags that AGENTS.md requires,
# and it creates the suite output directory when the caller did not set one.
# Suites keep their own extra flags (-Werror, -Wno-*, -D, -I) after $HOST_CFLAGS.
: "${CC:=gcc}"
# Common host compiler flags: the gnu11 standard that the suites use, debug
# info, all warnings, and failing AddressSanitizer and UndefinedBehaviorSanitizer.
HOST_CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined"
# Shared output directory: one fresh temporary directory per suite run.
if [ -z "${OUT:-}" ]; then
    OUT="$(mktemp -d)"
    trap 'rm -rf "$OUT"' EXIT
fi
