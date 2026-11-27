#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Returns a Panda PWR that runs this firmware to the published stock firmware 1.0.0.1 over the network.
# It downloads the stock image, checks its SHA-256 and its image header, requires /api/info of this firmware, and sends the
# image to POST /ota. The open firmware writes the inactive app slot, selects it, and restarts after HTTP 200.
# Stock keeps its own old settings in NVS namespace nvs, so it may rejoin the home Wi-Fi or open its hotspot.
# The script never touches NVS, otadata, the bootloader, or the partition table, and it never repeats an upload.
# EXPERIMENTAL: existing is not authorizing. Read products/pwr/install/INSTALL.md first.
# Usage: tools/restore-stock.sh pwr [host]   (for example: tools/restore-stock.sh pwr 10.10.20.170)
#        This is the product-local script behind that command. The host defaults to DEFAULT_HOST in
#        products/pwr/product.conf.
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT (the ESP-IDF project of this firmware), VERSION, and DEFAULT_HOST from products/pwr/.
product_load pwr || exit 1
[ "$#" -le 1 ] || { echo "Usage: tools/restore-stock.sh $PRODUCT [host]"; exit 1; }
# Device host name or IPv4 address, with an optional port.
HOST="${1:-$DEFAULT_HOST}"
# Safe host: a host name or IPv4 address with an optional port.
RE_HOST='^[A-Za-z0-9][A-Za-z0-9.-]*(:[0-9]{1,5})?$'
[[ "$HOST" =~ $RE_HOST ]] || { echo "ERROR: '$HOST' is not a host name or IPv4 address"; exit 1; }
# Published stock image 1.0.0.1 in the BIGTREETECH repository (HTTP 200, 795056 bytes, read-only download on 2026-11-05).
STOCK_URL="https://raw.githubusercontent.com/bigtreetech/PandaPWR/master/Firmware/1.0.0.1/panda_pwr-v1.0.0.1.bin"
# SHA-256 of that download. It is the image that docs/hardware-pwr.md describes. It is checked before any device call.
STOCK_SHA="0244421e663c5fc0c8251cc2b87692bf366ae99db6e78102baf6a3aa669801ec"
# Project name inside the stock image.
STOCK_PROJECT="panda_pwr"
# Largest accepted image: the app slot size of the stock table (0x140000).
MAX_IMAGE_BYTES=1310720
# Upload limit in seconds.
UPLOAD_SECONDS=300
# Length of the wait for the stock firmware after the restart, in seconds.
WAIT_SECONDS=300
# Script that checks the image header, size, checksums, and project.
CHECK="$PDIR/tools/image_check.py"

# Temporary file for the downloaded image. It is removed when the script exits or stops on a signal.
TMP=$(mktemp "${TMPDIR:-/tmp}/panda-pwr-stock.XXXXXX")
trap 'rm -f "$TMP"' EXIT
trap 'echo; echo "INTERRUPTED. The script did not repeat any upload. If an upload ran, the device may restart into stock."; exit 130' INT
trap 'echo; echo "INTERRUPTED. The script did not repeat any upload. If an upload ran, the device may restart into stock."; exit 143' TERM

echo "downloading the stock 1.0.0.1 image ..."
curl -fsSL --proto '=https' -m 300 -o "$TMP" "$STOCK_URL" || { echo "ERROR: cannot download $STOCK_URL"; exit 1; }

# Prints the SHA-256 of a file, in lowercase. macOS has shasum and no sha256sum.
sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
    else shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

# SHA-256 of the downloaded image, compared with the pinned stock hash.
ACTUAL_SHA=$(sha256_of "$TMP")
if [ "$ACTUAL_SHA" != "$STOCK_SHA" ]; then
    echo "ERROR: the image has SHA-256 $ACTUAL_SHA, expected $STOCK_SHA. Download it again."; exit 1
fi
# Chip, revision, flash setting, size, checksums, and project, before any device call.
HEADER=$(python3 "$CHECK" "$TMP" "$STOCK_PROJECT" "$MAX_IMAGE_BYTES") || { echo "$HEADER"; exit 1; }
IFS=$'\t' read -r IMG_SIZE IMG_PROJECT IMG_VERSION IMG_BUILD <<<"$HEADER"
echo "image:  stock $IMG_PROJECT built $IMG_BUILD, $IMG_SIZE bytes, verified (sha256 and image header ok)"

