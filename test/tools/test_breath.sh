#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Contract this file protects: contract.md sections 9.1 to 9.5, as amendment A3 replaces stock recognition. It covers
# image validation, HTTP-only stock recognition, one raw upload, the bounded /api/info boot check, the pinned-hash
# restore, the heater idle gate, and the credential rule.
# Defect that makes it fail: an upload before local validation, a client that follows a redirect or posts twice, a
# multipart upload, a missing OTA-Type header, a hash check after device access, a temporary file that stays behind,
# a restore during an active heater or blower, a stock page whose credential sentinel reaches stdout or stderr, or
# any script that contacts the PWR. Each defect writes a device or leaks a credential. A boot wait that does not stop
# at its deadline, or a restore that exits 0 without a stock answer, gives the operator a wrong result.
# A stub sleep and a stub date make every boot wait a poll count on a controlled clock, so no case waits on real time.
# Why no stronger existing test covers it: test/tools/run.sh stubs curl, and its only device fixtures speak the PWR
# JSON /get_state and the Jetpack /ws protocols. No fixture there serves the Breath plain-HTML identity, gzip refusal,
# heater state, or POST /ota. No real Breath session is authorized here, and a device check cannot prove the offline
# request shape.
# Assertions use exit status, request counts, and fixture records. Message text is not compared.
# Usage: bash test/tools/test_breath.sh        (it prints "passed: N, failed: M" and exits 1 on a failure)
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
# A failed mktemp must stop the run: an empty TMP would resolve to the working directory, which the exit trap deletes.
TMP="$(mktemp -d "${TMPDIR:-/tmp}/panda-breath-test.XXXXXX")" || { echo "FAIL: mktemp under ${TMPDIR:-/tmp}" >&2; exit 2; }
TMP="$(cd "$TMP" && pwd -P)" || exit 2
# Path without the stubs. The sha256sum stub falls back to it.
REAL_PATH="$PATH"; export REAL_PATH
STUBS="$TMP/stubs"; mkdir -p "$STUBS" "$TMP/state"
export STUB_LOG="$TMP/stub.log" STUB_DIR="$TMP/state" STUB_REQLOG="$TMP/requests.log"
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
out=""; url=""; method="GET"; writeout=""; body=""; fail=0; follow=0; retries=0; hdrs=(); args=("$@")
for ((i = 0; i < ${#args[@]}; i++)); do
    case "${args[i]}" in
        -o) i=$((i + 1)); out="${args[i]}" ;;
        -X) i=$((i + 1)); method="${args[i]}" ;;
        -H) i=$((i + 1)); hdrs+=("${args[i]}") ;;
        -w) i=$((i + 1)); writeout="${args[i]}" ;;
        --data-binary) i=$((i + 1)); body="${args[i]}" ;;
        --location) follow=1 ;;
        --retry=*) retries="${args[i]#--retry=}" ;;
        --retry) i=$((i + 1)); retries="${args[i]}" ;;
        -*) # Short option cluster, such as -fsSL: every flag in it takes effect.
            case "${args[i]}" in *f*) fail=1 ;; esac
            case "${args[i]}" in *L*) follow=1 ;; esac ;;
        http://* | https://*) url="${args[i]}" ;;
    esac
done
# A slow device: each GET of /api/info costs STUB_INFO_SECONDS on the controlled clock.
if [ -n "${STUB_INFO_SECONDS:-}" ] && [ "$method" = "GET" ] && [[ "$url" == */api/info ]]; then
    echo $(( $(cat "$STUB_DIR/clock") + STUB_INFO_SECONDS )) >"$STUB_DIR/clock"
fi
if [ "$method" = "POST" ] && [ -n "${STUB_POST_HANG:-}" ]; then
    # STUB_NOTIFY is the FIFO that tells run_signal the upload is in flight.
    [ -z "${STUB_NOTIFY:-}" ] || printf 'hang\n' >"$STUB_NOTIFY"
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
host="${hostport%%:*}"; port="${hostport##*:}"; path="${url#http://$hostport}"
exec python3 - "$host" "$port" "$method" "$path" "$out" "$writeout" "$fail" "$body" "$follow" "$retries" "${hdrs[@]}" <<'PY'
import os
import socket
import sys

