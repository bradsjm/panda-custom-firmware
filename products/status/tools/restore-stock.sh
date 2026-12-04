#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Returns a Panda Status V1 that runs this firmware to stock V2.0.0 over the network.
# It downloads the stock image, checks its SHA-256, and sends it to POST /ota (docs/API.md).
# The firmware writes the inactive app slot, selects it, and restarts. It needs firmware 0.2.4 or later,
# because older builds accept only their own project.
# Stock keeps its own old settings in NVS app_nvs, so it may rejoin the home Wi-Fi or open its hotspot.
# Usage: tools/restore-stock.sh status [host]   (for example: tools/restore-stock.sh status 10.10.20.162)
#        This is the product-local script behind that command. The host defaults to DEFAULT_HOST in
#        products/status/product.conf. Update firmware older than 0.2.4 with tools/ota.sh first.
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# shellcheck source=tools/lib.sh
source "$HERE/tools/lib.sh"
# Sets PRODUCT, PDIR, PROJECT (the ESP-IDF project of this firmware), VERSION, and DEFAULT_HOST from products/status/.
product_load status || exit 1
[ "$#" -le 1 ] || { echo "Usage: tools/restore-stock.sh $PRODUCT [host]"; exit 1; }
# Device host name or IPv4 address.
HOST="${1:-$DEFAULT_HOST}"
# Hotspot address of the stock firmware.
AP_HOST="192.168.254.1"
# Stock V2.0.0 app image in the BIGTREETECH repository. The file name keeps the factory V1.0.3 app version.
STOCK_URL="https://raw.githubusercontent.com/bigtreetech/Panda_Status/master/Firmware/v2.0.0/panda_status_v1.0.3.bin"
# SHA-256 of the stock image, checked before the upload.
STOCK_SHA="e77549a31714cfa14e3632713e10232c93604eb4a84d0ce37434c7fab08e6c9a"

# Temporary file for the downloaded image. It is removed when the script exits.
TMP=$(mktemp "${TMPDIR:-/tmp}/panda-status-stock.XXXXXX")
trap 'rm -f "$TMP"' EXIT

echo "downloading the stock V2.0.0 image ..."
curl -fsSL -m 300 -o "$TMP" "$STOCK_URL" || { echo "ERROR: cannot download $STOCK_URL"; exit 1; }

# SHA-256 of the downloaded image, compared with the pinned stock hash.
ACTUAL_SHA=$(sha256_of "$TMP")
if [ "$ACTUAL_SHA" != "$STOCK_SHA" ]; then
    echo "ERROR: the image has SHA-256 $ACTUAL_SHA, expected $STOCK_SHA. Download it again."; exit 1
fi
echo "image:  stock V2.0.0 verified (sha256 ok)"

# Device identity before the upload. The stock firmware has no /api/info, so it cannot answer this request.
INFO=$(curl -fsS -m 10 "http://$HOST/api/info") || { echo "ERROR: http://$HOST/api/info did not answer. This script needs firmware 0.2.4 or later."; exit 1; }
echo "device: $(json_field project <<<"$INFO") $(json_field version <<<"$INFO") on $(json_field running <<<"$INFO")"
if [ "$(json_field project <<<"$INFO")" != "$PROJECT" ]; then
    echo "ERROR: the device runs $(json_field project <<<"$INFO"), the script needs $PROJECT. Use the web page or a USB install (products/status/install/FLASHING.md)."; exit 1
fi

echo "uploading to http://$HOST/ota (writes the inactive app slot) ..."
# Upload response body, then the HTTP status code on the last line.
ota_post "$HOST" "$TMP" || { echo "ERROR: upload failed. Check that the device is reachable, then run this script again."; exit 1; }
if [ "$(tail -n1 <<<"$RESPONSE")" != "200" ]; then
    echo "ERROR: upload returned HTTP $(tail -n1 <<<"$RESPONSE"): $(sed '$d' <<<"$RESPONSE")"
    echo "Firmware older than 0.2.4 refuses the stock image. Update first with tools/ota.sh $PRODUCT $HOST, then run this script again."
    exit 1
fi
echo "upload accepted, waiting for the restart ..."

# Tells whether the stock V2.0.0 web page answers at one address.
is_stock() { local page; page=$(curl -fsS -m 10 --compressed "http://$1/" 2>/dev/null) && grep -q 'Panda Status V1' <<<"$page"; }

echo "The bar restarts into stock V2.0.0. Stock keeps its own old settings in app_nvs, so it may open the hotspot"
echo "Panda_Status_V1_XXXX (password 987654321) instead of joining the home Wi-Fi. Waiting up to 5 minutes ..."
# The HTTP 200 does not prove the boot: wait until the stock page answers on the old host or on the hotspot.
# Shell time in seconds at which the wait ends.
DEADLINE=$((SECONDS + 300))
while [ "$SECONDS" -lt "$DEADLINE" ]; do
    sleep 5
    for H in "$HOST" "$AP_HOST"; do
        if is_stock "$H"; then
            echo "running: stock Panda Status V1 at $H"
            exit 0
        fi
    done
done
echo "ERROR: the bar did not answer with the stock page within 5 minutes."
echo "Join the hotspot Panda_Status_V1_XXXX (password 987654321) and open http://$AP_HOST/, or see products/status/install/FLASHING.md."
exit 1
