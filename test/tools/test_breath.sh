#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Contract this file protects: contract.md sections 9.1 to 9.6, as amendment A3 replaces stock recognition, and the
# fixed probe limits. It covers image validation, HTTP-only stock recognition, one raw upload, the bounded /api/info
# boot check, the pinned-hash restore, the GET-only report, and the credential rule.
# Defect that makes it fail: an upload before local validation, a client that follows a redirect or posts twice, a
# multipart upload, a missing OTA-Type header, a hash check after device access, a temporary file that stays behind,
# a report that writes, a stock page or probe report whose credential sentinel reaches stdout or stderr, or any
# script that contacts the PWR. Each defect writes a device or leaks a credential. A boot wait that does not stop after
# 60 polls, or a success token printed for a device that is not the written image, gives the operator a wrong result.
# A stub sleep makes the poll bound a count, so no case waits on real time.
# Why no stronger existing test covers it: test/tools/run.sh stubs curl and covers the PWR JSON /get_state and
# Jetpack /ws protocols only. No fixture serves the Breath plain-HTML identity, gzip refusal, probe report, or
# POST /ota. No real Breath session is authorized here, and a device check cannot prove the offline request shape.
# Usage: bash test/tools/test_breath.sh        (it prints "passed: N, failed: M" and exits 1 on a failure)
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/panda-breath-test.XXXXXX")"
TMP="$(cd "$TMP" && pwd -P)"
# Path without the stubs. The sha256sum stub falls back to it.
REAL_PATH="$PATH"; export REAL_PATH
STUBS="$TMP/stubs"; mkdir -p "$STUBS" "$TMP/state"
export STUB_LOG="$TMP/stub.log" STUB_DIR="$TMP/state"
# Credential sentinels that the fixture serves and no output may hold.
SENTINELS=(SENTINEL-WIFI-PW SENTINEL-AP-PW SENTINEL-ACCESS-CODE)
# Pinned stock V1.0.4 image hash from contract section 9.4.
PINNED_SHA="8123e670122723dd5b9596526923dcaa22b881553d1212be8f6d018f692fd694"
# Running fixture process and its state file.
FAKE_PID=""; FAKE_STATE=""; FAKE_LOG=""; FHOST=""
PASS=0; FAIL=0

# ---- assertions -----------------------------------------------------------------------------------------------------
pass() { PASS=$((PASS + 1)); }
fail() { FAIL=$((FAIL + 1)); echo "FAIL: $1"; if [ -n "${2:-}" ]; then printf '      %s\n' "$2"; fi; }
t_eq() { if [ "$2" = "$3" ]; then pass; else fail "$1" "expected [$3] got [$2]"; fi; }
t_has() { case "$2" in *"$3"*) pass ;; *) fail "$1" "missing [$3] in: $2" ;; esac; }
t_lacks() { case "$2" in *"$3"*) fail "$1" "unexpected [$3] in: $2" ;; *) pass ;; esac; }
# Passes when no output line starts with the given token. "NOT CONFIRMED:" must not count as "CONFIRMED:".
# Passes when an output line starts with the given status token.
t_line_start() { if grep -q -- "^$3" <<<"$2"; then pass; else fail "$1" "no line starts with [$3] in: $2"; fi; }
t_no_line_start() { if grep -q -- "^$3" <<<"$2"; then fail "$1" "line starts with [$3] in: $2"; else pass; fi; }
t_rc() { if [ "$RC" -eq "$2" ]; then pass; else fail "$1" "exit status $RC, expected $2. Output: $OUT"; fi; }
t_nocalls() { if [ -s "$STUB_LOG" ]; then fail "$1" "external calls: $(cat "$STUB_LOG")"; else pass; fi; }

# ---- stubs ----------------------------------------------------------------------------------------------------------
# Controlled clock: the scripts read wall time with date +%s and wait with sleep. sleep returns at once and advances
# the fake clock by its argument; date +%s prints the fake clock. No case waits on real time, and the boot-wait
# deadline is measured on this clock. Each sleep is logged, so a test can count the polls.
echo 1000000 >"$TMP/state/clock"
cat >"$STUBS/sleep" <<'EOS'
#!/usr/bin/env bash
echo "sleep $*" >>"$STUB_LOG"
echo $(( $(cat "$STUB_DIR/clock") + ${1%%.*} )) >"$STUB_DIR/clock"
EOS
cat >"$STUBS/date" <<'EOS'
#!/usr/bin/env bash
if [ "$*" = "+%s" ]; then cat "$STUB_DIR/clock"; else PATH="$REAL_PATH" exec date "$@"; fi
EOS
cat >"$STUBS/curl" <<'EOS'
#!/usr/bin/env bash
# Stub curl. It logs every call. A loopback URL is really fetched through python3, so the test exercises the fixture
# with the real headers and body. An https URL is a download from STUB_DL_FILE or STUB_DL_TEXT. Any other host fails
# with status 7, which keeps the test offline.
echo "curl $*" >>"$STUB_LOG"
out=""; url=""; method="GET"; writeout=""; body=""; fail=0; hdrs=(); args=("$@")
for ((i = 0; i < ${#args[@]}; i++)); do
    case "${args[i]}" in
        -o) i=$((i + 1)); out="${args[i]}" ;;
        -X) i=$((i + 1)); method="${args[i]}" ;;
        -H) i=$((i + 1)); hdrs+=("${args[i]}") ;;
        -w) i=$((i + 1)); writeout="${args[i]}" ;;
        --data-binary) i=$((i + 1)); body="${args[i]}" ;;
        -f) fail=1 ;;
        -*f*) fail=1 ;;
        http://* | https://*) url="${args[i]}" ;;
    esac
