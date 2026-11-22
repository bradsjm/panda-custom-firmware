#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Returns a Panda Breath that runs the open probe firmware to the published stock firmware V1.0.4 over the network.
# It downloads the pinned stock image, checks its SHA-256 and its image header before any device request, requires
# /api/info of the open project on esp32c3, requires a readable probe partition report with the expected app-slot
# layout and no active output test, and sends the image to POST /ota exactly once.
# The script follows no redirect, never repeats an upload, and never contacts the PWR.
# EXPERIMENTAL: existing is not authorizing. Read products/breath/install/INSTALL.md first.
# Usage: tools/restore-stock.sh breath [host]
#        This is the product-local script behind that command. The host defaults to DEFAULT_HOST in
#        products/breath/product.conf.
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT (the ESP-IDF project of this firmware), VERSION, and DEFAULT_HOST from products/breath/.
product_load breath || exit 1
[ "$#" -le 1 ] || { echo "Usage: tools/restore-stock.sh $PRODUCT [host]"; exit 1; }
# Device host name or IPv4 address, with an optional port.
HOST="${1:-$DEFAULT_HOST}"
# Safe host: a host name or IPv4 address with an optional port.
RE_HOST='^[A-Za-z0-9][A-Za-z0-9.-]*(:[0-9]{1,5})?$'
[[ "$HOST" =~ $RE_HOST ]] || { echo "ERROR: '$HOST' is not a host name or IPv4 address"; exit 1; }
# Published stock image V1.0.4 in the BIGTREETECH repository. The hash and identity are in docs/hardware-breath.md.
STOCK_URL="https://raw.githubusercontent.com/bigtreetech/Panda_Breath/76642ab/Firmware/1.0.4/panda_breath_v1.0.4.bin"
# SHA-256 of that image. It is checked before any device request.
STOCK_SHA="8123e670122723dd5b9596526923dcaa22b881553d1212be8f6d018f692fd694"
# Project name inside the stock image.
STOCK_PROJECT="panda_breath"
# Largest accepted image: the app slot size of the stock table (0x1E0000, 1966080 bytes).
MAX_IMAGE_BYTES=1966080
# Upload limit in seconds.
UPLOAD_SECONDS=300
# Length of the wait for stock firmware after the upload, in seconds.
WAIT_SECONDS=300
# Seconds between two stock identity checks.
POLL_SECONDS=5
# Script that checks the image header, size, checksums, and project.
CHECK="$PDIR/tools/image_check.py"
# Script that recognizes stock firmware with bounded GET requests only.
PROBE="$PDIR/tools/stock_probe.py"

# Temporary file for the downloaded image. It is removed when the script exits or stops on a signal.
TMP=$(mktemp "${TMPDIR:-/tmp}/panda-breath-stock.XXXXXX")
trap 'rm -f "$TMP"' EXIT
# Message for an interrupted run. The upload cannot be undone by this script, and the script never repeats it.
SENT=0
interrupted() {
    echo
    if [ "$SENT" -eq 1 ]; then
        echo "INTERRUPTED. The upload may be partial or complete. The script did not restart the device and will not repeat the upload."
        echo "Check http://$HOST/api/info and http://$HOST/ for the stock firmware."
    else
        echo "INTERRUPTED before the upload. Nothing was sent."
    fi
    exit "$1"
}
trap 'interrupted 130' INT
trap 'interrupted 143' TERM

echo "downloading the stock V1.0.4 image ..."
curl -fsS --proto '=https' -m 300 -o "$TMP" "$STOCK_URL" || { echo "ERROR: cannot download $STOCK_URL"; exit 1; }

# Prints the SHA-256 of a file, in lowercase. macOS has shasum and no sha256sum.
sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
    else shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

# SHA-256 of the downloaded image, compared with the pinned stock hash before any device request.
ACTUAL_SHA=$(sha256_of "$TMP")
if [ "$ACTUAL_SHA" != "$STOCK_SHA" ]; then
    echo "ERROR: the image has SHA-256 $ACTUAL_SHA, expected $STOCK_SHA. Download it again."
    exit 1
fi
# Chip, revision range, flash setting, size, checksums, trailing data, and project, before any device request.
HEADER=$(python3 "$CHECK" "$TMP" "$STOCK_PROJECT" "$MAX_IMAGE_BYTES") || { echo "$HEADER"; exit 1; }
IFS=$'\t' read -r IMG_SIZE IMG_PROJECT IMG_VERSION IMG_BUILD <<<"$HEADER"
echo "image:  stock $IMG_PROJECT built $IMG_BUILD, $IMG_SIZE bytes, verified (sha256 and image header ok)"

