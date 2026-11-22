#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs the open Panda Breath probe firmware once, over Wi-Fi, on a device that still runs stock firmware.
# It sends dist/breath/panda_breath_open.bin as the raw body of one POST /ota with OTA-Type: ota_fw and
# Content-Type: application/octet-stream. It follows no redirect and never repeats an upload.
# The stock updater checks no project name (decoded, docs/hardware-breath.md), so the image checks are the only guard.
# It checks the image locally, recognizes stock firmware with GET only, prints the external mains cut-off procedure,
# sends one upload, and polls GET /api/info for up to 300 s. It never sends a reset command and never contacts the PWR.
# EXPERIMENTAL: the heater active level is inferred, not measured. Read products/breath/install/INSTALL.md first.
# Existing is not authorizing.
# Usage: tools/install-from-stock.sh breath <host>   (for example: tools/install-from-stock.sh breath panda-breath-red.iot)
#        This is the product-local script behind that command. Build first with tools/build.sh breath.
#        Later updates use tools/ota.sh. The image must name the project of products/breath/CMakeLists.txt.
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT (the image file stem), VERSION, and DEFAULT_HOST from products/breath/.
product_load breath || exit 1
# Stock device host name or IPv4 address, with an optional port. It has no default, because this script writes a device.
HOST="${1:-}"
# App image written by tools/build.sh breath.
IMAGE="$HERE/dist/$PRODUCT/$PROJECT.bin"
# Largest accepted image: the app slot size of the stock table (0x1E0000, 1966080 bytes).
MAX_IMAGE_BYTES=1966080
# Upload limit in seconds. The stock handler writes flash while it receives the body.
UPLOAD_SECONDS=300
# Length of the wait for the open firmware after the upload, in seconds.
WAIT_SECONDS=300
# Seconds between two GET /api/info polls.
POLL_SECONDS=5
# Script that checks the image header, size, checksums, and project.
CHECK="$PDIR/tools/image_check.py"
# Script that recognizes stock firmware with bounded GET requests only.
PROBE="$PDIR/tools/stock_probe.py"
# Safe host: a host name or IPv4 address with an optional port.
RE_HOST='^[A-Za-z0-9][A-Za-z0-9.-]*(:[0-9]{1,5})?$'
[ "$#" -eq 1 ] && [ -n "$HOST" ] || { echo "Usage: tools/install-from-stock.sh $PRODUCT <host of the stock Panda Breath>"; exit 1; }
[[ "$HOST" =~ $RE_HOST ]] || { echo "ERROR: '$HOST' is not a host name or IPv4 address"; exit 1; }
[ -f "$IMAGE" ] || { echo "ERROR: $IMAGE not found. Run tools/build.sh $PRODUCT first."; exit 1; }

# Identity from the image: size, project, version, and "date time". The check stops on a wrong chip, revision
# range, flash setting, size, checksum, trailing data, or project, before any network call.
HEADER=$(python3 "$CHECK" "$IMAGE" "$PROJECT" "$MAX_IMAGE_BYTES") || { echo "$HEADER"; exit 1; }
IFS=$'\t' read -r IMG_SIZE IMG_PROJECT IMG_VERSION IMG_BUILD <<<"$HEADER"
echo "image:  $IMG_PROJECT $IMG_VERSION, built $IMG_BUILD ($IMG_SIZE bytes)"

# Exit status of the stock recognition, and its fixed verdict line. A named project, a gzip stock page, and an
# unrecognized answer each stop the install before the upload.
STOCK_RC=0
VERDICT=$(python3 "$PROBE" "$HOST") || STOCK_RC=$?
case "$STOCK_RC" in
    0) echo "device: $VERDICT at $HOST" ;;
    2) echo "ERROR: $HOST answers /api/info with a project name, so it is not stock firmware. Nothing was sent."; exit 1 ;;
    3) echo "ERROR: $HOST serves the stock gzip UI, which is V1.0.1 or V1.0.2. The install accepts stock V1.0.3 or later. Nothing was sent."; exit 1 ;;
    *) echo "ERROR: $HOST is not recognized as stock Panda Breath firmware. Nothing was sent."; exit 1 ;;
esac