done
# A slow device: each GET of /api/info costs STUB_INFO_SECONDS on the controlled clock.
if [ -n "${STUB_INFO_SECONDS:-}" ] && [ "$method" = "GET" ] && [[ "$url" == */api/info ]]; then
    echo $(( $(cat "$STUB_DIR/clock") + STUB_INFO_SECONDS )) >"$STUB_DIR/clock"
fi
if [ "$method" = "POST" ] && [ -n "${STUB_POST_HANG:-}" ]; then
    : >"$STUB_DIR/hang"
    for ((i = 0; i < 300; i++)); do PATH="$REAL_PATH" sleep 0.1; done
    exit 0
fi
if [ "$method" = "POST" ] && [ -n "${STUB_POST_RC:-}" ]; then exit "$STUB_POST_RC"; fi
case "$url" in
    https://*)
        if [ -n "$out" ]; then
            if [ -n "${STUB_DL_FILE:-}" ]; then cp "$STUB_DL_FILE" "$out"
            else printf '%s\n' "${STUB_DL_TEXT:-stock-image}" >"$out"; fi
        fi
        exit 0 ;;
esac
hostport="${url#http://}"; hostport="${hostport%%/*}"
case "$hostport" in 127.0.0.1:* | localhost:*) ;; *) exit 7 ;; esac
exec python3 - "$url" "$method" "$out" "$writeout" "$fail" "$body" "${hdrs[@]}" <<'PY'
import sys
import urllib.error
import urllib.request


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


url, method, out, writeout, fail, body = sys.argv[1:7]
headers = {}
for item in sys.argv[7:]:
    if ":" in item:
        name, value = item.split(":", 1)
        headers[name.strip()] = value.strip()
data = None
if body.startswith("@"):
    with open(body[1:], "rb") as handle:
        data = handle.read()
elif body:
    data = body.encode()
request = urllib.request.Request(url, data=data, method=method, headers=headers)
opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect)
try:
    with opener.open(request, timeout=20) as response:
        status, payload = response.status, response.read()
except urllib.error.HTTPError as error:
    status, payload = error.code, error.read()
except Exception:
    sys.exit(7)
if fail == "1" and status >= 400:
    sys.exit(22)
if out:
    with open(out, "wb") as handle:
        handle.write(payload)
else:
    sys.stdout.buffer.write(payload)
if "%{http_code}" in writeout:
    sys.stdout.buffer.write(b"\n%d" % status)
sys.stdout.buffer.flush()
sys.exit(0)
PY
EOS
cat >"$STUBS/sha256sum" <<'EOS'
#!/usr/bin/env bash
# Reports the pinned hash when STUB_SHA is set, and runs the real tool otherwise.
if [ -n "${STUB_SHA:-}" ]; then echo "$STUB_SHA  $1"; exit 0; fi
PATH="$REAL_PATH" exec sha256sum "$@"
EOS
for tool in ssh scp wget esptool esptool.py idf.py docker bun; do
    printf '#!/usr/bin/env bash\necho "%s $*" >>"$STUB_LOG"\nexit 99\n' "$tool" >"$STUBS/$tool"