# One HTTP/1.1 request over a fresh connection, which is what the loopback fixtures serve: every answer carries its
# length and closes the connection, so the body runs to the end of the stream. A socket client also starts faster
# than http.client, which matters because a boot poll starts this stub once per poll. The bash part of the stub has
# already checked and split the host, so no URL parser is needed here. The stub honours -L/--location and --retry, so
# a script that adds either option makes the fixture serve, and record, the extra request.
host, port, method, path, out, writeout, fail, body, follow, retries = sys.argv[1:11]
headers = {}
for item in sys.argv[11:]:
    if ":" in item:
        name, value = item.split(":", 1)
        headers[name.strip()] = value.strip()
data = None
if body.startswith("@"):
    with open(body[1:], "rb") as handle:
        data = handle.read()
elif body:
    data = body.encode()


def request(req_method, req_path, req_data):
    """Sends one request and returns its status, lowercase header map, and body."""
    # Request head: the request line, the host, the caller headers, and the exact body length.
    lines = ["%s %s HTTP/1.1" % (req_method, req_path), "Host: %s:%s" % (host, port), "Connection: close"]
    lines += ["%s: %s" % (name, value) for name, value in headers.items()]
    if req_data is not None:
        lines.append("Content-Length: %d" % len(req_data))
    head = ("\r\n".join(lines) + "\r\n\r\n").encode("iso-8859-1")
    try:
        with socket.create_connection((host, int(port)), timeout=20) as sock:
            sock.sendall(head + (req_data or b""))
            # Whole answer: the head, then the body up to the end of the stream.
            answer = bytearray()
            while True:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                answer += chunk
        answer_head, _, payload = bytes(answer).partition(b"\r\n\r\n")
        status = int(answer_head.split(b"\r\n", 1)[0].split(b" ")[1])
    except (OSError, IndexError, ValueError):
        sys.exit(7)
    answer_headers = {}
    for line in answer_head.decode("iso-8859-1").split("\r\n")[1:]:
        name, sep, value = line.partition(":")
        if sep:
            answer_headers[name.strip().lower()] = value.strip()
    return status, answer_headers, payload


# Every request this stub sends, one line each. The test asserts the request boundary here, because this file is
# complete when the stub exits.
request_log = os.environ.get("STUB_REQLOG", os.devnull)
redirects = 0
attempt = 0
while True:
    with open(request_log, "a", encoding="ascii") as log:
        log.write("%s %s\n" % (method, path))
    status, answer_headers, payload = request(method, path, data)
    location = answer_headers.get("location", "")
    if follow == "1" and location and status in (301, 302, 303, 307, 308) and redirects < 10:
        # curl -L repeats the request at the Location target. A 301, 302, or 303 drops the method and the body; a 307
        # or 308 keeps both. The fixture sends an absolute path target only.
        if status in (301, 302, 303):
            method, data = "GET", None
        path = location
        redirects += 1
        continue
    if status >= 500 and attempt < int(retries or 0):
        # curl --retry repeats a request that failed with a server error. Each attempt is recorded above.
        attempt += 1
        continue
    break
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

# Clears the stub log, the recorded request lines, the fixture marker, and the one-shot STUB_* answers. The download
# file and hash stay set until a test changes them, because the restore cases share one stock image.
reset() {
    : >"$STUB_LOG"; : >"$STUB_REQLOG"
    unset STUB_DL_TEXT STUB_POST_RC STUB_POST_HANG
}
# Runs a command with the stubs first on PATH. Sets OUT (stdout and stderr) and RC.
run() { local cwd="$1"; shift; OUT=$(cd "$cwd" && PATH="$STUBS:$REAL_PATH" timeout 60 "$@" 2>&1); RC=$?; }