# External cut-off procedure. The PWR relay removes mains from the Breath and from the printer at the same time.
echo "EXTERNAL CUT-OFF: the Panda PWR relay at panda-pwr-red.iot supplies mains to both the Breath and the printer."
echo "Check that no print runs before you cut that relay. The printer stops when you cut it."
echo "This script does not contact, query, or operate the PWR. Reach the relay control by its own interface."
echo "The heater active level is inferred, not measured. If heating or airflow differs from the command, cut mains."

# Message for an interrupted run. The upload cannot be undone by this script, and the script never repeats it.
SENT=0
interrupted() {
    echo
    if [ "$SENT" -eq 1 ]; then
        echo "INTERRUPTED. The upload may be partial or complete. The script did not restart the device and will not repeat the upload."
        echo "Check http://$HOST/api/info after the device restarts. Only the open firmware answers it."
    else
        echo "INTERRUPTED before the upload. Nothing was sent."
    fi
    exit "$1"
}
trap 'interrupted 130' INT
trap 'interrupted 143' TERM

echo "uploading $IMG_SIZE bytes to http://$HOST/ota (the stock updater writes the inactive app slot) ..."
# Exactly one upload: no redirect following and no automatic retry. The response body is ignored because the stock
# handler does not document one; only the HTTP status is read.
SENT=1
RESPONSE=""; CURL_RC=0
RESPONSE=$(curl -sS -m "$UPLOAD_SECONDS" --connect-timeout 10 -w '\n%{http_code}' -X POST \
    -H "OTA-Type: ota_fw" -H "Content-Type: application/octet-stream" \
    --data-binary @"$IMAGE" "http://$HOST/ota") || CURL_RC=$?
if [ "$CURL_RC" -ne 0 ]; then
    echo "ERROR: the upload did not finish (curl exit $CURL_RC). The result is unknown and the script does not repeat it."
    echo "Do not send a reset command. Wait one minute, then check http://$HOST/api/info."
    echo "If the stock answer still comes, run this script once more. If the device does not answer, cut mains at the"
    echo "PWR relay and power-cycle by hand."
    exit 1
fi
CODE=$(tail -n1 <<<"$RESPONSE")
if [ "$CODE" != "200" ]; then
    echo "ERROR: the stock updater answered HTTP $CODE. The upload was rejected and no slot was selected."
    exit 1
fi

# Tells whether an /api/info answer on stdin is the image just written: project, chip, version, and build.
matches_image() { python3 -c '
import json, sys
try:
    document = json.load(sys.stdin)
except ValueError:
    sys.exit(1)
if not isinstance(document, dict):
    sys.exit(1)
wanted = {"project": sys.argv[1], "chip": "esp32c3", "version": sys.argv[2], "build": sys.argv[3]}
sys.exit(0 if all(document.get(key) == value for key, value in wanted.items()) else 1)' "$IMG_PROJECT" "$IMG_VERSION" "$IMG_BUILD"; }

echo "upload accepted (HTTP 200). This does not prove that the new image boots, and the script sends no reset command."
echo "Waiting up to $WAIT_SECONDS seconds for $IMG_PROJECT $IMG_VERSION at $HOST ..."
# Wall-clock second at which the wait ends. Request time counts against it, so the wait ends within
# WAIT_SECONDS plus one bounded request. The tests replace date and sleep to control this clock.
DEADLINE=$(($(date +%s) + WAIT_SECONDS))
while [ "$(date +%s)" -lt "$DEADLINE" ]; do
    sleep "$POLL_SECONDS"
    if INFO=$(curl -fsS -m 5 "http://$HOST/api/info" 2>/dev/null); then
        if matches_image <<<"$INFO"; then
            echo "CONFIRMED: $IMG_PROJECT $IMG_VERSION is running at $HOST."
            echo "Next: follow products/breath/install/INSTALL.md for the read-only report and the output tests."
            exit 0
        fi
    fi
done
echo "NOT CONFIRMED: $IMG_PROJECT $IMG_VERSION did not answer /api/info at $HOST within $WAIT_SECONDS seconds."
echo "This does not prove that the upload failed. The open firmware may expose the setup hotspot PandaBreath-XXXX,"
echo "because no stock Wi-Fi credentials were imported. Check http://$HOST/api/info, or cut mains at the PWR relay"
echo "and power-cycle by hand. Return to stock later with tools/restore-stock.sh $PRODUCT $HOST."
exit 1