# Reads one string field from a JSON document on stdin. Anything that is not a JSON object gives an empty field.
json_field() { python3 -c '
import json, sys
try:
    v = json.load(sys.stdin).get(sys.argv[1])
except (ValueError, AttributeError):
    v = None
print(v if isinstance(v, str) else "")' "$1"; }

# Device identity before the upload. Only this firmware answers /api/info, and the stock firmware cannot be restored by it.
INFO=$(curl -fsS -m 10 "http://$HOST/api/info") || { echo "ERROR: http://$HOST/api/info did not answer. This script needs the open firmware."; exit 1; }
DEV_PROJECT=$(json_field project <<<"$INFO"); DEV_CHIP=$(json_field chip <<<"$INFO")
echo "device: $DEV_PROJECT $(json_field version <<<"$INFO") on $(json_field running <<<"$INFO"), chip $DEV_CHIP"
if [ "$DEV_PROJECT" != "$PROJECT" ]; then
    echo "ERROR: the device runs '$DEV_PROJECT', the script needs $PROJECT. Use the stock USB recovery in products/pwr/install/INSTALL.md only if you know it."; exit 1
fi
if [ "$DEV_CHIP" != "esp32c2" ]; then
    echo "ERROR: the device reports chip '$DEV_CHIP', the stock image is for esp32c2."; exit 1
fi

echo "uploading to http://$HOST/ota (writes the inactive app slot, then the device restarts) ..."
# Exit status of curl and the upload response: body, then the HTTP status code on the last line.
RESPONSE=""; CURL_RC=0
RESPONSE=$(curl -sS -m "$UPLOAD_SECONDS" -w '\n%{http_code}' -X POST -H "OTA-Type: ota_fw" -H "Content-Type: application/octet-stream" \
    --data-binary @"$TMP" "http://$HOST/ota") || CURL_RC=$?
if [ "$CURL_RC" -ne 0 ]; then
    echo "ERROR: the upload did not finish (curl exit $CURL_RC). The result is unknown and the script does not repeat it."
    echo "Check http://$HOST/api/info and http://$HOST/get_state. Run this script again only if this firmware still answers /api/info."
    exit 1
fi
CODE=$(tail -n1 <<<"$RESPONSE")
if [ "$CODE" != "200" ]; then
    echo "ERROR: upload returned HTTP $CODE: $(sed '$d' <<<"$RESPONSE")"; exit 1
fi
echo "upload accepted (HTTP 200). The device restarts into stock 1.0.0.1."

# The stock /get_state answer is a JSON object with the string fields fw_version, ap_ssid, and sta_ip. The answer also
# holds the SoftAP password, so only the verdict leaves this function.
is_stock() {
    local body
    body=$(curl -fsS -m 5 "http://$1/get_state" 2>/dev/null) || return 1
    python3 -c '
import json, sys
try:
    d = json.load(sys.stdin)
except ValueError:
    sys.exit(1)
sys.exit(0 if isinstance(d, dict) and all(isinstance(d.get(k), str) for k in ("fw_version", "ap_ssid", "sta_ip")) else 1)' <<<"$body"
}

echo "Stock keeps its own old settings in NVS, so it may join the old Wi-Fi network or open its own hotspot."
echo "Waiting up to $WAIT_SECONDS seconds for stock /get_state at $HOST ..."
# The HTTP 200 does not prove the boot: wait until the stock answer comes.
# Wall-clock second at which the wait ends. Request time counts against it, so the wait ends within WAIT_SECONDS plus
# one bounded request. The tests replace date and sleep to control this clock.
DEADLINE=$(($(date +%s) + WAIT_SECONDS))
while [ "$(date +%s)" -lt "$DEADLINE" ]; do
    sleep 5
    if is_stock "$HOST"; then
        echo "running: stock Panda PWR firmware at $HOST"
        exit 0
    fi
done
echo "NOT CONFIRMED: no stock /get_state answer from $HOST within $WAIT_SECONDS seconds."
echo "This does not prove that the restore failed. The PWR may have joined another network, or it may show the hotspot"
echo "PandaPWR_XXXXX. If nothing answers, power-cycle the PWR by hand, then see products/pwr/install/INSTALL.md (USB recovery)."
exit 1