# ---- fixture control ------------------------------------------------------------------------------------------------
stop_fake() {
    if [ -n "$FAKE_PID" ]; then kill "$FAKE_PID" 2>/dev/null; wait "$FAKE_PID" 2>/dev/null; FAKE_PID=""; fi
}
# Starts one fixture scenario and blocks on a FIFO until it publishes its port. Sets FAKE_STATE, FAKE_LOG, and FHOST.
# The read has a bounded wait; there is no polling sleep.
start_fake() {
    local scenario="$1"; shift
    stop_fake
    local dir; dir=$(mktemp -d "$TMP/fake.XXXXXX")
    FAKE_STATE="$dir/state"; FAKE_LOG="$dir/server.log"
    local fifo="$dir/port.fifo"
    mkfifo "$fifo"
    python3 "$ROOT/test/tools/fake_breath_stock.py" --scenario "$scenario" --state "$FAKE_STATE" --notify "$fifo" "$@" \
        >"$FAKE_LOG" 2>&1 &
    FAKE_PID=$!
    local port; port=$(timeout 10 cat "$fifo") || true
    rm -f "$fifo"
    if [ -z "$port" ]; then
        echo "FAIL: fixture $scenario did not start: $(cat "$FAKE_LOG")"
        FAIL=$((FAIL + 1)); FAKE_PID=""; return 1
    fi
    FHOST="127.0.0.1:$port"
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
cp "$ROOT"/tools/*.sh "$ROOT"/tools/*.py "$BREPO/tools/"
cp -r "$ROOT/products/breath/tools" "$BREPO/products/breath/"
cp "$ROOT/products/breath/CMakeLists.txt" "$ROOT/products/breath/product.conf" "$ROOT/products/breath/partitions.csv" \
    "$BREPO/products/breath/"
chmod +x "$BREPO/tools/"*.sh "$BREPO/products/breath/tools/"*.sh "$BREPO/products/breath/tools/"*.py
INST="$BREPO/tools/install-from-stock.sh"
LOCAL_INST="$BREPO/products/breath/tools/install-from-stock.sh"
RST="$BREPO/products/breath/tools/restore-stock.sh"
PROBE="$BREPO/products/breath/tools/stock_probe.py"
IMAGE="$BREPO/dist/breath/panda_breath_open.bin"
# The quiet-device cases reach the end of the boot wait, so they run a copy of each wait script with a shorter deadline:
# four 5 s polls for the install and two for the restore. Each of those cases asserts its literal poll count, so a
# changed poll interval or deadline arithmetic fails it. The shipped 300 s deadline is not rewritten for the cases that
# end at the first poll.
QUIET_INST="$BREPO/products/breath/tools/install-from-stock-20s.sh"
QUIET_RST="$BREPO/products/breath/tools/restore-stock-10s.sh"
cp "$LOCAL_INST" "$QUIET_INST"; cp "$RST" "$QUIET_RST"
sed -i 's/^WAIT_SECONDS=300$/WAIT_SECONDS=20/' "$QUIET_INST"
sed -i 's/^WAIT_SECONDS=300$/WAIT_SECONDS=10/' "$QUIET_RST"
grep -qx 'WAIT_SECONDS=20' "$QUIET_INST" || { echo "FAIL: the short-wait install copy was not created"; exit 1; }
grep -qx 'WAIT_SECONDS=10' "$QUIET_RST" || { echo "FAIL: the short-wait restore copy was not created"; exit 1; }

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
# Contract: the real breath metadata resolves to project panda_breath_open, the version in CMakeLists.txt, and host
# panda-breath-red.iot. Resolution happens before external work.
# Defect: a wrong project or host makes every install target the wrong image or host.
# Gap: build.sh and the CMake configure are not run here, and the family line and slot size are not inspected. The
# product build checks them.
OUT=$(cd "$BREPO" && bash -c 'source "$1/tools/product.sh"; product_load breath; echo "$PRODUCT|$PDIR|$PROJECT|$VERSION|$DEFAULT_HOST"' _ "$BREPO" 2>&1)
RC=$?
t_rc "breath metadata resolves" 0
# The version is not part of this contract: CMakeLists.txt is its only source, and test/tools/run.sh checks the version parse.
WANT_VER=$(sed -n 's/^set(PROJECT_VER "\(.*\)")$/\1/p' "$ROOT/products/breath/CMakeLists.txt")
t_eq "breath identity" "$OUT" "breath|$BREPO/products/breath|panda_breath_open|$WANT_VER|panda-breath-red.iot"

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
t_has "install bounds the connection" "$LOG" "--connect-timeout 10"
t_has "install bounds the upload" "$LOG" "-m 300"
t_has "install asks for the HTTP status" "$LOG" "-w"
t_eq "install sends both required headers to the fixture" "$(fake_value "$FAKE_STATE" ota_type)" "ota_fw"
t_eq "install sends the octet-stream content type" "$(fake_value "$FAKE_STATE" content_type)" "application/octet-stream"
t_eq "install sends the image body" "$(fake_value "$FAKE_STATE" upload_bytes)" "8192"
t_eq "install posts to /ota" "$(fake_value "$FAKE_STATE" post_path)" "/ota"
t_lacks "install does not contact the PWR" "$LOG" "panda-pwr-red.iot"
for sentinel in "${SENTINELS[@]}"; do t_lacks "install output holds no $sentinel" "$OUT" "$sentinel"; done
stop_fake_checked

for scenario in upload-wrong-version upload-quiet; do
    breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
    start_fake "$scenario"
    reset; run / "$QUIET_INST" "$FHOST"
    t_rc "$scenario is not confirmed" 1
    t_eq "$scenario sends one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
    t_eq "$scenario stops after 4 polls (20 s / 5 s)" "$(grep -c '^sleep 5$' "$STUB_LOG")" "4"
    stop_fake_checked
done

# Request time counts against the wait: with each /api/info GET costing 5 s, the 20 s wait ends after 2 polls. A wait
# that ignored the request time would poll 4 times.
breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-quiet
reset; STUB_INFO_SECONDS=5 run / "$QUIET_INST" "$FHOST"
t_rc "a slow quiet device is not confirmed" 1
t_eq "a slow quiet device stops after 2 polls" "$(grep -c '^sleep 5$' "$STUB_LOG")" "2"
stop_fake_checked

breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-500
reset; run / "$LOCAL_INST" "$FHOST"
t_rc "an HTTP 500 upload is rejected" 1
t_eq "a rejected upload is sent once" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "a rejected upload is posted once at the request boundary" "$(grep -c '^POST /ota$' "$STUB_REQLOG")" "1"
stop_fake_checked

# Contract: one POST /ota and no request to the Location target of a 302. Defect: a client that follows the redirect of
# a captive portal and writes the image to another path, or that repeats the upload. The stub honours -L and
# --location, and the fixture records a request to /ota-target, so following the redirect adds a request line here.
breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-redirect
reset; run / "$LOCAL_INST" "$FHOST"
t_rc "an upload 302 is not accepted" 1
t_eq "a redirected upload is posted once" "$(grep -c '^POST /ota$' "$STUB_REQLOG")" "1"
t_eq "a redirected upload never requests the Location target" "$(grep -c '^GET /ota-target$' "$STUB_REQLOG")" "0"
stop_fake_checked

breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-ok
reset; export STUB_POST_RC=28
run / "$LOCAL_INST" "$FHOST"
t_rc "an upload timeout is an unknown outcome" 1
t_eq "a timed-out upload is sent once" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
unset STUB_POST_RC
stop_fake_checked

# SIGTERM during the upload: the script exits 143 and does not repeat the upload.
run_signal() {
    local cwd="$1"; shift
    local notify="$TMP/signal-$$-$RANDOM.fifo"
    rm -f "$notify"; mkfifo "$notify"
    OUT=$(cd "$cwd" && PATH="$STUBS:$REAL_PATH" STUB_NOTIFY="$notify" python3 - "$notify" "$@" <<'PY' 2>&1
import os, select, signal, subprocess, sys
notify, cmd = sys.argv[1], sys.argv[2:]
fd = os.open(notify, os.O_RDWR | os.O_NONBLOCK)
p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True, text=True)
ready, _, _ = select.select([fd], [], [], 15)
if ready:
    os.read(fd, 64)
os.killpg(p.pid, signal.SIGTERM)
try:
    out, _ = p.communicate(timeout=20)
except subprocess.TimeoutExpired:
    os.killpg(p.pid, signal.SIGKILL); out, _ = p.communicate(); out += "TIMEOUT\n"
os.close(fd)
print(out, end=""); print("RC=%d" % p.returncode)
PY
    )
    RC=${OUT##*RC=}; OUT=${OUT%RC=*}
    rm -f "$notify"
}
breathe_image "$IMAGE" panda_breath_open 5 3 199 8192
start_fake upload-ok
reset; export STUB_POST_HANG=1
run_signal / "$LOCAL_INST" "$FHOST"
t_rc "install exits 143 after SIGTERM during the upload" 143
t_eq "install sends one upload before SIGTERM" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
unset STUB_POST_HANG
stop_fake_checked

# ---- 6. stock restore ----------------------------------------------------------------------------------------------
# Contract: section 9.4. The pinned V1.0.4 hash and image header are checked before any device request. The device
# must run the open project on esp32c3, with an idle heater and a stopped blower. One raw POST follows; stock is
# confirmed through the bounded identity check; the temporary file is always removed.
# Defect: a device request before the hash check, an upload to the wrong device, an upload while the heater or blower
# runs, a repeated upload, a leftover download, or a stock claim without an identity answer.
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
start_fake state-busy --busy heater
reset; run / "$RST" "$FHOST"
t_rc "restore refuses a running heater" 1
t_eq "restore sends nothing while the heater runs" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"
stop_fake_checked
start_fake state-busy --busy blower
reset; run / "$RST" "$FHOST"
t_rc "restore refuses a running blower" 1
t_eq "restore sends nothing while the blower runs" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"
stop_fake_checked
start_fake state-busy --busy both
reset; run / "$RST" "$FHOST"
t_rc "restore refuses a running heater and blower" 1
t_eq "restore sends nothing while both outputs run" "$(grep -c -- '-X POST' "$STUB_LOG")" "0"
stop_fake_checked

start_fake state-idle
reset; run / "$RST" "$FHOST"
LOG=$(cat "$STUB_LOG")
t_rc "restore of the open firmware succeeds" 0
t_has "restore uploads once with both headers" "$LOG" "-X POST -H OTA-Type: ota_fw -H Content-Type: application/octet-stream --data-binary @"
t_eq "restore sends exactly one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "restore sends the stock image body" "$(fake_value "$FAKE_STATE" upload_bytes)" "1347680"
t_eq "restore removes its temporary file" "$(leftovers)" "0"
t_lacks "restore does not contact the PWR" "$LOG" "panda-pwr-red.iot"
for sentinel in "${SENTINELS[@]}"; do t_lacks "restore output holds no $sentinel" "$OUT" "$sentinel"; done
stop_fake_checked

start_fake restore-quiet
reset; run / "$QUIET_RST" "$FHOST"
t_rc "restore without a stock answer is not confirmed" 1
t_eq "restore sends one upload before the wait" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "restore stops after 2 polls (10 s / 5 s)" "$(grep -c '^sleep 5$' "$STUB_LOG")" "2"
t_eq "restore removes its temporary file after the wait" "$(leftovers)" "0"
stop_fake_checked

start_fake restore-500
reset; run / "$RST" "$FHOST"
t_rc "restore reports an HTTP 500 upload" 1
t_eq "restore sends one upload on HTTP 500" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "restore posts once at the request boundary on HTTP 500" "$(grep -c '^POST /ota$' "$STUB_REQLOG")" "1"
t_eq "restore removes its temporary file after HTTP 500" "$(leftovers)" "0"
stop_fake_checked

# Contract: the restore POSTs once and never requests the Location target of a 302. Defect: a restore that follows the
# redirect of a captive portal and writes the stock image to another path, or that repeats the upload.
start_fake restore-redirect
reset; run / "$RST" "$FHOST"
t_rc "a restore upload 302 is not accepted" 1
t_eq "a redirected restore posts once" "$(grep -c '^POST /ota$' "$STUB_REQLOG")" "1"
t_eq "a redirected restore never requests the Location target" "$(grep -c '^GET /ota-target$' "$STUB_REQLOG")" "0"
t_eq "a redirected restore removes its temporary file" "$(leftovers)" "0"
stop_fake_checked

start_fake state-idle
reset; export STUB_POST_RC=28
run / "$RST" "$FHOST"
t_rc "restore reports an upload timeout" 1
t_eq "restore sends one upload before a timeout" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "restore removes its temporary file after a timeout" "$(leftovers)" "0"
unset STUB_POST_RC
stop_fake_checked

start_fake state-idle
reset; export STUB_POST_HANG=1
run_signal / "$RST" "$FHOST"
t_rc "restore exits 143 after SIGTERM during the upload" 143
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

echo "passed: $PASS, failed: $FAIL"
[ "$FAIL" -eq 0 ]
