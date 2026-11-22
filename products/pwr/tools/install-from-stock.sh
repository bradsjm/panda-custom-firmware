#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Writes the open firmware once, over Wi-Fi, into the inactive app slot of a Panda PWR that still runs stock firmware.
# It sends dist/pwr/panda_pwr_open.bin as the raw body of POST /setotadata (docs/hardware-pwr.md, stock HTTP table).
# The stock updater writes the inactive slot, selects it, answers "update succeed", and does NOT restart. So this script
# never restarts the device and never claims that the new firmware runs. You power-cycle the PWR by hand.
# It checks the image locally before any network call, probes the stock /get_state, and refuses a device that answers
# /api/info as the open firmware. It never repeats an upload, and it never touches NVS, otadata, the bootloader, or the table.
# EXPERIMENTAL: disconnect every load from the PWR first. The reset behavior of the relay output is not yet verified
# on hardware (gap G2). Read products/pwr/install/INSTALL.md before you run this script. Existing is not authorizing.
# Usage: tools/install-from-stock.sh pwr <host>   (for example: tools/install-from-stock.sh pwr 10.10.20.170)
#        This is the product-local script behind that command. Build first with tools/build.sh pwr.
#        Later updates use tools/ota.sh. The image must name the project of products/pwr/CMakeLists.txt.
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT (the image file stem), VERSION, and DEFAULT_HOST from products/pwr/.
product_load pwr || exit 1
# Stock device host name or IPv4 address, with an optional port. It has no default, because this script writes a device.
HOST="${1:-}"
# App image written by tools/build.sh pwr.
IMAGE="$HERE/dist/$PRODUCT/$PROJECT.bin"
# Largest accepted image: the app slot size of the stock table (0x140000, products/pwr/partitions.csv).
MAX_IMAGE_BYTES=1310720
# Upload limit in seconds. The stock handler writes flash while it receives the body.
UPLOAD_SECONDS=300
# Script that checks the image header, size, checksums, and project.
CHECK="$PDIR/tools/image_check.py"
# Safe host: a host name or IPv4 address with an optional port.
RE_HOST='^[A-Za-z0-9][A-Za-z0-9.-]*(:[0-9]{1,5})?$'
[ -n "$HOST" ] && [ "$#" -eq 1 ] || { echo "Usage: tools/install-from-stock.sh $PRODUCT <host of the stock Panda PWR>"; exit 1; }
[[ "$HOST" =~ $RE_HOST ]] || { echo "ERROR: '$HOST' is not a host name or IPv4 address"; exit 1; }
[ -f "$IMAGE" ] || { echo "ERROR: $IMAGE not found. Run tools/build.sh $PRODUCT first."; exit 1; }

# Identity from the image: size, project, version, and "date time". The check stops on a wrong chip, revision, flash
# setting, size, checksum, or project, before any network call. Fields are tab-separated because the date has spaces.
HEADER=$(python3 "$CHECK" "$IMAGE" "$PROJECT" "$MAX_IMAGE_BYTES") || { echo "$HEADER"; exit 1; }
IFS=$'\t' read -r IMG_SIZE IMG_PROJECT IMG_VERSION IMG_BUILD <<<"$HEADER"
echo "image:  $IMG_PROJECT $IMG_VERSION, built $IMG_BUILD ($IMG_SIZE bytes)"