done
chmod +x "$STUBS"/*

# Clears the stub log, the fixture marker, and the one-shot STUB_* answers. The download file and hash stay set
# until a test changes them, because the restore cases share one stock image.
reset() {
    : >"$STUB_LOG"; rm -f "$STUB_DIR/hang"
    unset STUB_DL_TEXT STUB_POST_RC STUB_POST_HANG
}
# Runs a command with the stubs first on PATH. Sets OUT (stdout and stderr) and RC.
run() { local cwd="$1"; shift; OUT=$(cd "$cwd" && PATH="$STUBS:$REAL_PATH" timeout 60 "$@" 2>&1); RC=$?; }

# ---- fixture control ------------------------------------------------------------------------------------------------
stop_fake() {
    if [ -n "$FAKE_PID" ]; then kill "$FAKE_PID" 2>/dev/null; wait "$FAKE_PID" 2>/dev/null; FAKE_PID=""; fi
}
# Starts one fixture scenario and sets FAKE_STATE, FAKE_LOG, and FHOST.
start_fake() {
    local scenario="$1"; shift
    stop_fake
    local dir; dir=$(mktemp -d "$TMP/fake.XXXXXX")
    FAKE_STATE="$dir/state"; FAKE_LOG="$dir/server.log"
    python3 "$ROOT/test/tools/fake_breath_stock.py" --scenario "$scenario" --state "$FAKE_STATE" "$@" \
        >"$FAKE_LOG" 2>&1 &
    FAKE_PID=$!
    local i
    for i in $(seq 1 250); do [ -s "$FAKE_STATE.ready" ] && break; sleep 0.02; done
    if [ ! -s "$FAKE_STATE.ready" ]; then
        echo "FAIL: fixture $scenario did not start: $(cat "$FAKE_LOG")"
        FAIL=$((FAIL + 1)); FAKE_PID=""; return 1
    fi
    FHOST="127.0.0.1:$(cat "$FAKE_STATE.ready")"
}
# Prints one recorded fixture fact.
fake_value() { sed -n "s/^$2=//p" "$1" 2>/dev/null | head -n1; }
# Stops the fixture and prints a failure when any credential sentinel reached the server log (it never should).
stop_fake_checked() {
    stop_fake
    t_lacks "fixture log holds no credential sentinel" "$(cat "$FAKE_LOG" 2>/dev/null)" "SENTINEL-"
}
cleanup() { stop_fake; rm -rf "$TMP"; }
trap cleanup EXIT

# ---- fixtures -------------------------------------------------------------------------------------------------------
# Repository fixture with copies of the real root and Breath scripts. The wait and poll values are shortened so a
# not-confirmed path takes 2 s instead of 300 s. The product metadata is copied from the real product.
BREPO=$(mktemp -d "$TMP/repo.XXXXXX")
mkdir -p "$BREPO/tools" "$BREPO/products/breath" "$BREPO/dist/breath"
cp "$ROOT"/tools/*.sh "$BREPO/tools/"
cp -r "$ROOT/products/breath/tools" "$BREPO/products/breath/"
cp "$ROOT/products/breath/CMakeLists.txt" "$ROOT/products/breath/product.conf" "$ROOT/products/breath/partitions.csv" \
    "$BREPO/products/breath/"
chmod +x "$BREPO/tools/"*.sh "$BREPO/products/breath/tools/"*.sh "$BREPO/products/breath/tools/"*.py
INST="$BREPO/tools/install-from-stock.sh"
LOCAL_INST="$BREPO/products/breath/tools/install-from-stock.sh"
RST="$BREPO/products/breath/tools/restore-stock.sh"
REPORT="$BREPO/products/breath/tools/report.sh"
PROBE="$BREPO/products/breath/tools/stock_probe.py"
IMAGE="$BREPO/dist/breath/panda_breath_open.bin"

# Writes a synthetic ESP32-C3 image: breathe_image <file> <project> <chip> <min rev> <max rev> <size>
# [corruption: none|nohash|nodesc|checksum|sha|trailing|signature] [flash mode] [flash parameters]
breathe_image() {
    mkdir -p "$(dirname "$1")"
    python3 - "$@" <<'PY'
import hashlib, struct, sys
path, project, chip, minrev, maxrev, size = sys.argv[1:7]
corrupt = sys.argv[7] if len(sys.argv) > 7 else "none"
mode = int(sys.argv[8], 0) if len(sys.argv) > 8 else 0x02
params = int(sys.argv[9], 0) if len(sys.argv) > 9 else 0x2F
size = int(size)
total = (size - 32) // 16 * 16
data = bytearray(total - 33)
if corrupt != "nodesc":
    struct.pack_into("<I", data, 0, 0xABCD5432)
for off, val in ((0x10, "0.1.0"), (0x30, project), (0x50, "10:00:00"), (0x60, "Nov 21 2026"),
                 (0x70, "v5.5.5")):
    data[off:off + len(val)] = val.encode()
head = bytearray(24)
head[0], head[1], head[2], head[3] = 0xE9, 1, mode, params
struct.pack_into("<H", head, 12, int(chip))
head[14] = min(int(minrev), 255)
struct.pack_into("<H", head, 15, int(minrev))
struct.pack_into("<H", head, 17, int(maxrev))
head[23] = 0 if corrupt == "nohash" else 1
seg = struct.pack("<II", 0x3C000020, len(data)) + bytes(data)
chk = 0xEF
for byte in data:
    chk ^= byte
if corrupt == "checksum":
    chk ^= 0xFF
body = bytes(head) + seg
body += bytes(total - 1 - len(body)) + bytes([chk])
digest = hashlib.sha256(body).digest()
if corrupt == "sha":
    digest = bytes([digest[0] ^ 1]) + digest[1:]
out = body + digest
if corrupt == "trailing":
    out += b"X" * 16
if corrupt == "signature":
    out += b"S" * 4096
open(path, "wb").write(out)
PY
}

# ---- 1. product resolution, heater family, and default host ----------------------------------------------------------
# Contract: the real breath metadata resolves to project panda_breath_open, version 0.1.0, host
# panda-breath-red.iot, the heater family, and the 0x1E0000 app slot. Resolution happens before external work.
# Defect: a wrong project or host makes every install target the wrong image or host; a missing family line builds a
# light object set; a wrong slot lets an oversized image reach the device.
# Gap: build.sh and the CMake configure are not run here. The core and UI slices own them and the root agent runs the
# build once after the merge.
OUT=$(cd "$BREPO" && bash -c 'source "$1/tools/product.sh"; product_load breath; echo "$PRODUCT|$PDIR|$PROJECT|$VERSION|$DEFAULT_HOST"' _ "$BREPO" 2>&1)
RC=$?
t_rc "breath metadata resolves" 0
# The version is not part of this contract: CMakeLists.txt is its only source, and test/tools/run.sh checks the version parse.
WANT_VER=$(sed -n 's/^set(PROJECT_VER "\(.*\)")$/\1/p' "$ROOT/products/breath/CMakeLists.txt")
t_eq "breath identity" "$OUT" "breath|$BREPO/products/breath|panda_breath_open|$WANT_VER|panda-breath-red.iot"
t_eq "breath product.conf has one setting line" \
    "$(grep -vE '^(#|$)' "$ROOT/products/breath/product.conf")" "DEFAULT_HOST=panda-breath-red.iot"
t_eq "breath CMake sets the heater family" \
    "$(grep -cxF 'set(PD_FAMILY heater)' "$ROOT/products/breath/CMakeLists.txt")" "1"
t_eq "breath CMake names the project" "$(grep -cxF 'project(panda_breath_open)' "$ROOT/products/breath/CMakeLists.txt")" "1"
t_eq "breath app0 slot is the stock size" \
    "$(awk -F, '$1 ~ /^app0/ {gsub(/ /, "", $5); print $5}' "$ROOT/products/breath/partitions.csv")" "0x1E0000"
t_eq "breath install folder holds INSTALL.md" "$([ -f "$ROOT/products/breath/install/INSTALL.md" ] && echo yes)" "yes"

# ---- 2. synthetic image rules -----------------------------------------------------------------------------------------
# Contract: every image rule of section 9.1. The matrix (C3, revision range, flash, project, checksum, hash, slot,
# trailing data, signature) runs in test_breath_image.py.
# Defect: a checker that accepts a wrong-chip, wrong-project, corrupted, oversized, or trailing-data image.
# Gap: the checker reads an image only; it cannot tell whether the stock bootloader accepts the build.
reset
run "$TMP" python3 "$ROOT/test/tools/test_breath_image.py"; t_rc "synthetic C3 image matrix passes" 0

# ---- 3. stock recognition: HTTP only ---------------------------------------------------------------------------------
# Contract: amendment A3. Stock is recognized by plain HTML of at most 512 KiB with four markers. Gzip is refused. A
# named /api/info project is the open firmware. No redirect is followed and no page content is printed.
# Defect: a recognition that follows a redirect to a captive portal, accepts gzip V1.0.1/V1.0.2, prints the page, or
# mistakes the open firmware for stock. Then a wrong device is written or a credential is printed.
# Gap: the fixture is loopback HTTP. The real page timing and a real gzip release are not exercised.
start_fake stock-plain
reset; run "$TMP" python3 "$PROBE" "$FHOST"
t_rc "plain stock page is recognized" 0
t_eq "plain stock verdict" "$OUT" "STOCK panda_breath plain-html"
t_eq "plain stock page is fetched once" "$(fake_value "$FAKE_STATE" root_gets)" "1"
t_eq "plain stock info is fetched once" "$(fake_value "$FAKE_STATE" info_gets)" "1"
for sentinel in "${SENTINELS[@]}"; do t_lacks "plain stock output holds no $sentinel" "$OUT" "$sentinel"; done
stop_fake_checked

start_fake stock-gzip
reset; run "$TMP" python3 "$PROBE" "$FHOST"
t_rc "gzip stock page is refused" 3
t_eq "gzip stock verdict" "$OUT" "REFUSE stock-image-gzip"
t_lacks "gzip output holds no page" "$OUT" "Panda Breath"
stop_fake_checked

start_fake open
reset; run "$TMP" python3 "$PROBE" "$FHOST"
t_rc "open firmware is refused" 2
t_eq "open firmware verdict" "$OUT" "NOT-STOCK open-firmware"
t_eq "open firmware does not need the root page" "$(fake_value "$FAKE_STATE" root_gets)" ""
stop_fake_checked

start_fake redirect-root
reset; run "$TMP" python3 "$PROBE" "$FHOST"
t_rc "a redirected root page is refused" 1
t_eq "redirect verdict" "$OUT" "NOT-STOCK identity"
t_eq "no redirect target is fetched" "$(fake_value "$FAKE_STATE" login_gets)" ""
stop_fake_checked

for scenario in oversized missing-marker; do
    start_fake "$scenario"
    reset; run "$TMP" python3 "$PROBE" "$FHOST"
    t_rc "$scenario root page is refused" 1
    t_eq "$scenario verdict" "$OUT" "NOT-STOCK identity"
    stop_fake_checked
done
reset; run "$TMP" python3 "$PROBE" "127.0.0.1:1"
t_rc "an unreachable host is not stock" 1
t_eq "unreachable verdict" "$OUT" "NOT-STOCK identity"
run "$TMP" python3 "$PROBE"
t_rc "the probe needs a host" 64
t_lacks "the probe prints no stock verdict without a host" "$OUT" "STOCK panda_breath"
t_lacks "the probe prints no open verdict without a host" "$OUT" "NOT-STOCK"
run "$TMP" python3 "$PROBE" "http://127.0.0.1:1"
t_rc "the probe refuses a URL in place of a host" 64

# ---- 4. first install: arguments and local image rules ---------------------------------------------------------------
# Contract: section 9.3. The install requires an explicit host, validates the image before any network call, refuses
# a device that is not stock, sends one raw POST /ota with both headers, and reports confirmed or not confirmed.
# Defect: an upload before validation, a default host, a wrong project or chip written to the only inactive slot.
# Gap: no device write runs. The stock handler response is a fixture.
reset; run "$BREPO" "$INST" breath
t_rc "install needs a host" 1; t_nocalls "install without a host makes no call"
run / "$LOCAL_INST" ''
t_rc "install refuses an empty host" 1; t_nocalls "empty host makes no call"
run / "$LOCAL_INST" h extra
t_rc "install refuses extra arguments" 1; t_nocalls "extra argument makes no call"
for bad in 'a/b' '-x' 'h;x' 'h h' 'h?x' 'h@x' 'h:99999999'; do
    reset; run / "$LOCAL_INST" "$bad"
    t_rc "install refuses host [$bad]" 1; t_nocalls "host [$bad] makes no call"
done
rm -f "$IMAGE"; reset; run / "$LOCAL_INST" panda-breath-red.iot
t_rc "install without an image" 1; t_nocalls "missing image makes no call"
# Every image rule stops before the network. Each row: description, then the maker arguments.
while IFS='|' read -r desc args; do
    [ -n "$desc" ] || continue
    reset; eval "breathe_image \"\$IMAGE\" $args"
    run / "$LOCAL_INST" panda-breath-red.iot
    t_rc "install refuses $desc" 1; t_nocalls "install with $desc makes no call"
done <<'EOT'
another project|other_fw 5 3 199 8192
the stock project|panda_breath 5 3 199 8192
an ESP32-C2 image|panda_breath_open 12 3 199 8192
chip ID 0|panda_breath_open 0 3 199 8192
an inverted revision range|panda_breath_open 5 199 3 8192
a flash mode other than DIO|panda_breath_open 5 3 199 8192 none 3 0x2F
2 MB flash parameters|panda_breath_open 5 3 199 8192 none 2 0x1F
a missing appended hash|panda_breath_open 5 3 199 8192 nohash
a missing app description|panda_breath_open 5 3 199 8192 nodesc
a bad segment checksum|panda_breath_open 5 3 199 8192 checksum
a bad appended hash|panda_breath_open 5 3 199 8192 sha
trailing data|panda_breath_open 5 3 199 8192 trailing
a signature block|panda_breath_open 5 3 199 8192 signature
one byte above the slot|panda_breath_open 5 3 199 1966096
EOT

# ---- 5. first install: stock recognition and one raw upload ----------------------------------------------------------
# Contract: only a recognized stock device receives one raw POST /ota with OTA-Type: ota_fw and
# Content-Type: application/octet-stream, with no redirect, multipart body, or retry. HTTP 200 alone is not a boot.
# Defect: an upload to the open firmware or a gzip stock device, a multipart or redirected upload, a second attempt,
# or a success claim before /api/info matches the image.
# Gap: curl is loopback only. TLS, the real stock handler, and the real 300 s boot time are untested.
for scenario in open stock-gzip; do
    breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
    start_fake "$scenario"
    reset; run / "$LOCAL_INST" "$FHOST"
    t_rc "install refuses the $scenario device" 1
    t_eq "install sends nothing to the $scenario device" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"
    stop_fake_checked
done

breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-ok
reset; run / "$LOCAL_INST" "$FHOST"
LOG=$(cat "$STUB_LOG")
t_rc "install of a stock device is confirmed" 0
t_has "install uses one raw upload" "$LOG" "-X POST -H OTA-Type: ota_fw -H Content-Type: application/octet-stream --data-binary @$IMAGE http://$FHOST/ota"
t_eq "install sends exactly one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_lacks "install sends no multipart body" "$LOG" " -F "
t_lacks "install sends no form flag" "$LOG" "--form"
t_lacks "install follows no redirect" "$LOG" " -L"
t_has "install bounds the connection" "$LOG" "--connect-timeout 10"
t_has "install bounds the upload" "$LOG" "-m 300"
t_has "install asks for the HTTP status" "$LOG" "-w"
t_eq "install sends both required headers to the fixture" "$(fake_value "$FAKE_STATE" ota_type)" "ota_fw"
t_eq "install sends the octet-stream content type" "$(fake_value "$FAKE_STATE" content_type)" "application/octet-stream"
t_eq "install sends the image body" "$(fake_value "$FAKE_STATE" upload_bytes)" "8192"
t_eq "install posts to /ota" "$(fake_value "$FAKE_STATE" post_path)" "/ota"
t_has "install names the external cut-off" "$OUT" "panda-pwr-red.iot"
t_has "install confirms the running project" "$OUT" "CONFIRMED: panda_breath_open 0.1.0"
t_lacks "install does not contact the PWR" "$LOG" "panda-pwr-red.iot"
for sentinel in "${SENTINELS[@]}"; do t_lacks "install output holds no $sentinel" "$OUT" "$sentinel"; done
stop_fake_checked

for scenario in upload-wrong-version upload-quiet; do
    breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
    start_fake "$scenario"
    reset; run / "$LOCAL_INST" "$FHOST"
    t_rc "$scenario is not confirmed" 1
    t_has "$scenario reports not confirmed" "$OUT" "NOT CONFIRMED"
    t_eq "$scenario sends one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
    t_no_line_start "$scenario does not claim a boot" "$OUT" "CONFIRMED:"
    t_eq "$scenario stops after 60 polls (300 s / 5 s)" "$(grep -c '^sleep 5$' "$STUB_LOG")" "60"
    stop_fake_checked
done

# Request time counts against the 300 s wait: with each /api/info GET costing 5 s, the wait ends after 30 polls.
breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-quiet
reset; STUB_INFO_SECONDS=5 run / "$LOCAL_INST" "$FHOST"
t_rc "a slow quiet device is not confirmed" 1
t_eq "a slow quiet device stops after 30 polls" "$(grep -c '^sleep 5$' "$STUB_LOG")" "30"
stop_fake_checked

breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-500
reset; run / "$LOCAL_INST" "$FHOST"
t_rc "an HTTP 500 upload is rejected" 1
t_has "the rejected upload reports the status" "$OUT" "HTTP 500"
t_eq "a rejected upload is sent once" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_no_line_start "a rejected upload claims no boot" "$OUT" "CONFIRMED:"
stop_fake_checked

breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-ok
reset; export STUB_POST_RC=28
run / "$LOCAL_INST" "$FHOST"
t_rc "an upload timeout is an unknown outcome" 1
t_eq "a timed-out upload is sent once" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_no_line_start "a timed-out upload claims no boot" "$OUT" "CONFIRMED:"
unset STUB_POST_RC
stop_fake_checked

# SIGTERM during the upload: the script exits 143, says it will not repeat, and never prints a success token.
run_signal() {
    local marker="$1" cwd="$2"; shift 2
    OUT=$(cd "$cwd" && PATH="$STUBS:$REAL_PATH" python3 - "$marker" "$@" <<'PY' 2>&1
import os, signal, subprocess, sys, time
marker, cmd = sys.argv[1], sys.argv[2:]
p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True, text=True)
end = time.monotonic() + 15
while time.monotonic() < end and not os.path.exists(marker):
    time.sleep(0.02)
os.killpg(p.pid, signal.SIGTERM)
try:
    out, _ = p.communicate(timeout=20)
except subprocess.TimeoutExpired:
    os.killpg(p.pid, signal.SIGKILL); out, _ = p.communicate(); out += "TIMEOUT\n"
print(out, end=""); print("RC=%d" % p.returncode)
PY
    )
    RC=${OUT##*RC=}; OUT=${OUT%RC=*}
}
breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-ok
reset; export STUB_POST_HANG=1
run_signal "$STUB_DIR/hang" / "$LOCAL_INST" "$FHOST"
t_rc "install exits 143 after SIGTERM during the upload" 143
t_has "install reports the interruption" "$OUT" "INTERRUPTED"
t_eq "install sends one upload before SIGTERM" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_no_line_start "install prints no success token after SIGTERM" "$OUT" "CONFIRMED:"
unset STUB_POST_HANG
stop_fake_checked

# ---- 6. stock restore ----------------------------------------------------------------------------------------------
# Contract: section 9.4. The pinned V1.0.4 hash and image header are checked before any device request. The device
# must run the open project on esp32c3, with the expected app-slot layout and no active output test. One raw POST
# follows; stock is confirmed through the bounded identity check; the temporary file is always removed.
# Defect: a device request before the hash check, an upload to the wrong device, an upload during an output test, a
# repeated upload, a leftover download, or a stock claim without an identity answer.
# Gap: the pinned URL is never downloaded (the stub supplies the file). TLS and the real stock image are untested.
STOCKIMG="$TMP/stock-v1.0.4.bin"
breathe_image "$STOCKIMG" panda_breath 5 3 199 1347680
RTMP="$TMP/restore-tmp"; mkdir -p "$RTMP"; export TMPDIR="$RTMP"
leftovers() { find "$RTMP" -name 'panda-breath-stock.*' | wc -l | tr -d ' '; }
reset; run / bash "$RST" h extra
t_rc "restore refuses extra arguments" 1; t_nocalls "extra restore argument makes no call"
for bad in 'a/b' '-x' 'h;x' 'h h'; do
    reset; run / "$RST" "$bad"
    t_rc "restore refuses host [$bad]" 1; t_nocalls "restore host [$bad] makes no call"
done

start_fake stock-plain
reset; unset STUB_SHA; export STUB_DL_FILE="$STOCKIMG"
run / "$RST" "$FHOST"
LOG=$(cat "$STUB_LOG")
t_rc "restore refuses a wrong download hash" 1
t_has "restore downloads only from the pinned URL" "$LOG" "https://raw.githubusercontent.com/bigtreetech/Panda_Breath/76642ab/Firmware/1.0.4/panda_breath_v1.0.4.bin"
t_lacks "restore does not contact the device after a bad hash" "$LOG" "http://$FHOST"
t_eq "restore makes no device request after a bad hash" "$(fake_value "$FAKE_STATE" requests)" ""
t_eq "restore removes its temporary file after a bad hash" "$(leftovers)" "0"
unset STUB_DL_FILE
# With the pinned hash accepted by the stub, the image rules still stop the restore before any device request.
while IFS='|' read -r desc args; do
    [ -n "$desc" ] || continue
    reset; eval "breathe_image \"\$TMP/bad-stock.bin\" $args"
    export STUB_DL_FILE="$TMP/bad-stock.bin" STUB_SHA="$PINNED_SHA"
    run / "$RST" "$FHOST"; LOG=$(cat "$STUB_LOG")
    t_rc "restore refuses $desc" 1
    t_lacks "restore with $desc makes no device request" "$LOG" "http://$FHOST"
    t_eq "restore with $desc removes its temporary file" "$(leftovers)" "0"
done <<'EOT'
an image of another project|panda_breath_open 5 3 199 8192
an ESP32-C2 image|panda_breath 12 3 199 8192
an inverted revision range|panda_breath 5 199 3 8192
a bad segment checksum|panda_breath 5 3 199 8192 checksum
a bad appended hash|panda_breath 5 3 199 8192 sha
trailing data|panda_breath 5 3 199 8192 trailing
an image above the app slot|panda_breath 5 3 199 1966096
EOT
reset; export STUB_DL_FILE="$TMP/bad-stock.bin" STUB_SHA="$PINNED_SHA"; printf 'stock-image\n' >"$TMP/bad-stock.bin"
run / "$RST" "$FHOST"
t_rc "restore refuses a download that is no image" 1
t_lacks "restore does not contact the device for a text file" "$(cat "$STUB_LOG")" "http://$FHOST"
t_eq "restore removes its temporary file after a text file" "$(leftovers)" "0"
stop_fake_checked

# Device and probe prerequisites. Each case sends no upload.
export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PINNED_SHA"
start_fake open --project other_fw
reset; run / "$RST" "$FHOST"
t_rc "restore refuses another open project" 1
t_eq "restore sends nothing to another project" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"
stop_fake_checked
start_fake open --chip esp32c2
reset; run / "$RST" "$FHOST"
t_rc "restore refuses another chip" 1
t_eq "restore sends nothing to another chip" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"
stop_fake_checked
for mode in missing bad-layout busy; do
    start_fake restore-ok --probe "$mode"
    reset; run / "$RST" "$FHOST"
    t_rc "restore refuses the probe report $mode" 1
    t_eq "restore sends nothing with probe $mode" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"
    stop_fake_checked
done

start_fake restore-ok
reset; run / "$RST" "$FHOST"
LOG=$(cat "$STUB_LOG")
t_rc "restore of the open firmware succeeds" 0
t_has "restore uploads once with both headers" "$LOG" "-X POST -H OTA-Type: ota_fw -H Content-Type: application/octet-stream --data-binary @"
t_eq "restore sends exactly one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_line_start "restore reports the stock answer" "$OUT" "CONFIRMED:"
t_eq "restore sends the stock image body" "$(fake_value "$FAKE_STATE" upload_bytes)" "1347680"
t_eq "restore removes its temporary file" "$(leftovers)" "0"
t_lacks "restore follows no redirect" "$LOG" " -L"
t_lacks "restore does not contact the PWR" "$LOG" "panda-pwr-red.iot"
for sentinel in "${SENTINELS[@]}"; do t_lacks "restore output holds no $sentinel" "$OUT" "$sentinel"; done
stop_fake_checked

start_fake restore-quiet
reset; run / "$RST" "$FHOST"
t_rc "restore without a stock answer is not confirmed" 1
t_has "restore reports not confirmed" "$OUT" "NOT CONFIRMED"
t_eq "restore sends one upload before the wait" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "restore removes its temporary file after the wait" "$(leftovers)" "0"
stop_fake_checked

start_fake restore-500
reset; run / "$RST" "$FHOST"
t_rc "restore reports an HTTP 500 upload" 1
t_eq "restore sends one upload on HTTP 500" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "restore removes its temporary file after HTTP 500" "$(leftovers)" "0"
stop_fake_checked

start_fake restore-ok
reset; export STUB_POST_RC=28
run / "$RST" "$FHOST"
t_rc "restore reports an upload timeout" 1
t_eq "restore sends one upload before a timeout" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "restore removes its temporary file after a timeout" "$(leftovers)" "0"
unset STUB_POST_RC
stop_fake_checked

start_fake restore-ok
reset; export STUB_POST_HANG=1
run_signal "$STUB_DIR/hang" / "$RST" "$FHOST"
t_rc "restore exits 143 after SIGTERM during the upload" 143
t_has "restore reports the interruption" "$OUT" "INTERRUPTED"
t_eq "restore sends one upload before SIGTERM" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "restore removes its temporary file after SIGTERM" "$(leftovers)" "0"
unset STUB_POST_HANG
stop_fake_checked

# Default host comes from product.conf. The stub fails the foreign host, so no network is used.
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PINNED_SHA"
run "$TMP" "$RST"
t_rc "restore fails without a device at the default host" 1
t_has "restore uses the Breath default host" "$(cat "$STUB_LOG")" "http://panda-breath-red.iot/api/info"
t_lacks "restore default does not contact the PWR" "$(cat "$STUB_LOG")" "panda-pwr-red.iot"
t_eq "restore default sends no upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"
unset TMPDIR STUB_DL_FILE STUB_SHA; reset

# ---- 7. read-only report ---------------------------------------------------------------------------------------------
# Contract: report.sh sends one GET /api/probe and prints the documented fields with python3 stdlib. It performs no
# POST and prints no credential value.
# Defect: a report that writes to the device, starts an output test, or prints a length-only NVS value.
# Gap: the report is a text format. Only the named fields and the absence of sentinels are asserted.
start_fake probe-ok
reset; run "$TMP" "$REPORT" "$FHOST"
LOG=$(cat "$STUB_LOG")
t_rc "report of a probe document succeeds" 0
t_has "report prints the schema version" "$OUT" "schema_version: 1"
t_has "report prints the project" "$OUT" "project: panda_breath_open"
t_has "report prints the active level with its label" "$OUT" "boot.gpio18.active_level_evidence: inferred"
t_has "report prints the conservative temperature" "$OUT" "adc.channels[0].conservative_temperature_c: 25.5"
t_has "report prints the mains frequency label" "$OUT" "zero_cross.mains_frequency_hz_assuming_two_edges: 50.0"
t_has "report prints the output state" "$OUT" "outputs.state: idle"
t_has "report reads /api/probe once" "$LOG" "http://$FHOST/api/probe"
t_eq "report sends exactly one request" "$(grep -c '^curl ' "$STUB_LOG")" "1"
t_lacks "report sends no POST" "$LOG" "-X POST"
for sentinel in "${SENTINELS[@]}"; do t_lacks "report output holds no $sentinel" "$OUT" "$sentinel"; done
stop_fake_checked

start_fake probe-busy
reset; run "$TMP" "$REPORT" "$FHOST"
t_rc "report still reads an active test" 0
t_has "report prints the active output state" "$OUT" "outputs.state: heater_pulse"
t_has "report prints the heater command" "$OUT" "outputs.heater_commanded_on: true"
t_lacks "report sends no POST during an active test" "$(cat "$STUB_LOG")" "-X POST"
stop_fake_checked

for scenario in probe-error probe-bad-json; do
    start_fake "$scenario"
    reset; run "$TMP" "$REPORT" "$FHOST"
    t_rc "report fails on $scenario" 1
    t_lacks "report sends no POST on $scenario" "$(cat "$STUB_LOG")" "-X POST"
    stop_fake_checked
done
reset; run "$TMP" "$REPORT"
t_rc "report fails without a device at the default host" 1
t_has "report uses the Breath default host" "$(cat "$STUB_LOG")" "http://panda-breath-red.iot/api/probe"
t_eq "report default sends no POST" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"

# ---- 8. static rules -------------------------------------------------------------------------------------------------
# Contract: no upload retry, no redirect following, no multipart form, no flash tool or remote shell, no reset
# command, one pinned hash and URL, and no request to the PWR. The stock probe has no WebSocket client (amendment A3).
# Defect: a second upload loop, an unlogged -L, a flash tool call, or a PWR request can write the wrong device or
# break the no-device rule.
# Gap: the scan skips comment and echo lines, so a future message that names the PWR is allowed. The stub logs check
# that no run made such a request.
for k in install-from-stock restore-stock; do
    CODE=$(grep -vE '^[[:space:]]*(#|echo)' "$BREPO/products/breath/tools/$k.sh")
    t_eq "breath $k calls no flash tool, shell, or reset" \
        "$(grep -cE 'esptool|write.flash|erase|idf\.py|[[:space:]]ssh |scp |wget|reboot|esp_restart|/cmd' <<<"$CODE")" "0"
    t_eq "breath $k posts exactly one upload" "$(grep -c -- '-X POST' <<<"$CODE")" "1"
    t_eq "breath $k has no upload loop" \
        "$(grep -cE '^[[:space:]]*(for|while|until)[^#]*(-X POST|/ota)' <<<"$CODE")" "0"
    t_eq "breath $k follows no redirect" "$(grep -cE -- '(-L([[:space:]]|$)|--location)' <<<"$CODE")" "0"
    t_eq "breath $k sends no multipart body" "$(grep -cE -- '(-F[[:space:]]|--form)' <<<"$CODE")" "0"
    t_eq "breath $k requests nothing from the PWR" "$(grep -c 'panda-pwr-red.iot' <<<"$CODE")" "0"
done
t_eq "breath restore pins the V1.0.4 hash" \
    "$(grep -c "STOCK_SHA=\"$PINNED_SHA\"" "$BREPO/products/breath/tools/restore-stock.sh")" "1"
t_eq "breath restore pins one stock URL" \
    "$(grep -c 'Firmware/1.0.4/panda_breath_v1.0.4.bin' "$BREPO/products/breath/tools/restore-stock.sh")" "1"
t_eq "breath install holds no download URL" \
    "$(grep -c 'https://' "$BREPO/products/breath/tools/install-from-stock.sh")" "0"
t_eq "breath stock probe opens no WebSocket" \
    "$(grep -ciE 'import websocket|sec-websocket|upgrade: websocket|GET /ws' "$BREPO/products/breath/tools/stock_probe.py")" "0"
t_eq "breath report sends no POST code path" \
    "$(grep -c -- '-X POST' "$BREPO/products/breath/tools/report.sh")" "0"

echo "passed: $PASS, failed: $FAIL"
[ "$FAIL" -eq 0 ]
