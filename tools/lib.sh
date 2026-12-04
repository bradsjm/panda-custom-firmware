#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Shared shell helpers for tools/*.sh and products/*/tools/*.sh. Source it, do not run it.
# It holds the helpers that are identical in every script that needs them, so the copies stay in one
# place: json_field (one string field from a JSON document on stdin), sha256_of (portable file hash),
# and ota_post (one POST of a file to /ota with the open-firmware headers, leaving body plus status
# in $RESPONSE). Product-specific stock detection, protocols, waits, and messages stay in the callers.
# It changes no shell options and starts no external work on its own.

# Reads one string field from a JSON document on stdin. Anything that is not a JSON object, or a field
# that is not a string, gives an empty line. Usage: json_field <name> (the name is $1).
json_field() { python3 -c '
import json, sys
try:
    value = json.load(sys.stdin).get(sys.argv[1])
except (ValueError, AttributeError):
    value = None
print(value if isinstance(value, str) else "")' "$1"; }

# Prints the SHA-256 of a file, in lowercase. macOS has shasum and no sha256sum.
sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
    else shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

# Posts one file to the open-firmware OTA endpoint of a host. Usage: ota_post <host> <file>.
# The response body and then the HTTP status code on the last line stay in $RESPONSE. A curl failure
# leaves $RESPONSE empty and returns the curl status. The caller reports the result: this helper prints
# nothing on its own.
ota_post() {
    RESPONSE=$(curl -sS -m 300 -w '\n%{http_code}' -X POST -H "OTA-Type: ota_fw" -H "Content-Type: application/octet-stream" \
        --data-binary @"$2" "http://$1/ota")
}