# Reads one string field from a JSON document on stdin. Anything that is not a JSON object gives an empty field.
json_field() { python3 -c '
import json, sys
try:
    v = json.load(sys.stdin).get(sys.argv[1])
except (ValueError, AttributeError):
    v = None
print(v if isinstance(v, str) else "")' "$1"; }

# Tells whether a document on stdin is a stock /get_state answer: a JSON object with the string fields fw_version,
# ap_ssid, and sta_ip. It prints only fw_version. The stock answer also holds the SoftAP password, so nothing else is printed.
stock_version() { python3 -c '
import json, sys
try:
    d = json.load(sys.stdin)
except ValueError:
    sys.exit(1)
if not isinstance(d, dict) or not all(isinstance(d.get(k), str) for k in ("fw_version", "ap_ssid", "sta_ip")):
    sys.exit(1)
print(d["fw_version"])'; }

# The open firmware answers /api/info with its project. Stock does not know that route. A body that does not name a
# project (for example a captive-portal redirect) does not count.
if INFO=$(curl -fsS -m 5 "http://$HOST/api/info" 2>/dev/null) && [ -n "$(json_field project <<<"$INFO")" ]; then
    echo "ERROR: $HOST answers /api/info as $(json_field project <<<"$INFO") $(json_field version <<<"$INFO"). Use tools/ota.sh $PRODUCT $HOST."
    exit 1
fi
STOCK=$(curl -fsS -m 10 "http://$HOST/get_state" 2>/dev/null) || STOCK=""
STOCK_VERSION=$(stock_version <<<"$STOCK") || STOCK_VERSION=""
[ -n "$STOCK_VERSION" ] || { echo "ERROR: http://$HOST/get_state is not the stock Panda PWR answer. Nothing was sent."; exit 1; }
echo "device: stock Panda PWR firmware $STOCK_VERSION at $HOST"
echo "EXPERIMENTAL: every load must be disconnected. The relay reset behavior is not verified (gap G2)."

# Message for an interrupted run. The upload cannot be undone by this script, and the script never restarts the device.
interrupted() {
    echo
    echo "INTERRUPTED. The upload may be partial or complete. The script did not restart the device and will not repeat the upload."
    echo "The stock updater selects the new image only after it verified the whole image. If you power-cycle the PWR now, it"
    echo "boots either the open or the stock firmware. Check which one runs: http://$HOST/api/info answers only the open firmware."
    exit "$1"
}
trap 'interrupted 130' INT
trap 'interrupted 143' TERM

echo "uploading $IMG_SIZE bytes to http://$HOST/setotadata (the stock updater writes the inactive slot) ..."
# Exit status of curl and the upload response: body, then the HTTP status code on the last line.
RESPONSE=""; CURL_RC=0
RESPONSE=$(curl -sS -m "$UPLOAD_SECONDS" -w '\n%{http_code}' -X POST -H "Content-Type: application/octet-stream" \
    --data-binary @"$IMAGE" "http://$HOST/setotadata") || CURL_RC=$?
if [ "$CURL_RC" -ne 0 ]; then
    echo "ERROR: the upload did not finish (curl exit $CURL_RC). The result is unknown and the script does not repeat it."
    echo "The stock updater selects the new image only after it verified the whole image. Do not power-cycle yet:"
    echo "wait one minute, then check http://$HOST/get_state. If the stock answer still comes, run this script once more."
    echo "If the device does not answer, power-cycle it and check http://$HOST/api/info. Only the open firmware answers it."
    exit 1
fi
CODE=$(tail -n1 <<<"$RESPONSE")
if [ "$CODE" != "200" ]; then
    echo "ERROR: the stock updater answered HTTP $CODE. The new image was not selected."; exit 1
fi
# The stock handler sends exactly these 14 bytes after it selected the new slot. The comparison covers the whole body.
if [ "$RESPONSE" != $'update succeed\n200' ]; then
    echo "ERROR: the stock updater answered HTTP 200, but not with the exact text 'update succeed'. Do not power-cycle the PWR."
    echo "Check http://$HOST/get_state first. The image may not be selected."; exit 1
fi

echo "upload accepted: the stock updater selected the inactive slot. It did not restart the PWR, and this script does not."
echo "Next: power-cycle the PWR by hand. Unplug the mains and the USB-C cable, wait 10 s, and plug them in again."
echo "This script has NOT confirmed that the open firmware boots. After the restart, open http://$HOST/api/info (the host"
echo "can change) or look for the Wi-Fi hotspot PandaPWR-XXXX. Follow products/pwr/install/INSTALL.md for the next steps."
echo "Return to stock later with tools/restore-stock.sh $PRODUCT <host>."
exit 0
