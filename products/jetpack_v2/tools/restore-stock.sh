#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Returns a Panda Jetpack v2 that runs the maintenance firmware to stock v1.0.0 over the network.
# It downloads the stock image, checks its SHA-256, requires /api/info, and sends the image to POST /ota.
# The maintenance firmware writes the inactive app slot, selects it, and restarts after HTTP 200.
# Stock keeps its own old settings in NVS app_nvs, so it may rejoin the home Wi-Fi or open its hotspot.
# Usage: tools/restore-stock.sh jetpack_v2 [host]   (for example: tools/restore-stock.sh jetpack_v2 10.10.20.162)
#        This is the product-local script behind that command. The host defaults to DEFAULT_HOST in
#        products/jetpack_v2/product.conf.
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT (the ESP-IDF project of this firmware), VERSION, and DEFAULT_HOST from products/jetpack_v2/.
product_load jetpack_v2 || exit 1
[ "$#" -le 1 ] || { echo "Usage: tools/restore-stock.sh $PRODUCT [host]"; exit 1; }
# Device host name or IPv4 address.
HOST="${1:-$DEFAULT_HOST}"
# Hotspot address of the stock firmware.
AP_HOST="192.168.254.1"
# Stock v1.0.0 app image in the BIGTREETECH repository.
STOCK_URL="https://raw.githubusercontent.com/bigtreetech/PandaJetpackV2/master/Firmware/v1.0.0/panda_jetpack_v1.0.0.bin"
# SHA-256 of the stock image, checked before the upload.
STOCK_SHA="05d3fe408dc59e1279ae1bc4fb3b97cb88714f8068fd3cb5eb5a426f3231588e"

# Temporary file for the downloaded image. It is removed when the script exits.
TMP=$(mktemp "${TMPDIR:-/tmp}/panda-jetpack-stock.XXXXXX")
trap 'rm -f "$TMP"' EXIT

echo "downloading the stock v1.0.0 image ..."
curl -fsSL -m 300 -o "$TMP" "$STOCK_URL" || { echo "ERROR: cannot download $STOCK_URL"; exit 1; }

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
echo "image:  stock v1.0.0 verified (sha256 ok)"

# Reads one string field from an /api/info document on stdin.
info_field() { python3 -c 'import json,sys; v=json.load(sys.stdin).get(sys.argv[1]); print("" if v is None else v)' "$1"; }

# Device identity before the upload. The stock firmware has no /api/info, so it cannot answer this request.
INFO=$(curl -fsS -m 10 "http://$HOST/api/info") || { echo "ERROR: http://$HOST/api/info did not answer. This script needs the maintenance firmware."; exit 1; }
echo "device: $(info_field project <<<"$INFO") $(info_field version <<<"$INFO") on $(info_field running <<<"$INFO")"
if [ "$(info_field project <<<"$INFO")" != "$PROJECT" ]; then
    echo "ERROR: the device runs $(info_field project <<<"$INFO"), the script needs $PROJECT. Update the maintenance firmware with tools/ota.sh $PRODUCT $HOST first."; exit 1
fi

echo "uploading to http://$HOST/ota (writes the inactive app slot) ..."
# Upload response body, then the HTTP status code on the last line. This firmware reports a real error status.
RESPONSE=$(curl -sS -m 300 -w '\n%{http_code}' -X POST -H "OTA-Type: ota_fw" -H "Content-Type: application/octet-stream" \
    --data-binary @"$TMP" "http://$HOST/ota") || { echo "ERROR: upload failed. Check that the device is reachable, then run this script again."; exit 1; }
if [ "$(tail -n1 <<<"$RESPONSE")" != "200" ]; then
    echo "ERROR: upload returned HTTP $(tail -n1 <<<"$RESPONSE"): $(sed '$d' <<<"$RESPONSE")"; exit 1
fi
echo "upload accepted, waiting for the restart ..."

# Tells whether the stock v1.0.0 web page answers at one address. The maintenance page title differs, so this match is exact.
is_stock() { local page; page=$(curl -fsS -m 10 --compressed "http://$1/" 2>/dev/null) && grep -q '<title>Panda Jetpack</title>' <<<"$page"; }

echo "The device restarts into stock v1.0.0. Stock keeps its own old settings in app_nvs, so it may open the hotspot"
echo "Panda_Jetpack_XXXXXXXXXXXX (password 987654321) instead of joining the home Wi-Fi. Waiting up to 5 minutes ..."
# The HTTP 200 does not prove the boot: wait until the stock page answers on the old host or on the hotspot.
# Shell time in seconds at which the wait ends.
DEADLINE=$((SECONDS + 300))
while [ "$SECONDS" -lt "$DEADLINE" ]; do
    sleep 5
    for H in "$HOST" "$AP_HOST"; do
        if is_stock "$H"; then
            echo "running: stock Panda Jetpack v1.0.0 at $H"
            exit 0
        fi
    done
done
echo "ERROR: the device did not answer with the stock page within 5 minutes."
echo "Join the hotspot Panda_Jetpack_XXXXXXXXXXXX (password 987654321) and open http://$AP_HOST/, then try again."
exit 1