# Reads one string field from a JSON document on stdin. Anything that is not a JSON object gives an empty field.
json_field() { python3 -c '
import json, sys
try:
    value = json.load(sys.stdin).get(sys.argv[1])
except (ValueError, AttributeError):
    value = None
print(value if isinstance(value, str) else "")' "$1"; }

# Device identity before the upload. Only the open firmware answers /api/info.
INFO=$(curl -fsS -m 10 "http://$HOST/api/info") || { echo "ERROR: http://$HOST/api/info did not answer. This script needs the open firmware."; exit 1; }
DEV_PROJECT=$(json_field project <<<"$INFO"); DEV_CHIP=$(json_field chip <<<"$INFO")
echo "device: $DEV_PROJECT $(json_field version <<<"$INFO") on $(json_field running <<<"$INFO"), chip $DEV_CHIP"
if [ "$DEV_PROJECT" != "$PROJECT" ]; then
    echo "ERROR: the device runs '$DEV_PROJECT', the script needs $PROJECT. Nothing was sent."
    exit 1
fi
if [ "$DEV_CHIP" != "esp32c3" ]; then
    echo "ERROR: the device reports chip '$DEV_CHIP', the stock image is for esp32c3. Nothing was sent."
    exit 1
fi

# Checks the probe report on stdin. It prints one fixed word: ok, unreadable, bad-layout, or busy.
# The expected app-slot layout is app0 at 0x10000 with 0x1E0000 bytes and app1 at 0x1F0000 with 0x1E0000 bytes.
probe_verdict() { python3 -c '
import json, sys
try:
    document = json.load(sys.stdin)
except ValueError:
    print("unreadable"); sys.exit(2)
if not isinstance(document, dict):
    print("unreadable"); sys.exit(2)
boot = document.get("boot") or {}
table = boot.get("partition_table") or {}
entries = table.get("entries") if isinstance(table.get("entries"), list) else []
if table.get("error") is not None or table.get("matches_expected") is not True:
    print("bad-layout"); sys.exit(2)
slots = {(entry.get("offset"), entry.get("size")) for entry in entries
         if isinstance(entry, dict) and entry.get("type") == 0}
if (0x10000, 0x1E0000) not in slots or (0x1F0000, 0x1E0000) not in slots:
    print("bad-layout"); sys.exit(2)
outputs = document.get("outputs") or {}
if (outputs.get("state") != "idle" or outputs.get("heater_commanded_on") is True
        or outputs.get("blower_commanded_on") is True):
    print("busy"); sys.exit(4)
print("ok"); sys.exit(0)'; }

PROBE_JSON=$(curl -fsS -m 10 "http://$HOST/api/probe") || { echo "ERROR: http://$HOST/api/probe did not answer. This script needs the probe report."; exit 1; }
PROBE_STATE=$(probe_verdict <<<"$PROBE_JSON") || true
case "$PROBE_STATE" in
    ok) echo "probe:  app-slot layout matches, no output test is active" ;;
    busy) echo "ERROR: an output test is active. Stop it and wait for the heater post-run before a restore. Nothing was sent."; exit 1 ;;
    *) echo "ERROR: the probe partition report is unreadable or does not match the expected app-slot layout. Nothing was sent."; exit 1 ;;
esac

echo "uploading to http://$HOST/ota (writes the inactive app slot, then the device restarts) ..."
# Exactly one upload: no redirect following and no automatic retry. The response body is ignored.
SENT=1
RESPONSE=""; CURL_RC=0
RESPONSE=$(curl -sS -m "$UPLOAD_SECONDS" --connect-timeout 10 -w '\n%{http_code}' -X POST \
    -H "OTA-Type: ota_fw" -H "Content-Type: application/octet-stream" \
    --data-binary @"$TMP" "http://$HOST/ota") || CURL_RC=$?
if [ "$CURL_RC" -ne 0 ]; then
    echo "ERROR: the upload did not finish (curl exit $CURL_RC). The result is unknown and the script does not repeat it."
    echo "Check http://$HOST/api/info. Run this script again only if the open firmware still answers it."
    exit 1
fi
CODE=$(tail -n1 <<<"$RESPONSE")
if [ "$CODE" != "200" ]; then
    echo "ERROR: the upload returned HTTP $CODE. The stock image was not accepted."
    exit 1
fi
echo "upload accepted (HTTP 200). Waiting up to $WAIT_SECONDS seconds for the stock firmware at $HOST ..."

# The stock identity check is bounded and reads GET requests only. It confirms plain HTML, which is V1.0.3 or later.
# Wall-clock second at which the wait ends. Request time counts against it, so the wait ends within
# WAIT_SECONDS plus one bounded request. The tests replace date and sleep to control this clock.
DEADLINE=$(($(date +%s) + WAIT_SECONDS))
while [ "$(date +%s)" -lt "$DEADLINE" ]; do
    sleep "$POLL_SECONDS"
    STOCK_RC=0
    python3 "$PROBE" "$HOST" >/dev/null 2>&1 || STOCK_RC=$?
    if [ "$STOCK_RC" -eq 0 ]; then
        echo "CONFIRMED: stock Panda Breath firmware is running at $HOST."
        exit 0
    fi
    if [ "$STOCK_RC" -eq 3 ]; then
        echo "NOT CONFIRMED: $HOST answers with the stock gzip UI (V1.0.1 or V1.0.2), not the requested V1.0.4."
        echo "Check http://$HOST/ and products/breath/install/INSTALL.md."
        exit 1
    fi
done
echo "NOT CONFIRMED: no stock Panda Breath identity from $HOST within $WAIT_SECONDS seconds."
echo "This does not prove that the restore failed. The stock firmware keeps its old settings in NVS, so it may join"
echo "another network or open its hotspot Panda_Breath_<MAC> at 192.168.254.1. If nothing answers, cut mains at the"
echo "PWR relay and power-cycle by hand. Never repeat the upload automatically."
exit 1
