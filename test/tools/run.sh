#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Offline tests for tools/product.sh, the root scripts in tools/, and the stock tools in products/*/tools/.
# Usage: bash test/tools/run.sh
# Contract this file protects: the tool scripts at their external boundaries. A script loads the documented product
# metadata, dispatches the product-local child, builds and packages the image of its family, and reaches a device only
# after it validates the image and the identity of the device. The product variables a script sets, the child it runs,
# the requests it records, and the files it leaves are the contract. Message text is not compared.
# Defect that makes it fail: a resolver that runs or accepts metadata the documented rules refuse (or refuses one they
# accept), a build that names the package from a version or a slot size other than the product's, or an upload that
# runs before the image and device checks. Each defect ships a package the device cannot boot, writes a wrong image, or
# sends a request that reaches another product. A metadata rule that drifts breaks every build and every update.
# Why no stronger existing test covers it: test/host/ota/test_ota.c checks the image head, chip ID, and revision range
# of the C parser, so it covers the image-head rules alone and never runs a shell script. For shell code, these cases
# are the only coverage for product resolution, target dispatch, package output, and the Jetpack v2 and PWR stock
# install and restore paths. No device write is authorized here, and a live device could not show the request shape or
# the files a failure leaves behind.
# Every case runs in a temporary repository-shaped fixture that holds copies of the real scripts and made-up products.
# curl, date, docker, bun, sleep, ssh, scp, and wget are replaced by stubs that log their calls. The date and sleep
# stubs also form a controlled clock, so a wait is asserted as a poll count and no case waits on real time. Nothing
# touches a device, the network, Docker, or the real dist/ and build/ folders. Rejection cases also assert that the
# stub log is empty.
# gen_corpus.py writes a corpus of product.conf and CMakeLists.txt files. Each case is built as a member of one input
# class, and that class fixes its expected result, so the corpus is not a second copy of the shell parser.
# fake_stock_ws.py serves the stock Jetpack v2 /ws and POST /ota flow on 127.0.0.1 for the upload client tests.
# Sections 9b and 13 cover the family-aware packaging and the real PWR product files, install, and restore scripts.
# Section 13 sends SIGTERM to a script whose curl stub hangs, and uses synthetic ESP32-C2 images with valid checksums.
# Section 14 runs test/tools/test_breath.sh, which has its own loopback fixture, stub curl, and synthetic ESP32-C3 images.
# Justification rule: each numbered group names the contract it protects, a plausible defect it detects, and the stronger
# coverage that is absent. A rejection is asserted by its exit status, its recorded requests, or the files it leaves,
# not by its message text.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
# A failed mktemp must stop the run: an empty TMP would resolve to the working directory, which the exit trap deletes.
TMP="$(mktemp -d "${TMPDIR:-/tmp}/panda-tools-test.XXXXXX")" || { echo "FAIL: mktemp under ${TMPDIR:-/tmp}" >&2; exit 2; }
TMP="$(cd "$TMP" && pwd -P)" || exit 2
trap 'rm -rf "$TMP"' EXIT
# Path without the stubs. The sha256sum stub falls back to it.
REAL_PATH="$PATH"; export REAL_PATH
STUBS="$TMP/stubs"; mkdir -p "$STUBS" "$TMP/state"
export STUB_LOG="$TMP/stub.log" STUB_DIR="$TMP/state"
# Stock image hash that tools restore-stock.sh pins. The sha256sum stub reports it when STUB_SHA is set.
PINNED_SHA="e77549a31714cfa14e3632713e10232c93604eb4a84d0ce37434c7fab08e6c9a"
# Build string that the test images carry and the stub /api/info answers report.
BUILD="Nov 3 2026 19:00:00"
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
cat >"$STUBS/curl" <<'EOS'
#!/usr/bin/env bash
# Stub curl: logs the call and answers from STUB_* variables. /api/info answers differ before and after a POST /ota.
echo "curl $*" >>"$STUB_LOG"
args=("$@"); out=""; url=""
for ((i = 0; i < ${#args[@]}; i++)); do
    case "${args[i]}" in
        -o) out="${args[i + 1]}" ;;
        http://* | https://*) url="${args[i]}" ;;
    esac
done
case "$url" in
    */api/info)
        if [ -e "$STUB_DIR/uploaded" ]; then body="${STUB_INFO_AFTER:-}"; else body="${STUB_INFO_BEFORE:-}"; fi
        [ -n "$body" ] || exit 22
        printf '%s' "$body"; exit 0 ;;
    */get_state)
        if [ -e "$STUB_DIR/uploaded" ]; then body="${STUB_STATE_AFTER:-}"; else body="${STUB_STATE_BEFORE:-}"; fi
        [ -n "$body" ] || exit 22
        printf '%s' "$body"; exit 0 ;;
    */setotadata | */ota)
        # STUB_HANG blocks until the test signals the script. STUB_NOTIFY is the FIFO that tells run_signal the upload
        # is in flight. STUB_CURL_RC is a curl failure, for example 28 for a timeout.
        if [ -n "${STUB_HANG:-}" ]; then
            [ -z "${STUB_NOTIFY:-}" ] || printf 'hang\n' >"$STUB_NOTIFY"
            for ((i = 0; i < 300; i++)); do PATH="$REAL_PATH" sleep 0.1; done
            exit 0
        fi
        if [ -n "${STUB_CURL_RC:-}" ]; then exit "$STUB_CURL_RC"; fi
        : >"$STUB_DIR/uploaded"
        case "$url" in
            */setotadata) printf '%s\n%s' "${STUB_SETOTA_BODY-update succeed}" "${STUB_OTA_CODE:-200}" ;;
            *) printf '{}\n%s' "${STUB_OTA_CODE:-200}" ;;
        esac
        exit 0 ;;
    https://*) if [ -n "$out" ]; then if [ -n "${STUB_DL_FILE:-}" ]; then cp "$STUB_DL_FILE" "$out"; else echo stock-image >"$out"; fi; fi; exit 0 ;;
    */) if [ "${STUB_STOCK_PAGE:-0}" = 1 ]; then echo "<title>${STUB_STOCK_TITLE:-Panda Status V1}</title>"; exit 0; fi; exit 22 ;;
esac
exit 22
EOS
cat >"$STUBS/docker" <<'EOS'
#!/usr/bin/env bash
# Stub docker: logs the call and writes the fake firmware image named by STUB_BUILD_OUT.
echo "docker $*" >>"$STUB_LOG"
# Records whether the file named by STUB_PROBE exists when the build container starts.
if [ -n "${STUB_PROBE:-}" ]; then
    if [ -e "$STUB_PROBE" ]; then echo present >"$STUB_DIR/probe"; else echo absent >"$STUB_DIR/probe"; fi
fi
if [ -n "${STUB_BUILD_OUT:-}" ]; then
    mkdir -p "$(dirname "$STUB_BUILD_OUT")"; head -c "${STUB_BUILD_SIZE:-100}" /dev/zero >"$STUB_BUILD_OUT"
fi
EOS
cat >"$STUBS/bun" <<'EOS'
#!/usr/bin/env bash
echo "bun $*" >>"$STUB_LOG"
EOS
# Controlled clock: the PWR restore waits with date +%s and sleep, so the sleep stub advances a fake clock instead of
# waiting. Every case that checks the wait counts polls on this clock, and no case waits on real time. The stubs use
# sh rather than bash because a poll spends most of its time starting them.
echo 1000000 >"$STUB_DIR/clock"
cat >"$STUBS/sleep" <<'EOS'
#!/bin/sh
# Stub sleep: logs the call and advances the fake clock by whole seconds. Other arguments, such as 0.1, add nothing.
echo "sleep $*" >>"$STUB_LOG"
read -r now <"$STUB_DIR/clock"
echo $(( now + ${1%%.*} )) >"$STUB_DIR/clock"
EOS
cat >"$STUBS/date" <<'EOS'
#!/bin/sh
# Stub date: answers the fake clock for +%s and runs the real tool for every other format.
if [ "$*" = "+%s" ]; then read -r now <"$STUB_DIR/clock"; echo "$now"; else PATH="$REAL_PATH" exec date "$@"; fi
EOS
cat >"$STUBS/sha256sum" <<'EOS'
#!/usr/bin/env bash
# Stub sha256sum: reports the pinned stock hash when STUB_SHA is set, and runs the real tool otherwise.
if [ -n "${STUB_SHA:-}" ]; then echo "$STUB_SHA  $1"; exit 0; fi
PATH="$REAL_PATH" exec sha256sum "$@"
EOS
for tool in ssh scp wget uvx esptool esptool.py; do
    printf '#!/usr/bin/env bash\necho "%s $*" >>"$STUB_LOG"\nexit 99\n' "$tool" >"$STUBS/$tool"
done
chmod +x "$STUBS"/*

# Clears the stub log, the upload flag, and the STUB_* answers.
reset() {
    : >"$STUB_LOG"; rm -f "$STUB_DIR/uploaded" "$STUB_DIR/probe"
    unset STUB_INFO_BEFORE STUB_INFO_AFTER STUB_STOCK_PAGE STUB_STOCK_TITLE STUB_OTA_CODE STUB_SHA STUB_BUILD_OUT STUB_BUILD_SIZE STUB_PROBE
    unset STUB_STATE_BEFORE STUB_STATE_AFTER STUB_SETOTA_BODY STUB_CURL_RC STUB_HANG STUB_DL_FILE
}
# Runs a command in a directory with the stubs first on PATH. Sets OUT (stdout and stderr) and RC.
run() { local cwd="$1"; shift; OUT=$(cd "$cwd" && PATH="$STUBS:$REAL_PATH" timeout 30 "$@" 2>&1); RC=$?; }
# Sources the helper of one fixture under strict shell options and evals code. Sets OUT and RC. CWD sets the directory.
sh_in() {
    local repo="$1" code="$2"
    OUT=$(cd "${CWD:-$TMP}" && PATH="$STUBS:$REAL_PATH" bash -c 'set -euo pipefail; source "$1/tools/product.sh"; eval "$2"' _ "$repo" "$code" 2>&1)
    RC=$?
}
# Prints the five product variables in one line.
SHOW='echo "$PRODUCT|$PDIR|$PROJECT|$VERSION|$DEFAULT_HOST"'
# Prints the five product variables concatenated in brackets, which is "[]" when all are empty.
EMPTY='echo "[$PRODUCT$PDIR$PROJECT$VERSION$DEFAULT_HOST]"'

# ---- fixtures -------------------------------------------------------------------------------------------------------
# Creates a repository-shaped fixture with copies of the real root scripts and prints its path.
new_repo() {
    local r; r=$(mktemp -d "$TMP/repo.XXXXXX")
    mkdir -p "$r/tools" "$r/products" "$r/ui" "$r/dist"
    cp "$ROOT"/tools/*.sh "$ROOT"/tools/*.py "$r/tools/"
    echo "$r"
}
# Adds a made-up product: add_product <repo> <name> <project> <version> <host>.
add_product() {
    local d="$1/products/$2"
    mkdir -p "$d/install"
    printf 'cmake_minimum_required(VERSION 3.16)\nset(PROJECT_VER "%s")\ninclude($ENV{IDF_PATH}/tools/cmake/project.cmake)\nproject(%s)\n' \
        "$4" "$3" >"$d/CMakeLists.txt"
    printf '# test product\nDEFAULT_HOST=%s\nCHIP=esp32c3\n' "$5" >"$d/product.conf"
    printf 'Name,Type,SubType,Offset,Size\napp0, app, ota_0, 0x10000, 0x1000,\n' >"$d/partitions.csv"
    echo notes >"$d/install/README.txt"; printf 'x' >"$d/install/boot.bin"
}
# Writes an app image with a valid header, one segment, checksum, and appended SHA-256, plus the
# esp_app_desc_t fields the scripts read: mkimage <file> <project> <version>. The image is for
# ESP32-C3, accepts revisions v0.3 to v1.99, and fits every fixture app slot, so the shared checker
# accepts it and only the wrong-project and missing-description cases refuse it.
mkimage() {
    mkdir -p "$(dirname "$1")"
    python3 - "$@" <<'PY'
import hashlib, struct, sys
path, project, version = sys.argv[1:4]
payload = bytearray(191)
struct.pack_into("<I", payload, 0, 0xABCD5432)
for off, val in ((0x10, version), (0x30, project), (0x50, "19:00:00"), (0x60, "Nov 3 2026")):
    payload[off:off + len(val)] = val.encode()
payload[0x90:0xB0] = bytes(range(1, 33))  # app_elf_sha256, file offset 0xB0: ELF_SHA in hex.
head = bytearray(24)
head[0], head[1], head[2], head[3] = 0xE9, 1, 0x02, 0x2F
struct.pack_into("<H", head, 12, 5)
struct.pack_into("<H", head, 15, 3)
struct.pack_into("<H", head, 17, 199)
head[23] = 1
body = bytes(head) + struct.pack("<II", 0x3C000020, len(payload)) + bytes(payload)
chk = 0xEF
for b in payload:
    chk ^= b
body += bytes(224 - 1 - len(body)) + bytes([chk])
open(path, "wb").write(body + hashlib.sha256(body).digest())
PY
}
# ELF SHA-256 that mkimage writes into every fake image, as /api/info elf_sha256 reports it.
ELF_SHA=$(python3 -c 'print(bytes(range(1, 33)).hex())')
# Prints an /api/info answer: info_json <project> <version> [elf_sha256] [build]. Without a hash, the answer is that of
# firmware older than the elf_sha256 member.
info_json() {
    if [ -n "${3:-}" ]; then
        printf '{"project":"%s","version":"%s","build":"%s","elf_sha256":"%s","running":"app0"}' "$1" "$2" "${4:-$BUILD}" "$3"
    else
        printf '{"project":"%s","version":"%s","build":"%s","running":"app0"}' "$1" "$2" "$BUILD"
    fi
}
# Writes an ESP32 app image with a valid header, one segment, checksum, and appended SHA-256, plus the
# esp_app_desc_t fields the Jetpack install script checks.
# jetimage <file> <project> <version> <chip id> <minimum revision> <size in bytes>
# Only the named chip, minimum revision, and size vary: every other header field is valid, so the
# shared checker refuses exactly the wrong chip, the too-high minimum revision, and the oversized image.
jetimage() {
    mkdir -p "$(dirname "$1")"
    python3 - "$@" <<'PY'
import hashlib, struct, sys
path, project, version, chip, minrev, size = sys.argv[1:7]
size = int(size)
total = (size - 32) // 16 * 16
data = bytearray(total - 33)
struct.pack_into("<I", data, 0, 0xABCD5432)
for off, val in ((0x10, version), (0x30, project), (0x50, "19:00:00"), (0x60, "Nov 3 2026")):
    data[off:off + len(val)] = val.encode()
head = bytearray(24)
head[0], head[1], head[2], head[3] = 0xE9, 1, 0x02, 0x2F
struct.pack_into("<H", head, 12, int(chip))
struct.pack_into("<H", head, 15, int(minrev))
struct.pack_into("<H", head, 17, 199)
head[23] = 1
chk = 0xEF
for b in data:
    chk ^= b
body = bytes(head) + struct.pack("<II", 0x3C000020, len(data)) + bytes(data)
body += bytes(total - 1 - len(body)) + bytes([chk])
out = body + hashlib.sha256(body).digest()
out += bytes(size - len(out))
open(path, "wb").write(out)
PY
}

# ---- 1. helper: load, working directory, isolation -------------------------------------------------------------------
# Contract: product_load reads the five product variables from the repository that holds tools/product.sh, not from the
# working directory. It clears all five when it fails.
# Defect: a load that uses the working directory, or that keeps state from the previous product. A failed load would
# then leave stale values, and the next script would target a wrong product.
# Gap: the fixture copies the scripts, so a symlinked or read-only checkout is untested. No host test reloads a product
# against a live device.
R=$(new_repo); add_product "$R" alpha alpha_fw 1.2.3 alpha.local; add_product "$R" beta beta_fw 2.0.0 beta.local
DECOY=$(new_repo); add_product "$DECOY" alpha decoy_fw 9.9.9 decoy.local
CWD="$DECOY" sh_in "$R" "product_load alpha; $SHOW"
t_eq "load from another working directory uses the helper's repository" "$OUT" "alpha|$R/products/alpha|alpha_fw|1.2.3|alpha.local"
CWD=/ sh_in "$R" "product_load beta; $SHOW"
t_eq "second synthetic product loads its own default host" "$OUT" "beta|$R/products/beta|beta_fw|2.0.0|beta.local"
sh_in "$R" "product_load alpha; product_load beta; $SHOW"
t_eq "repeated load keeps nothing from the first product" "$OUT" "beta|$R/products/beta|beta_fw|2.0.0|beta.local"
sh_in "$R" "product_load beta; product_load alpha; product_load alpha; $SHOW"
t_eq "load is repeatable" "$OUT" "alpha|$R/products/alpha|alpha_fw|1.2.3|alpha.local"
add_product "$R" bad_meta bad_fw 1.0.0 x; printf 'DEFAULT_HOST = x\n' >"$R/products/bad_meta/product.conf"
sh_in "$R" "product_load alpha; product_load bad_meta || echo rc=\$?; $EMPTY"
t_has "failed load returns 1" "$OUT" "rc=1"; t_has "failed load clears every variable" "$OUT" "[]"
sh_in "$R" "product_load alpha; product_load nope || echo rc=\$?; $EMPTY"
t_has "unknown name returns 1" "$OUT" "rc=1"; t_has "unknown name clears every variable" "$OUT" "[]"

# ---- 2. helper: product_list -----------------------------------------------------------------------------------------
# Contract: product_list prints only products with valid metadata, in byte order, independent of the caller locale.
# Defect: a list built from directory names alone, or a sort that uses the caller locale. Docs-only and unsafe folders
# would then appear, and the order would differ between hosts.
# Gap: the locale assertion supplies one locale, so a host without that locale data proves less. Permission-denied and
# very large product folders are untested.
R3=$(new_repo)
# The product name may contain _, but DEFAULT_HOST must be hostname-safe: use a-b.local for a_b.
for p in zeta alpha mid ab a_b a1; do add_product "$R3" "$p" "${p}_fw" 1.0.0 "${p//_/-}.local"; done
mkdir -p "$R3/products/jetpack_v2"; echo "docs only" >"$R3/products/jetpack_v2/README.md"
echo "not a product" >"$R3/products/README.md"
add_product "$R3" Bad-Name bad_fw 1.0.0 x
add_product "$R3" bad_meta bad_fw 1.0.0 x; printf 'DEFAULT_HOST = x\n' >"$R3/products/bad_meta/product.conf"
add_product "$R3" nocmake nocmake_fw 1.0.0 x; rm "$R3/products/nocmake/CMakeLists.txt"
add_product "$R3" noconf noconf_fw 1.0.0 x; rm "$R3/products/noconf/product.conf"
add_product "$R3" dup_host dup_fw 1.0.0 x; printf 'DEFAULT_HOST=x\nDEFAULT_HOST=x\n' >"$R3/products/dup_host/product.conf"
sh_in "$R3" 'product_list | paste -sd, -'
t_eq "list has only resolvable targets in byte order" "$OUT" "a1,a_b,ab,alpha,mid,zeta"
LC_ALL=en_US.UTF-8 LC_COLLATE=en_US.UTF-8 sh_in "$R3" 'product_list | paste -sd, -'
t_eq "list order does not depend on the locale" "$OUT" "a1,a_b,ab,alpha,mid,zeta"
R4=$(new_repo); sh_in "$R4" 'product_list | wc -l'
t_eq "list of an empty products folder is empty" "$(echo $OUT)" "0"

# ---- 3. helper: safe names --------------------------------------------------------------------------------------------
# Contract: product_load accepts only [a-z0-9_]+ names. It rejects every other byte sequence and runs no command.
# Defect: an unchecked name in a cd or source command. Then ../evil or $(touch ...) escapes products/ or executes code.
# Gap: no fixture holds a symlink in products/, so escape through a link is untested. The canary file detects only
# direct command execution.
mkdir -p "$R/evil/install"; cp "$R/products/alpha/CMakeLists.txt" "$R/products/alpha/product.conf" "$R/evil/"
INVALID=('' Upper 1abc _x a-b a.b a/b ../evil 'a b' $'a\nb' . .. 'a*' -x 'x;y' "\$(touch $R/CANARY)" 'alpha/' ' alpha' 'alpha ' $'alpha\n' /etc "../products/alpha")
for s in "${INVALID[@]}"; do
    export SLUG="$s"
    sh_in "$R" "product_load \"\$SLUG\" || echo rc=\$?; $EMPTY"
    t_has "invalid name $(printf %q "$s") is refused" "$OUT" "rc=1"
    t_has "invalid name $(printf %q "$s") loads nothing" "$OUT" "[]"
done
unset SLUG
t_eq "an unsafe name never runs a command" "$([ -e "$R/CANARY" ] && echo ran || echo clean)" "clean"
add_product "$R" a a_fw 1.0.0 a.local; add_product "$R" a1_b_2 ab_fw 1.0.0 ab.local
sh_in "$R" "product_load a; echo \$PRODUCT; product_load a1_b_2; echo \$PRODUCT"
t_eq "safe names load" "$OUT" "$(printf 'a\na1_b_2')"

# ---- 4. helper: metadata the generated corpus cannot express -------------------------------------------------------------
# Contract: product_load refuses a product whose metadata file is missing, and it never runs the content that it reads.
# A CMakeLists.txt whose last line has no final newline still loads its project and version.
# Defect: a parser that sources or evaluates a value or a line, that reports success while a metadata file is absent, or
# that drops a last line without a final newline. An evaluated metadata line would run a command on every build and
# every update.
# Gap: every other rule of the metadata format, accepted and refused, is covered once by the generated corpus of
# section 5. The corpus holds file content only, so file absence, the command canaries, and the missing final newline
# stay here. No host test runs CMake itself.
# Expects product_load of <slug> to fail and leave every product variable empty: expect_reject <name> <repo> <slug>.
# The exit status and the empty variables are the stable result. The diagnostic text is human output and is not asserted.
expect_reject() {
    sh_in "$2" "product_load $3 || echo rc=\$?; $EMPTY"
    t_has "$1: rejected" "$OUT" "rc=1"; t_has "$1: nothing loaded" "$OUT" "[]"
}
M=$(new_repo)
fresh() { rm -rf "$M/products/m"; add_product "$M" m m_fw 1.0.0 m.local; }
fresh; printf 'DEFAULT_HOST=$(touch %s/CANARY2)\n' "$M" >"$M/products/m/product.conf"
expect_reject "command substitution as value" "$M" m
fresh; printf 'touch %s/CANARY2\nDEFAULT_HOST=a.local\n' "$M" >"$M/products/m/product.conf"
expect_reject "shell command as a line" "$M" m
t_eq "rejected config never runs a command" "$([ -e "$M/CANARY2" ] && echo ran || echo clean)" "clean"
fresh; rm "$M/products/m/product.conf"
expect_reject "missing product.conf" "$M" m
fresh; rm "$M/products/m/CMakeLists.txt"
expect_reject "missing CMakeLists.txt" "$M" m
fresh; printf 'project(a_fw)\nset(PROJECT_VER "1.0.0")' >"$M/products/m/CMakeLists.txt"
sh_in "$M" "product_load m; $SHOW"; t_has "last line without a newline is read" "$OUT" "|a_fw|1.0.0|m.local"

# ---- 5. helper: generated corpus ----------------------------------------------------------------------------------------
# Contract: the shell parser accepts and rejects each generated file exactly as the input class that built it says, and
# a rejected file leaves no product variable set. Each class fixes its own expected result, so the corpus is not a
# second parser; a rule that the shell adds or drops changes the observed result against a value chosen by the builder.
# Defect: drift between the shell parser and the documented rules on line order, duplicates, separators, comment
# adjacency, or accepted characters. A real product would then fail to build or to receive an update.
# Gap: the classes cover the documented rules only and do not model CMake, so a rule that both the shell and the class
# set miss stays invisible. The case count is bounded so the whole corpus runs within the 200 ms per-test budget, and
# the runner has a 120 s cap.
CORPUS="$TMP/corpus"
python3 "$HERE/gen_corpus.py" "$CORPUS"
C=$(new_repo); add_product "$C" fz fz_fw 1.0.0 fz.local
cp "$C/products/fz/CMakeLists.txt" "$C/CMakeLists.orig"; cp "$C/products/fz/product.conf" "$C/product.orig"
cat >"$TMP/corpus_runner.sh" <<'EOS'
# Loads product fz once per corpus file in one shell and compares the result with the .expect file.
set -euo pipefail
R="$1"; CORPUS="$2"; n=0; bad=0; kind=""
source "$R/tools/product.sh"
# Copies the original metadata of both files back into the product folder.
reset_meta() { cp "$R/CMakeLists.orig" "$R/products/fz/CMakeLists.txt"; cp "$R/product.orig" "$R/products/fz/product.conf"; }
reset_meta
for f in "$CORPUS"/*.in; do
    name="${f##*/}"; name="${name%.in}"; n=$((n + 1))
    # The cases are grouped by kind, so the file the case does not replace is restored only when the kind changes.
    if [ "${name%%-*}" != "$kind" ]; then kind="${name%%-*}"; reset_meta; fi
    if [ "$kind" = conf ]; then cp "$f" "$R/products/fz/product.conf"; else cp "$f" "$R/products/fz/CMakeLists.txt"; fi
    if product_load fz 2>/dev/null; then
        got="ok|$PROJECT|$VERSION|$DEFAULT_HOST"
    elif [ -z "$PRODUCT$PDIR$PROJECT$VERSION$DEFAULT_HOST" ]; then
        got="fail"
    else
        got="fail-with-leftovers"
    fi
    if [ "$got" != "$(<"${f%.in}.expect")" ]; then
        bad=$((bad + 1)); echo "MISMATCH $name: expected [$(<"${f%.in}.expect")] got [$got]"
    fi
done
echo "checked=$n mismatches=$bad"
EOS
OUT=$(timeout 120 bash "$TMP/corpus_runner.sh" "$C" "$CORPUS" 2>&1); RC=$?
t_has "corpus: parser agrees with the reference model" "$OUT" "mismatches=0"
t_rc "corpus: runner finished" 0
if [ "$OUT" != "${OUT#*MISMATCH}" ]; then echo "$OUT" | grep MISMATCH | sed -n 1,10p; fi

# ---- 6. root scripts: OTA, unsupported targets, wrong image, working directory ------------------------------------------
# Contract: tools/ota.sh validates the image head before any network call. It checks the app description magic and the
# project field, not the version. It then uploads to the product default host unless the call names a host.
# Defect: a POST before validation, a version comparison, or a project read at the wrong offset. A wrong image would
# reach a device, or a correct image would be refused.
# Gap: the curl stub answers with fixed bodies, so TLS, redirects, and timeouts are untested. No live device is
# available, and test/host/ota/test_ota.c checks the image head only.
S=$(new_repo); add_product "$S" alpha alpha_fw 1.2.3 alpha.local; add_product "$S" beta beta_fw 2.0.0 beta.local
mkdir -p "$S/products/jetpack_v2"; echo "docs only" >"$S/products/jetpack_v2/README.md"
mkimage "$DECOY/dist/alpha/alpha_fw.bin" decoy_fw 0.0.1
reset
for tgt in jetpack_v2 nope Bad '' '../alpha'; do
    run "$S" "$S/tools/ota.sh" "$tgt"
    t_rc "ota rejects target '$tgt'" 1; t_nocalls "ota target '$tgt' makes no external call"
done
run "$S" "$S/tools/ota.sh"; t_rc "ota without a product" 1; t_nocalls "ota without a product makes no external call"
run "$S" "$S/tools/ota.sh" alpha h extra; t_rc "ota with too many arguments" 1; t_nocalls "ota usage makes no call"
run "$S" "$S/tools/ota.sh" alpha; t_rc "ota without an image" 1; t_nocalls "missing image makes no call"
mkimage "$S/dist/alpha/alpha_fw.bin" other_fw 1.2.3
run "$S" "$S/tools/ota.sh" alpha 10.1.2.3
t_rc "ota refuses an image of another project" 1
t_nocalls "wrong image makes no curl call"
head -c 256 /dev/zero >"$S/dist/alpha/alpha_fw.bin"
run "$S" "$S/tools/ota.sh" alpha 10.1.2.3; t_rc "ota refuses an image without an app description" 1; t_nocalls "bad image makes no curl call"
# The image version differs from the CMake version on purpose: only the project must match.
mkimage "$S/dist/alpha/alpha_fw.bin" alpha_fw 7.7.7
export STUB_INFO_BEFORE="$(info_json alpha_fw 7.7.6)" STUB_INFO_AFTER="$(info_json alpha_fw 7.7.7)"
run "$DECOY" "$S/tools/ota.sh" alpha
t_rc "ota succeeds from another working directory" 0
LOG=$(cat "$STUB_LOG")
t_eq "ota sends exactly one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_has "ota default host comes from the product" "$LOG" "http://alpha.local/api/info"
t_has "ota uploads to the default host" "$LOG" "http://alpha.local/ota"
t_has "ota sends the image of the selected product" "$LOG" "--data-binary @$S/dist/alpha/alpha_fw.bin"
t_has "ota keeps the stock-style header" "$LOG" "OTA-Type: ota_fw"
t_lacks "ota never contacts the decoy repository's host" "$LOG" "decoy.local"
reset; mkimage "$S/dist/beta/beta_fw.bin" beta_fw 2.0.0
export STUB_INFO_BEFORE="$(info_json beta_fw 1.0.0)" STUB_INFO_AFTER="$(info_json beta_fw 2.0.0)"
run / "$S/tools/ota.sh" beta; LOG=$(cat "$STUB_LOG")
t_rc "ota of the second product succeeds" 0; t_has "second product has its own default host" "$LOG" "http://beta.local/ota"
t_lacks "second product does not use another default host" "$LOG" "alpha.local"
reset; export STUB_INFO_BEFORE="$(info_json beta_fw 1.0.0)" STUB_INFO_AFTER="$(info_json beta_fw 2.0.0)"
run / "$S/tools/ota.sh" beta 10.9.8.7; LOG=$(cat "$STUB_LOG")
t_rc "ota with an explicit host succeeds" 0; t_has "explicit host is used" "$LOG" "http://10.9.8.7/ota"; t_lacks "explicit host replaces the default" "$LOG" "beta.local"
reset; export STUB_INFO_BEFORE="$(info_json other_fw 1.0.0)"
run / "$S/tools/ota.sh" beta; LOG=$(cat "$STUB_LOG")
t_rc "ota refuses a device that runs another project" 1
t_lacks "ota does not upload to that device" "$LOG" "-X POST"
reset; export STUB_INFO_BEFORE="$(info_json beta_fw 1.0.0)" STUB_INFO_AFTER="$(info_json beta_fw 2.0.0)" STUB_OTA_CODE=500
run / "$S/tools/ota.sh" beta; t_rc "ota reports an upload error" 1
t_eq "ota sends one upload before the error" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
# Contract: when the device reports elf_sha256, ota.sh confirms the install by that hash alone. Defect: a confirmation by
# version and build only, which reports success while the old image still runs, because a rebuild without a reconfigure
# keeps the build time (observed 2026-12 on the owner's PWR). Gap: the firmware side of elf_sha256 needs a device.
reset; export STUB_INFO_BEFORE="$(info_json beta_fw 2.0.0 aa"${ELF_SHA:2}")" STUB_INFO_AFTER="$(info_json beta_fw 2.0.0 aa"${ELF_SHA:2}")"
run / "$S/tools/ota.sh" beta; t_rc "ota refuses an install whose ELF hash differs at the same version and build" 1
reset; export STUB_INFO_BEFORE="$(info_json beta_fw 1.0.0 aa"${ELF_SHA:2}")" STUB_INFO_AFTER="$(info_json beta_fw 2.0.0 "$ELF_SHA" "Dec 1 2026 08:00:00")"
run / "$S/tools/ota.sh" beta; t_rc "ota confirms an install by its ELF hash, not its build time" 0

# ---- 7. root dispatchers --------------------------------------------------------------------------------------------------
# Contract: each root dispatcher runs <repo>/products/<slug>/tools/<script>.sh, forwards the default or explicit host,
# returns the child status, and rejects extra arguments.
# Defect: a relative products/... path, or a lost child status. The working directory would then run the wrong script,
# or a failure would look like success.
# Gap: the child stub exits 7 only. An exit status above 128, a missing execute bit, and a partial stderr write are
# untested.
mkdir -p "$S/products/alpha/tools" "$DECOY/products/alpha/tools"
for k in install-from-stock restore-stock; do
    printf '#!/usr/bin/env bash\necho "stub-%s $0 $*"\nexit 7\n' "$k" >"$S/products/alpha/tools/$k.sh"
    printf '#!/usr/bin/env bash\necho DECOY-RAN\n' >"$DECOY/products/alpha/tools/$k.sh"
done
reset
run "$DECOY" "$S/tools/install-from-stock.sh" alpha 1.2.3.4
t_rc "install dispatcher returns the product script status" 7
t_has "install dispatcher runs the product-local script with the host" "$OUT" "stub-install-from-stock $S/products/alpha/tools/install-from-stock.sh 1.2.3.4"
t_lacks "install dispatcher ignores scripts in the working directory" "$OUT" "DECOY-RAN"; t_nocalls "install dispatcher makes no external call"
run "$DECOY" "$S/tools/restore-stock.sh" alpha
t_rc "restore dispatcher returns the product script status" 7
t_has "restore dispatcher forwards the product default host" "$OUT" "stub-restore-stock $S/products/alpha/tools/restore-stock.sh alpha.local"
run "$DECOY" "$S/tools/restore-stock.sh" alpha 5.6.7.8
t_has "restore dispatcher forwards an explicit host" "$OUT" "restore-stock.sh 5.6.7.8"; t_lacks "restore dispatcher ignores working directory scripts" "$OUT" "DECOY-RAN"
run / "$S/tools/install-from-stock.sh" beta 1.2.3.4
t_rc "install refuses a product without a stock install" 1; t_nocalls "install without a product script makes no call"
run / "$S/tools/restore-stock.sh" beta
t_rc "restore refuses a product without a stock restore" 1; t_nocalls "restore without a product script makes no call"
for tgt in jetpack_v2 nope ''; do
    run / "$S/tools/install-from-stock.sh" "$tgt" 1.2.3.4; t_rc "install refuses target '$tgt'" 1
    run / "$S/tools/restore-stock.sh" "$tgt"; t_rc "restore refuses target '$tgt'" 1
done
run / "$S/tools/install-from-stock.sh" alpha; t_rc "install needs a host" 1; t_lacks "install without host runs nothing" "$OUT" "stub-"
run / "$S/tools/install-from-stock.sh" alpha ''; t_rc "install refuses an empty host" 1; t_lacks "install with an empty host runs nothing" "$OUT" "stub-"
run / "$S/tools/install-from-stock.sh" alpha h extra; t_rc "install refuses extra arguments" 1
run / "$S/tools/restore-stock.sh" alpha h extra; t_rc "restore refuses extra arguments" 1
t_nocalls "dispatcher rejections make no external call"

# ---- 8. V1 scripts with the real status metadata -------------------------------------------------------------------------
# Contract: the V1 scripts use the real products/status metadata. They refuse a device that runs another project or
# the open firmware, and they check the download SHA-256 before they contact the device.
# Defect: a hash check after the device request, or a hardcoded host. A corrupt stock image would be flashed, or the
# wrong host would receive it.
# Gap: curl and sha256sum are stubs, so TLS and the real release file are untested. The wrong-hash case proves that the
# check runs before the device request. The no-host fallback to DEFAULT_HOST is untested here: product_load and the
# dispatcher forwarding of DEFAULT_HOST have their own tests in sections 1, 4, and 7, and a broken fallback exits before
# any upload.
V=$(new_repo); mkdir -p "$V/products/status"
cp "$ROOT/products/status/CMakeLists.txt" "$ROOT/products/status/product.conf" "$ROOT/products/status/partitions.csv" \
    "$V/products/status/"
cp -r "$ROOT/products/status/tools" "$V/products/status/tools"
VPROJECT=$(sed -nE 's/^project\(([A-Za-z0-9_]+)\)/\1/p' "$ROOT/products/status/CMakeLists.txt")
reset
run / "$V/tools/install-from-stock.sh" status 10.0.0.9; t_rc "V1 install without an image" 1
t_nocalls "V1 install without an image makes no call"
mkimage "$V/dist/status/$VPROJECT.bin" panda_status 1.0.0
run / "$V/tools/install-from-stock.sh" status 10.0.0.9
t_rc "V1 install refuses an image of another project" 1
t_nocalls "V1 install with a wrong image makes no curl call"
run / "$V/tools/install-from-stock.sh" status; t_rc "V1 install needs a host" 1; t_nocalls "V1 install without a host makes no call"
run / bash "$V/products/status/tools/install-from-stock.sh"; t_rc "V1 local install needs a host" 1
t_nocalls "V1 local install without a host makes no call"
run / bash "$V/products/status/tools/install-from-stock.sh" ''; t_rc "V1 local install refuses an empty host" 1; t_nocalls "empty host makes no call"
# The image version differs from the CMake version on purpose.
mkimage "$V/dist/status/$VPROJECT.bin" "$VPROJECT" 9.9.9
export STUB_INFO_BEFORE="$(info_json "$VPROJECT" 9.0.0)"
run / "$V/tools/install-from-stock.sh" status 10.0.0.9; LOG=$(cat "$STUB_LOG")
t_rc "V1 install refuses a device that already runs the open firmware" 1
t_lacks "V1 install does not upload to that device" "$LOG" "-X POST"
reset; export STUB_STOCK_PAGE=1 STUB_INFO_AFTER="$(info_json "$VPROJECT" 9.9.9)"
run / "$V/tools/install-from-stock.sh" status 10.0.0.9; LOG=$(cat "$STUB_LOG")
t_rc "V1 install of a stock device succeeds" 0
t_has "V1 install keeps the stock upload header" "$LOG" "OTA-Type: ota_fw"; t_has "V1 install uploads the image of the product" "$LOG" "--data-binary @$V/dist/status/$VPROJECT.bin"
BEFORE=${LOG%%-X POST*}; t_has "V1 install checks the device before the upload" "$BEFORE" "http://10.0.0.9/api/info"
reset; export STUB_SHA="$PINNED_SHA" STUB_INFO_BEFORE="$(info_json "$VPROJECT" 0.3.0)" STUB_STOCK_PAGE=1
run "$DECOY" "$V/tools/restore-stock.sh" status 10.20.30.40; LOG=$(cat "$STUB_LOG")
t_rc "V1 restore through the dispatcher succeeds" 0; t_has "V1 restore uses an explicit host" "$LOG" "http://10.20.30.40/ota"
t_lacks "V1 restore does not use the default host" "$LOG" "pandastatus.local"
reset; export STUB_INFO_BEFORE="$(info_json "$VPROJECT" 0.3.0)"
run / "$V/tools/restore-stock.sh" status 10.20.30.40; LOG=$(cat "$STUB_LOG")
t_rc "V1 restore refuses a wrong download hash" 1
t_lacks "V1 restore does not contact the device after a bad hash" "$LOG" "10.20.30.40"
reset; export STUB_SHA="$PINNED_SHA" STUB_INFO_BEFORE="$(info_json other_fw 1.0.0)"
run / "$V/tools/restore-stock.sh" status 10.20.30.40; LOG=$(cat "$STUB_LOG")
t_rc "V1 restore refuses a device that runs another project" 1
t_lacks "V1 restore does not upload to that device" "$LOG" "-X POST"
reset; run / "$V/tools/restore-stock.sh" status h extra; t_rc "V1 restore refuses extra arguments" 1; t_nocalls "extra argument makes no call"

# ---- 9. build script ------------------------------------------------------------------------------------------------------
# Contract: tools/build.sh rejects a target without a usable product before bun or docker, removes the generated
# sdkconfig so sdkconfig.defaults is the only configuration source, and writes the image under dist/<product>.
# Defect: external work before the target and its partition table are checked, a stale sdkconfig that hides a changed
# sdkconfig.defaults, or an image written outside dist/<product>. A build would then embed an old configuration, or the
# operator would not have the file that the OTA and install scripts read.
# Gap: docker is a stub, so no idf.py or CMake build runs. Section 9b covers the slot size, the package name, and the
# package membership of a build.
B=$(new_repo); add_product "$B" alpha alpha_fw 1.2.3 alpha.local
mkdir -p "$B/products/jetpack_v2"; echo "docs only" >"$B/products/jetpack_v2/README.md"
add_product "$B" noparts np_fw 1.0.0 np.local; rm "$B/products/noparts/partitions.csv"
add_product "$B" noinstall ni_fw 1.0.0 ni.local; rm -rf "$B/products/noinstall/install"
add_product "$B" bad_meta bad_fw 1.0.0 x; printf 'DEFAULT_HOST = x\n' >"$B/products/bad_meta/product.conf"
reset
for tgt in jetpack_v2 nope Bad '' noparts noinstall bad_meta; do
    run / "$B/tools/build.sh" "$tgt"
    t_rc "build rejects target '$tgt'" 1; t_nocalls "build target '$tgt' makes no bun or docker call"
done
export STUB_BUILD_OUT="$B/build/alpha/alpha_fw.bin" STUB_BUILD_SIZE=100
run / "$B/tools/build.sh" alpha fullclean; LOG=$(cat "$STUB_LOG")
t_rc "build of a made-up product succeeds" 0
t_has "build passes fullclean to idf.py" "$LOG" "-B build/alpha fullclean build"; t_has "build installs UI packages" "$LOG" "bun install --frozen-lockfile"
t_eq "build writes the image under dist/<product>" "$([ -f "$B/dist/alpha/alpha_fw.bin" ] && echo yes)" "yes"
# Contract: sdkconfig.defaults is the only configuration source, so a generated sdkconfig from an earlier build is gone
# before the build container starts. Defect: a stale sdkconfig hides a changed sdkconfig.defaults (review F-02). No other
# case puts an sdkconfig in a product.
reset; export STUB_BUILD_OUT="$B/build/alpha/alpha_fw.bin" STUB_BUILD_SIZE=100 STUB_PROBE="$B/products/alpha/sdkconfig"
printf '# stale\n' >"$B/products/alpha/sdkconfig"
run / "$B/tools/build.sh" alpha; t_rc "build with a stale sdkconfig succeeds" 0
t_eq "stale sdkconfig is absent when the build container starts" "$(cat "$STUB_DIR/probe" 2>/dev/null)" "absent"

# ---- 9b. build script: install files, checksum order, family, slot boundary ----------------------------------------------
# Contract: SHA256SUMS.txt lists the app image and then each install/*.bin file in byte order. The ZIP holds the app image,
# every install file in byte order, and SHA256SUMS.txt last. A product whose install/ folder holds only documents, or
# nothing, still packages. A name with a space or a leading - is one name. Every product, power included, runs the Bun UI
# build before the container build, because the firmware embeds the gzip UI page of its own family. A malformed PD_FAMILY line stops
# the build before bun or docker. An image of exactly the app0 size packages and one more byte fails.
# Defect: ls-based lists that fail on a documents-only folder or split a name at a space, a locale-dependent order that
# changes the checksum file between hosts, an off-by-one in the slot check, or a power build that skips the Bun run and
# embeds a leftover gzip.
# Gap: docker and bun are stubs, so no CMake or real UI build runs. The expected order below is a literal byte order,
# chosen from the file names, so the test does not model the production listing code.
# Writes a product with the power family: add_family_product <repo> <name> <project> <family line> <app0 size> .
add_family_product() {
    add_product "$1" "$2" "$3" 1.0.0 "$2.local"
    printf 'cmake_minimum_required(VERSION 3.16)\nset(PROJECT_VER "1.0.0")\n%s\ninclude($ENV{IDF_PATH}/tools/cmake/project.cmake)\nproject(%s)\n' "$4" "$3" >"$1/products/$2/CMakeLists.txt"
    printf 'Name,Type,SubType,Offset,Size\nnvs,data,nvs,0x9000,0x5000\napp0,app,ota_0,0x10000,%s\n' "$5" >"$1/products/$2/partitions.csv"
}
# Lists the entries of a ZIP, one per line, in archive order.
zip_names() { python3 -c 'import sys, zipfile; print("\n".join(zipfile.ZipFile(sys.argv[1]).namelist()))' "$1"; }
G=$(new_repo)
add_family_product "$G" docsonly docs_fw "set(PD_FAMILY power)" 0x140000; rm -f "$G/products/docsonly/install/"*; echo "steps" >"$G/products/docsonly/install/INSTALL.md"
add_family_product "$G" emptyinst empty_fw "set(PD_FAMILY power)" 0x140000; rm -f "$G/products/emptyinst/install/"*
add_family_product "$G" multi multi_fw "set(PD_FAMILY light)" 0x140000
rm -f "$G/products/multi/install/"*
for n in b.bin a.bin Z.md "z last.bin" "-dash.bin" "mid dle.md" boot.bin; do printf 'content of %s\n' "$n" >"$G/products/multi/install/$n"; done
reset; export STUB_BUILD_OUT="$G/build/docsonly/docs_fw.bin" STUB_BUILD_SIZE=100
run / "$G/tools/build.sh" docsonly; LOG=$(cat "$STUB_LOG")
t_rc "docs-only install folder packages" 0
t_eq "docs-only package lists the app image alone in the checksums" "$(awk '{print $2}' "$G/dist/docsonly/SHA256SUMS.txt")" "docs_fw.bin"
t_eq "docs-only zip holds the app, the document, and the checksums in order" "$(zip_names "$G/dist/docsonly/docs_fw-1.0.0.zip" | paste -sd, -)" "docs_fw.bin,INSTALL.md,SHA256SUMS.txt"
t_eq "docs-only dist folder holds the same files" "$(cd "$G/dist/docsonly" && LC_ALL=C ls | paste -sd, -)" "INSTALL.md,SHA256SUMS.txt,docs_fw-1.0.0.zip,docs_fw.bin"
t_eq "docs-only checksum is the real hash of the image" "$(cut -d' ' -f1 "$G/dist/docsonly/SHA256SUMS.txt")" "$(PATH="$REAL_PATH" sha256sum "$G/dist/docsonly/docs_fw.bin" | cut -d' ' -f1)"
# Invariant: the power family embeds the shared gzip, so build.sh must produce it before the container reads it. Defect: a
# power build that skips Bun (the phase 4 rule these checks replace) or runs it after docker embeds a stale or missing gzip.
# No stronger test covers it: the light checks below only see the light family, and docker is a stub, so order is the evidence.
t_has "power product runs the Bun UI build" "$LOG" "bun install --frozen-lockfile"; t_has "power product runs the Bun bundle" "$LOG" "bun run build"
t_has "power product still runs the container build" "$LOG" "docker run"
t_eq "power product builds the UI before the container" "$(awk '/^bun run build/ {b = NR} /^docker run/ {d = NR} END {print (b > 0 && d > b) ? "ordered" : "wrong"}' "$STUB_LOG")" "ordered"
reset; export STUB_BUILD_OUT="$G/build/emptyinst/empty_fw.bin" STUB_BUILD_SIZE=100
run / "$G/tools/build.sh" emptyinst
t_rc "empty install folder packages" 0
t_eq "empty install zip holds the app and the checksums" "$(zip_names "$G/dist/emptyinst/empty_fw-1.0.0.zip" | paste -sd, -)" "empty_fw.bin,SHA256SUMS.txt"
t_eq "empty install checksums list the app" "$(awk '{print $2}' "$G/dist/emptyinst/SHA256SUMS.txt")" "empty_fw.bin"
reset; export STUB_BUILD_OUT="$G/build/multi/multi_fw.bin" STUB_BUILD_SIZE=100
run / "$G/tools/build.sh" multi
t_rc "multi-file install packages" 0
# Contract: the ZIP and the checksum file follow the byte order of the install file names, not the locale. The expected
# strings below are literal orders for the seven names written above. Defect: a sort by locale or a list that treats a
# name with a space or a leading dash as two names. No stronger test covers the order: the stub docker build writes one
# image, so only these file names reach the package step.
t_eq "zip entries follow the byte order of the install files" "$(zip_names "$G/dist/multi/multi_fw-1.0.0.zip" | paste -sd, -)" \
    "multi_fw.bin,-dash.bin,Z.md,a.bin,b.bin,boot.bin,mid dle.md,z last.bin,SHA256SUMS.txt"
t_eq "checksum names follow the byte order of the .bin files and skip documents" "$(sed 's/^[0-9a-f]*  //' "$G/dist/multi/SHA256SUMS.txt" | paste -sd, -)" \
    "multi_fw.bin,-dash.bin,a.bin,b.bin,boot.bin,z last.bin"
t_eq "checksum file has one 64-digit hash per listed name" "$(grep -cE '^[0-9a-f]{64}  [^ ]' "$G/dist/multi/SHA256SUMS.txt")" "6"
BADSUM=0
while IFS= read -r L; do
    H=${L%%  *}; N=${L#*  }
    [ "$H" = "$(PATH="$REAL_PATH" sha256sum -- "$G/dist/multi/$N" | cut -d' ' -f1)" ] || BADSUM=$((BADSUM + 1))
done <"$G/dist/multi/SHA256SUMS.txt"
t_eq "every listed hash matches its file in dist, including names with a space or a leading dash" "$BADSUM" "0"
t_eq "the zip holds the install files unchanged" "$(python3 - "$G/dist/multi/multi_fw-1.0.0.zip" "$G/products/multi/install" <<'PY'
import os, sys, zipfile
z = zipfile.ZipFile(sys.argv[1]); d = sys.argv[2]; bad = 0
for n in os.listdir(d): bad += z.read(n) != open(os.path.join(d, n), "rb").read()
print(bad)
PY
)" "0"
# Slot boundary: an image of exactly the app0 size of the product's partition table packages, and one byte more fails
# with no package. The rows use two app0 sizes, the power 0x140000 (1310720 bytes) and the light 0x1000 (4096 bytes), so
# a hardcoded slot size, a read of another partition row, or size 0 passes one row and fails another. The expected status
# and the expected package are literals per row, not a value that the build printed.
add_family_product "$G" slot slot_fw "set(PD_FAMILY power)" 0x140000; rm -f "$G/products/slot/install/"*; echo x >"$G/products/slot/install/INSTALL.md"
add_family_product "$G" small small_fw "set(PD_FAMILY light)" 0x1000; rm -f "$G/products/small/install/"*
while IFS='|' read -r prod size want; do
    reset; export STUB_BUILD_OUT="$G/build/$prod/${prod}_fw.bin" STUB_BUILD_SIZE="$size"
    run / "$G/tools/build.sh" "$prod"
    t_rc "$prod: an image of $size bytes exits $want" "$want"
    t_eq "$prod: an image of $size bytes writes a package" \
        "$([ -e "$G/dist/$prod/${prod}_fw-1.0.0.zip" ] && echo yes || echo no)" "$([ "$want" -eq 0 ] && echo yes || echo no)"
    t_eq "$prod: an image of $size bytes writes checksums" \
        "$([ -e "$G/dist/$prod/SHA256SUMS.txt" ] && echo yes || echo no)" "$([ "$want" -eq 0 ] && echo yes || echo no)"
done <<'EOT'
slot|1310720|0
slot|1310721|1
small|4096|0
small|4097|1
EOT
# A malformed or repeated family line stops the build before bun or docker.
for variant in 'set(PD_FAMILY "power")' 'set(PD_FAMILY gas)' 'set(PD_FAMILY)' 'set(PD_FAMILY power extra)' 'set(PD_FAMILY power) # note'; do
    rm -rf "$G/products/famx"; add_family_product "$G" famx famx_fw "$variant" 0x140000
    reset; run / "$G/tools/build.sh" famx
    t_rc "build refuses the family line [$variant]" 1
    t_nocalls "family line [$variant] makes no bun or docker call"
done
rm -rf "$G/products/famx"; add_family_product "$G" famx famx_fw "set(PD_FAMILY power)
set(PD_FAMILY light)" 0x140000
reset; run / "$G/tools/build.sh" famx
t_rc "build refuses two family lines" 1; t_nocalls "two family lines make no call"
# A valid line with extra spaces is accepted, and the Bun UI build still runs.
rm -rf "$G/products/famx"; add_family_product "$G" famx famx_fw "set(PD_FAMILY  light)" 0x140000
reset; export STUB_BUILD_OUT="$G/build/famx/famx_fw.bin" STUB_BUILD_SIZE=100
run / "$G/tools/build.sh" famx; t_rc "spaced family line builds" 0; t_has "spaced light family runs Bun" "$(cat "$STUB_LOG")" "bun run build"
# Malformed product metadata stops before any external work, also for a power product.
rm -rf "$G/products/famx"; add_family_product "$G" famx famx_fw "set(PD_FAMILY power)" 0x140000; printf 'DEFAULT_HOST = x\n' >"$G/products/famx/product.conf"
reset; run / "$G/tools/build.sh" famx; t_rc "power product with bad metadata is refused" 1; t_nocalls "bad power metadata makes no call"

# ---- 10. real repository -------------------------------------------------------------------------------------------------
# Contract: the real repository resolves the status product to the project, version, and default host of its metadata.
# Defect: a metadata change that stops the resolver from loading the shipped product.
# Gap: only one real product is checked. Sections 1 to 5 cover the accepted forms and the rejections on synthetic
# products, and no case runs CMake.
reset
OUT=$(cd / && bash -c 'set -euo pipefail; source "$1/tools/product.sh"; product_load status; echo "$PRODUCT|$PROJECT|$VERSION|$DEFAULT_HOST"' _ "$ROOT" 2>&1)
RPROJECT=$(sed -nE 's/^project\(([A-Za-z0-9_]+)\)/\1/p' "$ROOT/products/status/CMakeLists.txt")
RVERSION=$(sed -nE 's/^set\(PROJECT_VER "([^"]+)"\)/\1/p' "$ROOT/products/status/CMakeLists.txt")
t_has "real status loads project, version, and default host" "$OUT" "status|$RPROJECT|$RVERSION|pandastatus.local"

# ---- 11. Jetpack v2 stock install and restore ----------------------------------------------------------------------------
# Contract: the first install checks the image head and the stock page before it contacts the stock updater. It refuses a
# wrong project, a chip ID other than 5, a minimum revision above 3, and an image above the app slot size. It refuses
# a device that answers /api/info and one whose page is not the stock page. Restore checks the pinned hash and the running
# project before it uploads, and it needs HTTP 200 from the maintenance firmware.
# Defect: an upload of an image the stock bootloader cannot boot, or of an image that does not fit the app slot. A
# second install upload would overwrite the only slot, so /api/info must stop it before the upload. A restore that skips
# the hash could write any download to the device.
# Gap: the WebSocket client is real, but the stock updater is replaced by curl stubs here, and section 12 uses a local
# fake server. The synthetic image head is not a build output, and no test downloads the real stock release.
JET=$(new_repo); mkdir -p "$JET/products/jetpack_v2"
cp "$ROOT/products/jetpack_v2/CMakeLists.txt" "$ROOT/products/jetpack_v2/product.conf" \
    "$ROOT/products/jetpack_v2/partitions.csv" "$JET/products/jetpack_v2/"
cp -r "$ROOT/products/jetpack_v2/tools" "$JET/products/jetpack_v2/tools"
JPROJECT=$(sed -nE 's/^project\(([A-Za-z0-9_]+)\)/\1/p' "$ROOT/products/jetpack_v2/CMakeLists.txt")
JIMAGE="$JET/dist/jetpack_v2/$JPROJECT.bin"
JSTOCK_SHA="05d3fe408dc59e1279ae1bc4fb3b97cb88714f8068fd3cb5eb5a426f3231588e"
reset
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install without an image" 1
t_nocalls "Jetpack install without an image makes no call"
jetimage "$JIMAGE" other_fw 0.1.0 5 3 4096
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses an image of another project" 1
t_nocalls "Jetpack install with a wrong project makes no call"
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 9 3 4096
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses another chip ID" 1
t_nocalls "Jetpack install with a wrong chip ID makes no call"
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 5 4 4096
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses a minimum revision above 3" 1
t_nocalls "Jetpack install with a too-high revision makes no call"
# Contract: the install refuses an image one byte above the measured 0x1e0000 app slot before any network call, and
# accepts the exact slot size. Defect: a limit left at the old stock image size refuses valid images, and an off-by-one
# or missing limit sends an oversized image to the stock updater. No other test covers it: the stock updater's own
# size check and the build-time slot check in tools/build.sh do not run on this script's input.
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 5 3 1966081
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses an image above the slot size" 1
t_nocalls "Jetpack install with a too-large image makes no call"
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 5 3 1966080
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install passes the size check at the exact slot size" 1
t_has "Jetpack install reads the device page at the exact slot size" "$(cat "$STUB_LOG")" "--compressed http://10.0.0.9/"
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 5 3 4096
reset; export STUB_INFO_BEFORE="$(info_json "$JPROJECT" 0.1.0)"
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses a device that answers /api/info" 1
t_lacks "Jetpack install does not read the page of that device" "$(cat "$STUB_LOG")" "--compressed"
reset; export STUB_STOCK_PAGE=1 STUB_STOCK_TITLE="Panda Jetpack maintenance"
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses the maintenance page" 1
t_has "Jetpack install reads the maintenance page before it refuses" "$(cat "$STUB_LOG")" "--compressed http://10.0.0.9/"
# Defect: stock v1.0.0 answers /api/info with a 302 captive-portal body that curl reports as success. A check that
# trusts any answer refuses every stock device. Port 1 on loopback refuses the upload connection at once.
reset; export STUB_INFO_BEFORE="Redirect to the captive portal" STUB_STOCK_PAGE=1 STUB_STOCK_TITLE="Panda Jetpack"
run / "$JET/tools/install-from-stock.sh" jetpack_v2 127.0.0.1:1
t_rc "Jetpack install of a stock device behind the redirect fails at the upload" 1
# Contract: a stock /api/info redirect is not the maintenance firmware, so the script reads the stock page next. The page
# request is the stable evidence that it did not stop at the redirect. Defect: any answer to /api/info treated as the
# maintenance firmware, which refuses every stock device. No stronger test covers it: port 1 refuses the later upload.
t_has "Jetpack install reads the stock page of the redirecting device" "$(cat "$STUB_LOG")" "--compressed http://127.0.0.1:1/"
reset
run / "$JET/tools/restore-stock.sh" jetpack_v2 10.20.30.40
t_rc "Jetpack restore refuses a wrong download hash" 1
t_lacks "Jetpack restore does not contact the device after a bad hash" "$(cat "$STUB_LOG")" "10.20.30.40"
reset; export STUB_SHA="$JSTOCK_SHA" STUB_INFO_BEFORE="$(info_json other_fw 1.0.0)"
run / "$JET/tools/restore-stock.sh" jetpack_v2 10.20.30.40
t_rc "Jetpack restore refuses a device that runs another project" 1
t_lacks "Jetpack restore does not upload to that device" "$(cat "$STUB_LOG")" "-X POST"
reset; export STUB_SHA="$JSTOCK_SHA" STUB_INFO_BEFORE="$(info_json "$JPROJECT" 0.1.0)" STUB_STOCK_PAGE=1 STUB_STOCK_TITLE="Panda Jetpack"
run / "$JET/tools/restore-stock.sh" jetpack_v2 10.20.30.40
LOG=$(cat "$STUB_LOG")
t_rc "Jetpack restore of a device that runs the open firmware succeeds" 0
# The identity check must come before the only upload. Defect: an upload to a device whose project was never read.
BEFORE=${LOG%%-X POST*}; t_has "Jetpack restore checks the running project before the upload" "$BEFORE" "http://10.20.30.40/api/info"
t_has "Jetpack restore uploads the stock image" "$LOG" "http://10.20.30.40/ota"
t_has "Jetpack restore sends the stock upload header" "$LOG" "OTA-Type: ota_fw"
t_eq "Jetpack restore sends one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"

# ---- 12. Jetpack v2 stock WebSocket upload client -------------------------------------------------------------------------
# Contract: stock_ws.py opens /ws, checks 101 and Sec-WebSocket-Accept, uploads the exact image with OTA-Type: ota_fw and
# Content-Type: application/octet-stream, then waits for response.ota_fw. ok:1 sends the restart and exits 0. ok:0 exits 4
# without a restart. No result exits 5. It joins continuation frames, answers a ping, masks its frames, and never prints a
# message, because messages hold the Wi-Fi password and the printer access code.
# Defect: a client that trusts HTTP 200, prints a device message, treats a close or a timeout as success, or sends the
# restart after a failed write. The first install would report success, or a log would hold the stored credentials.
# Gap: the fake device is local and plaintext, so TLS, a real device timing, and a large image are untested.
WSC="$ROOT/products/jetpack_v2/tools/stock_ws.py"
WSIMAGE="$TMP/ws-image.bin"; printf 'fake app image bytes' >"$WSIMAGE"
WSSIZE=$(wc -c <"$WSIMAGE")
# Exact bytes of that image, as 40 hex digits. A same-length body of other bytes must fail the upload assertions.
WSHEX="66616b652061707020696d616765206279746573"
# Starts the fake stock device for one scenario and blocks on a FIFO until it publishes its port. Sets FAKE_PID and
# FAKE_PORT. The FIFO read has a bounded wait; there is no polling sleep.
start_fake() {
    local fifo="$TMP/fake-stock-$$-$RANDOM.fifo"
    rm -f "$fifo"; mkfifo "$fifo"
    python3 "$HERE/fake_stock_ws.py" --scenario "$1" --state "$2" --notify "$fifo" >"$2.log" 2>&1 &
    FAKE_PID=$!
    FAKE_PORT=$(timeout 10 cat "$fifo") || true
    rm -f "$fifo"
    if [ -z "$FAKE_PORT" ]; then
        echo "FAIL: fixture $1 did not publish its port: $(cat "$2.log" 2>/dev/null)"
        FAIL=$((FAIL + 1)); FAKE_PID=""
    fi
}
# Prints one observed value of a fake device state file, or nothing.
fake_value() { sed -n "s/^$2=//p" "$1" 2>/dev/null; }
# Runs stock_ws.py in this process with a controlled clock, so the result deadline is crossed without waiting on real
# time. Each clock read advances virtual time by the first argument, the module path follows, then its own arguments.
WS_CLOCK="$TMP/ws-clock.py"
cat >"$WS_CLOCK" <<'PY'
import runpy
import sys
import time

# Virtual seconds added by one clock read, the module to run, and its upload arguments.
STEP, path, target, image = float(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
# Real clock, restored before the process ends.
real_monotonic = time.monotonic
# Virtual time in seconds, advanced by each read of the patched clock.
now = [0.0]


def monotonic():
    """Returns the virtual time after one step."""
    now[0] += STEP
    return now[0]


sys.argv = [path, "upload", target, image]
time.monotonic = monotonic
try:
    runpy.run_path(path, run_name="__main__")
finally:
    time.monotonic = real_monotonic
PY
reset; start_fake ok "$TMP/ws-ok"
run "$TMP" python3 "$WSC" upload "127.0.0.1:$FAKE_PORT" "$WSIMAGE"
t_rc "stock_ws upload exits 0 on ok:1" 0
wait "$FAKE_PID" 2>/dev/null || true
t_eq "stock_ws uploads the whole image" "$(fake_value "$TMP/ws-ok" upload_bytes)" "$WSSIZE"
t_eq "stock_ws uploads the exact image bytes" "$(fake_value "$TMP/ws-ok" upload_hex)" "$WSHEX"
t_eq "stock_ws declares the exact image length" "$(fake_value "$TMP/ws-ok" content_length)" "$WSSIZE"
t_eq "stock_ws sends the stock upload type" "$(fake_value "$TMP/ws-ok" upload_type)" "ota_fw"
t_eq "stock_ws sends the octet-stream type" "$(fake_value "$TMP/ws-ok" upload_content_type)" "application/octet-stream"
t_eq "stock_ws sends the restart after ok:1" "$(fake_value "$TMP/ws-ok" reset)" "yes"
t_eq "stock_ws answers the stock ping" "$(fake_value "$TMP/ws-ok" pong)" "yes"
t_eq "stock_ws sends no restart before the ok:1 result" "$(fake_value "$TMP/ws-ok" premature)" "no"
t_lacks "stock_ws does not print the Wi-Fi password" "$OUT" "secret-wifi-pw"
t_lacks "stock_ws does not print the printer access code" "$OUT" "secret-access-code"
t_eq "the fake device saw no protocol error" "$(fake_value "$TMP/ws-ok" error)" ""
reset; start_fake fail "$TMP/ws-fail"
run "$TMP" python3 "$WSC" upload "127.0.0.1:$FAKE_PORT" "$WSIMAGE"
t_rc "stock_ws exits 4 on ok:0" 4
wait "$FAKE_PID" 2>/dev/null || true
t_eq "stock_ws sends no restart after ok:0" "$(fake_value "$TMP/ws-fail" reset)" "no"
t_eq "the fake device saw no protocol error on ok:0" "$(fake_value "$TMP/ws-fail" error)" ""
reset; start_fake fragment "$TMP/ws-fragment"
run "$TMP" python3 "$WSC" upload "127.0.0.1:$FAKE_PORT" "$WSIMAGE"
t_rc "stock_ws joins a result split across continuation frames" 0
wait "$FAKE_PID" 2>/dev/null || true
t_eq "stock_ws sends the restart after a fragmented ok:1" "$(fake_value "$TMP/ws-fragment" reset)" "yes"
t_eq "stock_ws sends no restart before a fragmented ok:1" "$(fake_value "$TMP/ws-fragment" premature)" "no"
t_eq "the fake device saw no protocol error on a fragment" "$(fake_value "$TMP/ws-fragment" error)" ""
reset; start_fake quiet "$TMP/ws-quiet"
# The fixture holds the result. The controlled clock moves 1 ms per read against a 5 ms result deadline, so the client
# reaches its socket wait with time left and the deadline passes after a few reads. Each socket wait is bounded by the
# virtual time left (at most a few real milliseconds). A client whose socket wait ignores the deadline blocks until the
# fixture closes after 3 s and exits 6, not 5.
export PANDA_STOCK_WS_TIMEOUT=0.005
run "$TMP" python3 "$WS_CLOCK" 0.001 "$WSC" "127.0.0.1:$FAKE_PORT" "$WSIMAGE"
unset PANDA_STOCK_WS_TIMEOUT
t_rc "stock_ws exits 5 when no result arrives" 5
wait "$FAKE_PID" 2>/dev/null || true
t_eq "stock_ws sends no restart after a timeout" "$(fake_value "$TMP/ws-quiet" reset)" "no"
t_eq "the fake device saw no protocol error on a timeout" "$(fake_value "$TMP/ws-quiet" error)" ""

# ---- 13. PWR metadata, packaging, stock install and restore --------------------------------------------------------------
# Contract: the real products/pwr metadata resolves to project panda_pwr_open, its CMakeLists.txt version, and host
# pandapwr.local. The first install checks the image (C2 chip, revision, flash setting, size, checksums, project) before
# any network call. It probes the stock /get_state, and it refuses an open /api/info answer and any unrecognized stock
# answer. It sends one raw POST to /setotadata, needs HTTP 200 and the exact text `update succeed`, and never restarts.
# The restore checks the pinned SHA-256 and the stock image header first, then needs /api/info of this project on
# esp32c2, sends POST /ota with OTA-Type: ota_fw, and exits 1 when no stock answer follows. No script restarts the
# device, calls a flash tool, or repeats an upload.
# Defect: an upload before the image check, an install on a device that already runs the open firmware (it would overwrite
# the only other slot), a stock answer accepted by any 200, a partial or wrong upload reported as success, an automatic
# restart, a repeated upload, or a restore without the pinned hash. A wrong image or device would be written, or a failed
# write would look like success. The restore wait runs on a controlled clock and is asserted as a poll count, so a wait
# that reads real time or overruns its deadline fails the count.
# Gap: curl is a stub, so TLS, real timing, and the stock device are untested. The images are synthetic with a valid
# checksum and SHA-256, not a build output. No test downloads the real stock file: the pinned hash was taken once from the
# published file (HTTP 200, 795056 bytes) and image_check.py accepted that file. Nothing here approves a device write.
# The scripts report their result as operator prose with no structured success record, so a boot or run claim in that
# output cannot be asserted; the exit status and the recorded requests are the evidence here.
PW=$(new_repo); mkdir -p "$PW/products/pwr"
cp -r "$ROOT/products/pwr/CMakeLists.txt" "$ROOT/products/pwr/product.conf" "$ROOT/products/pwr/partitions.csv" \
    "$ROOT/products/pwr/install" "$ROOT/products/pwr/tools" "$PW/products/pwr/"
PWPROJECT="panda_pwr_open"; PWIMAGE="$PW/dist/pwr/$PWPROJECT.bin"
# Version of the real PWR product, read like the status version above.
PWVER=$(sed -nE 's/^set\(PROJECT_VER "([^"]+)"\)/\1/p' "$ROOT/products/pwr/CMakeLists.txt")
PWPINNED="0244421e663c5fc0c8251cc2b87692bf366ae99db6e78102baf6a3aa669801ec"
STOCK_STATE='{"fw_version":"08a40b2-dirty Jan 13 2025 12:30:28","connected":"1","ap_ssid":"PandaPWR_ABCDE","ap_pwd":"SECRET-AP-PW","sta_ip":"10.0.0.8"}'
# Writes an ESP32 app image with a valid segment checksum and appended SHA-256, and with the header fields the PWR checks.
# pwrimage <file> <project> <chip> <min rev> <max rev> <size> [corruption: none|checksum|sha|nohash|nodesc] [mode] [params]
pwrimage() {
    mkdir -p "$(dirname "$1")"
    python3 - "$@" <<'PY'
import hashlib, struct, sys
path, project, chip, minrev, maxrev, size = sys.argv[1:7]
corrupt = sys.argv[7] if len(sys.argv) > 7 else "none"
mode = int(sys.argv[8], 0) if len(sys.argv) > 8 else 2
params = int(sys.argv[9], 0) if len(sys.argv) > 9 else 0x2F
size = int(size)
total = (size - 32) // 16 * 16
data = bytearray(total - 33)
if corrupt != "nodesc":
    struct.pack_into("<I", data, 0, 0xABCD5432)
for off, val in ((0x10, "1.2.3"), (0x30, project), (0x50, "19:00:00"), (0x60, "Nov 3 2026")):
    data[off:off + len(val)] = val.encode()
head = bytearray(24)
head[0], head[1], head[2], head[3] = 0xE9, 1, mode, params
struct.pack_into("<H", head, 12, int(chip))
struct.pack_into("<H", head, 15, int(minrev))
struct.pack_into("<H", head, 17, int(maxrev))
head[23] = 0 if corrupt == "nohash" else 1
seg = struct.pack("<II", 0x3C000020, len(data)) + bytes(data)
chk = 0xEF
for b in data:
    chk ^= b
body = bytes(head) + seg
body += bytes(total - 1 - len(body)) + bytes([chk ^ 0xFF if corrupt == "checksum" else chk])
digest = hashlib.sha256(body).digest()
if corrupt == "sha":
    digest = bytes([digest[0] ^ 1]) + digest[1:]
out = body + digest
out += bytes(size - len(out))
open(path, "wb").write(out)
PY
}
# The real PWR metadata loads into the five product variables.
sh_in "$PW" "product_load pwr; $SHOW"
t_eq "real pwr metadata" "$OUT" "pwr|$PW/products/pwr|$PWPROJECT|$PWVER|pandapwr.local"

# Real PWR files through the build script: the per-family UI builds, one image, documents only in the package.
reset; export STUB_BUILD_OUT="$PW/build/pwr/$PWPROJECT.bin" STUB_BUILD_SIZE=1310720
run / "$PW/tools/build.sh" pwr fullclean; LOG=$(cat "$STUB_LOG")
t_rc "real pwr metadata builds through the script" 0; t_has "real pwr build runs the UI build" "$LOG" "bun run build"
t_eq "real pwr zip holds the image, the install document, and the checksums" "$(zip_names "$PW/dist/pwr/$PWPROJECT-$PWVER.zip" | paste -sd, -)" "$PWPROJECT.bin,INSTALL.md,SHA256SUMS.txt"
t_eq "real pwr checksums list the image only" "$(awk '{print $2}' "$PW/dist/pwr/SHA256SUMS.txt")" "$PWPROJECT.bin"
t_has "real pwr build passes the container build the product folder" "$LOG" "idf.py -C products/pwr -B build/pwr"

# -- first install ----------------------------------------------------------------------------------------------------------
INST="$PW/tools/install-from-stock.sh"
reset
run "$DECOY" "$INST" pwr; t_rc "pwr install needs a host" 1; t_nocalls "pwr install without a host makes no call"
run / bash "$PW/products/pwr/tools/install-from-stock.sh"; t_rc "pwr local install needs a host" 1; t_nocalls "pwr local install without a host makes no call"
run / bash "$PW/products/pwr/tools/install-from-stock.sh" ''; t_rc "pwr local install refuses an empty host" 1; t_nocalls "empty pwr host makes no call"
run / bash "$PW/products/pwr/tools/install-from-stock.sh" h extra; t_rc "pwr local install refuses extra arguments" 1; t_nocalls "extra pwr argument makes no call"
for bad in 'a/b' '-x' 'h;x' 'h h' '10.0.0.1/ota' 'h?x' 'h@x' 'h:99999999'; do
    run / bash "$PW/products/pwr/tools/install-from-stock.sh" "$bad"
    t_rc "pwr install refuses the host [$bad]" 1; t_nocalls "pwr host [$bad] makes no call"
done
pwrimage "$PWIMAGE" "$PWPROJECT" 12 100 299 4096
rm -f "$PWIMAGE"; run / "$INST" pwr 10.0.0.8
t_rc "pwr install without an image" 1; t_nocalls "missing pwr image makes no call"
# Every image rule stops before any network call. Each row: description, then the pwrimage arguments after the file name.
while IFS='|' read -r desc args; do
    [ -n "$desc" ] || continue
    reset; eval "pwrimage \"\$PWIMAGE\" $args"
    run / "$INST" pwr 10.0.0.8
    t_rc "pwr install refuses $desc" 1; t_nocalls "pwr install $desc makes no call"
done <<'EOT'
an image of another project|other_fw 12 100 299 4096
the stock project|panda_pwr 12 100 299 4096
an ESP32-C3 image|panda_pwr_open 5 100 299 4096
chip ID 0|panda_pwr_open 0 100 299 4096
a minimum revision above v1.2|panda_pwr_open 12 103 299 4096
a maximum revision below v1.2|panda_pwr_open 12 100 101 4096
a flash mode other than DIO|panda_pwr_open 12 100 299 4096 none 3 0x2F
flash parameters of 2 MB|panda_pwr_open 12 100 299 4096 none 2 0x1F
a missing appended hash|panda_pwr_open 12 100 299 4096 nohash
a missing app description|panda_pwr_open 12 100 299 4096 nodesc
a bad segment checksum|panda_pwr_open 12 100 299 4096 checksum
a bad appended SHA-256|panda_pwr_open 12 100 299 4096 sha
an image one byte above the app slot|panda_pwr_open 12 100 299 1310721
EOT
reset; head -c 256 /dev/zero >"$PWIMAGE"; run / "$INST" pwr 10.0.0.8
t_rc "pwr install refuses a zero image" 1; t_nocalls "zero pwr image makes no call"
reset; printf '\xe9' >"$PWIMAGE"; run / "$INST" pwr 10.0.0.8
t_rc "pwr install refuses a one-byte image" 1; t_nocalls "one-byte pwr image makes no call"
# An image of exactly the slot size passes the image rules. The device check, which fails here, comes next.
reset; pwrimage "$PWIMAGE" "$PWPROJECT" 12 100 299 1310720
run / "$INST" pwr 10.0.0.8
t_rc "pwr install passes the image rules at the exact slot size" 1
t_has "pwr install probes the device at the exact slot size" "$(cat "$STUB_LOG")" "http://10.0.0.8/get_state"
t_lacks "pwr install sends nothing after a failed device check" "$(cat "$STUB_LOG")" "-X POST"
# The device checks.
pwrimage "$PWIMAGE" "$PWPROJECT" 12 100 299 8192
reset; export STUB_INFO_BEFORE="$(info_json "$PWPROJECT" 0.1.0)" STUB_STATE_BEFORE="$STOCK_STATE"
run / "$INST" pwr 10.0.0.8; LOG=$(cat "$STUB_LOG")
t_rc "pwr install refuses a device that answers /api/info as the open firmware" 1
t_lacks "pwr install does not probe that device for stock" "$LOG" "get_state"; t_lacks "pwr install does not upload to that device" "$LOG" "-X POST"
for body in '{"fw_version":"x"}' '{"fw_version":"x","ap_ssid":"a"}' '{"fw_version":1,"ap_ssid":"a","sta_ip":"b"}' '[1,2]' 'not json' '"text"' '<html>captive portal</html>' '{}' 'null'; do
    reset; export STUB_STATE_BEFORE="$body"
    run / "$INST" pwr 10.0.0.8; LOG=$(cat "$STUB_LOG")
    t_rc "pwr install refuses the /get_state answer [$body]" 1
    t_lacks "pwr install uploads nothing after [$body]" "$LOG" "-X POST"
done
reset; run / "$INST" pwr 10.0.0.8; LOG=$(cat "$STUB_LOG")
t_rc "pwr install refuses a device without /get_state" 1; t_lacks "pwr install uploads nothing without /get_state" "$LOG" "-X POST"
# Success: a stock device, one raw upload to /setotadata, no restart.
reset; export STUB_STATE_BEFORE="$STOCK_STATE" STUB_INFO_BEFORE="Redirect to the captive portal"
run / "$INST" pwr 10.0.0.8; LOG=$(cat "$STUB_LOG")
t_rc "pwr install of a stock device succeeds" 0
t_lacks "pwr install does not print the SoftAP password" "$OUT" "SECRET-AP-PW"; t_lacks "pwr install does not log the SoftAP password" "$LOG" "SECRET-AP-PW"
t_has "pwr install uploads raw to /setotadata" "$LOG" "-X POST -H Content-Type: application/octet-stream --data-binary @$PWIMAGE http://10.0.0.8/setotadata"
t_has "pwr install bounds the upload at 300 seconds" "$LOG" "-m 300 -w"
t_lacks "pwr install sends no OTA-Type header" "$LOG" "OTA-Type"; t_lacks "pwr install sends no multipart form" "$LOG" " -F "; t_lacks "pwr install sends no form flag" "$LOG" "--form"
t_eq "pwr install sends exactly one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
BEFORE=${LOG%%-X POST*}; t_has "pwr install probes /get_state before the upload" "$BEFORE" "http://10.0.0.8/get_state"
t_has "pwr install checks /api/info before the upload" "$BEFORE" "http://10.0.0.8/api/info"
t_lacks "pwr install does not restart the device" "$LOG" "restart"; t_lacks "pwr install calls no reset route" "$LOG" "/cmd"
t_lacks "pwr install never uses the stock form route" "$LOG" "/set "; t_lacks "pwr install never uses the stock OTA route of the open firmware" "$LOG" "/ota"
t_lacks "pwr install calls no flash tool" "$LOG" "esptool"; t_lacks "pwr install calls no remote shell" "$LOG" "ssh"
# The same flow through the root dispatcher with the default product script.
reset; export STUB_STATE_BEFORE="$STOCK_STATE"
run / "$PW/tools/install-from-stock.sh" pwr 10.0.0.9; t_rc "pwr install through the dispatcher succeeds" 0
t_has "pwr dispatcher forwards the host" "$(cat "$STUB_LOG")" "http://10.0.0.9/setotadata"
# Failed or partial uploads: exit 1 and exactly one upload.
while IFS='|' read -r desc code body; do
    [ -n "$desc" ] || continue
    reset; export STUB_STATE_BEFORE="$STOCK_STATE" STUB_OTA_CODE="$code" STUB_SETOTA_BODY="$body"
    run / "$INST" pwr 10.0.0.8
    t_rc "pwr install reports $desc as an error" 1
    t_eq "pwr install $desc sends one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
done <<'EOT'
HTTP 500|500|update succeed
HTTP 404|404|not found
HTTP 200 with another text|200|update failed
HTTP 200 with no text|200|
HTTP 200 with the text and a trailing space|200|update succeed 
HTTP 200 with the text in capitals|200|UPDATE SUCCEED
HTTP 200 with a longer text|200|update succeed now
EOT
# A body of two lines is not the exact text either. The table above cannot hold a newline.
reset; export STUB_STATE_BEFORE="$STOCK_STATE" STUB_SETOTA_BODY=$'update succeed\nupdate succeed'
run / "$INST" pwr 10.0.0.8
t_rc "pwr install reports a two-line 200 body as an error" 1
t_eq "pwr install sends one upload for a two-line 200 body" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
for rc in 28 7 52 56 18; do
    reset; export STUB_STATE_BEFORE="$STOCK_STATE" STUB_CURL_RC="$rc"
    run / "$INST" pwr 10.0.0.8
    t_rc "pwr install reports curl exit $rc as an error" 1
    t_eq "pwr install sends one upload when curl exits $rc" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
    t_lacks "pwr install curl $rc calls no flash tool" "$(cat "$STUB_LOG")" "esptool"
done
# Interruption: SIGTERM to the process group while the upload runs. Sets OUT and RC.
# run_signal <cwd> <command ...>: starts the command in its own session, blocks until the hanging curl stub publishes
# a byte on a FIFO, then sends SIGTERM to the group. The read has a bounded wait; there is no polling sleep.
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
reset; export STUB_STATE_BEFORE="$STOCK_STATE" STUB_HANG=1
run_signal / "$INST" pwr 10.0.0.8; LOG=$(cat "$STUB_LOG")
t_rc "pwr install exits 143 after SIGTERM during the upload" 143
t_eq "pwr install made one upload before SIGTERM" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"; t_lacks "pwr install calls no flash tool after SIGTERM" "$LOG" "esptool"

# -- restore ----------------------------------------------------------------------------------------------------------------
RST="$PW/tools/restore-stock.sh"
STOCKIMG="$TMP/pwr-stock-like.bin"; pwrimage "$STOCKIMG" panda_pwr 12 100 199 795056
PWTMP="$TMP/pwrtmp"; mkdir -p "$PWTMP"; export TMPDIR="$PWTMP"
leftovers() { find "$PWTMP" -name 'panda-pwr-stock.*' | wc -l | tr -d ' '; }
reset; run / bash "$PW/products/pwr/tools/restore-stock.sh" h extra; t_rc "pwr restore refuses extra arguments" 1; t_nocalls "extra pwr restore argument makes no call"
for bad in 'a/b' '-x' 'h;x' 'h h'; do
    reset; run / "$RST" pwr "$bad"; t_rc "pwr restore refuses the host [$bad]" 1; t_nocalls "pwr restore host [$bad] makes no call"
done
reset; export STUB_DL_FILE="$STOCKIMG"
run / "$RST" pwr 10.0.0.8; LOG=$(cat "$STUB_LOG")
t_rc "pwr restore refuses a wrong download hash" 1
t_lacks "pwr restore does not contact the device after a bad hash" "$LOG" "10.0.0.8"; t_eq "pwr restore removes its temporary file after a bad hash" "$(leftovers)" "0"
t_has "pwr restore downloads only from the pinned URL over https" "$LOG" "--proto =https -m 300 -o"
t_has "pwr restore uses the published URL" "$LOG" "https://raw.githubusercontent.com/bigtreetech/PandaPWR/master/Firmware/1.0.0.1/panda_pwr-v1.0.0.1.bin"
# With the pinned hash accepted by the stub, the image header rules still stop the restore before any device call.
while IFS='|' read -r desc args; do
    [ -n "$desc" ] || continue
    reset; eval "pwrimage \"\$TMP/bad-stock.bin\" $args"; export STUB_DL_FILE="$TMP/bad-stock.bin" STUB_SHA="$PWPINNED"
    run / "$RST" pwr 10.0.0.8; LOG=$(cat "$STUB_LOG")
    t_rc "pwr restore refuses $desc" 1
    t_lacks "pwr restore $desc does not contact the device" "$LOG" "10.0.0.8"; t_eq "pwr restore $desc removes its temporary file" "$(leftovers)" "0"
done <<'EOT'
an image of another project|panda_pwr_open 12 100 199 4096
an ESP32-C3 image|panda_pwr 5 100 199 4096
a minimum revision above v1.2|panda_pwr 12 103 199 4096
a bad segment checksum|panda_pwr 12 100 199 4096 checksum
a bad appended SHA-256|panda_pwr 12 100 199 4096 sha
an image above the app slot|panda_pwr 12 100 199 1310721
EOT
reset; export STUB_DL_FILE="$TMP/bad-stock.bin" STUB_SHA="$PWPINNED"; printf 'stock-image\n' >"$TMP/bad-stock.bin"
run / "$RST" pwr 10.0.0.8; t_rc "pwr restore refuses a download that is no image" 1; t_lacks "pwr restore does not contact the device for a text file" "$(cat "$STUB_LOG")" "10.0.0.8"
# Device identity.
export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED"
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED"
run / "$RST" pwr 10.0.0.8; t_rc "pwr restore needs /api/info" 1; t_lacks "pwr restore does not upload without /api/info" "$(cat "$STUB_LOG")" "-X POST"
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE="$(info_json other_fw 1.0.0)"
run / "$RST" pwr 10.0.0.8; t_rc "pwr restore refuses a device that runs another project" 1
t_lacks "pwr restore does not upload to that device" "$(cat "$STUB_LOG")" "-X POST"
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE='{"project":"panda_pwr_open","version":"0.1.0","chip":"esp32c3","running":"app0"}'
run / "$RST" pwr 10.0.0.8; t_rc "pwr restore refuses another chip" 1
t_lacks "pwr restore does not upload for another chip" "$(cat "$STUB_LOG")" "-X POST"
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE='{"project":"panda_pwr_open","version":"0.1.0","running":"app0"}'
run / "$RST" pwr 10.0.0.8; t_rc "pwr restore refuses a device with no chip field" 1; t_lacks "pwr restore does not upload without a chip" "$(cat "$STUB_LOG")" "-X POST"
# Success with an explicit host. The default-host fallback is covered by product_load (section 1) and the dispatcher
# forwarding test (section 7).
OPENINFO='{"project":"panda_pwr_open","version":"0.1.0","chip":"esp32c2","running":"app0","build":"Nov 3 2026 19:00:00"}'
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE="$OPENINFO" STUB_STATE_AFTER="$STOCK_STATE"
run "$DECOY" "$RST" pwr 10.9.8.7; LOG=$(cat "$STUB_LOG")
t_rc "pwr restore with an explicit host succeeds" 0
t_has "pwr restore uploads to /ota" "$LOG" "-X POST -H OTA-Type: ota_fw -H Content-Type: application/octet-stream --data-binary @"; t_has "pwr restore uses the explicit host" "$LOG" "http://10.9.8.7/ota"
t_lacks "pwr restore does not use the default host" "$LOG" "pandapwr.local"
t_has "pwr restore bounds the upload at 300 seconds" "$LOG" "-m 300 -w"
t_lacks "pwr restore does not print the SoftAP password" "$OUT$LOG" "SECRET-AP-PW"
BEFORE=${LOG%%-X POST*}; t_lacks "pwr restore probes the stock page only after the upload" "$BEFORE" "get_state"
t_has "pwr restore checks the running project before the upload" "$BEFORE" "http://10.9.8.7/api/info"
t_eq "pwr restore sends exactly one upload" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"; t_lacks "pwr restore never uses /setotadata" "$LOG" "setotadata"
t_eq "pwr restore removes its temporary file" "$(leftovers)" "0"
t_lacks "pwr restore calls no flash tool" "$LOG" "esptool"; t_lacks "pwr restore calls no remote shell" "$LOG" "ssh"
# Upload errors and the missing stock answer.
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE="$OPENINFO" STUB_STATE_AFTER="$STOCK_STATE" STUB_OTA_CODE=500
run / "$RST" pwr 10.9.8.7; t_rc "pwr restore reports an upload error" 1
t_eq "pwr restore sends one upload before the error" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_lacks "pwr restore does not wait after an error" "$(cat "$STUB_LOG")" "get_state"; t_eq "pwr restore removes its temporary file after an error" "$(leftovers)" "0"
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE="$OPENINFO" STUB_STATE_AFTER="$STOCK_STATE" STUB_CURL_RC=28
run / "$RST" pwr 10.9.8.7; t_rc "pwr restore reports a curl timeout" 1
t_eq "pwr restore sends one upload before the timeout" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_lacks "pwr restore does not wait after a timeout" "$(cat "$STUB_LOG")" "get_state"
# The wait keeps the shipped 300 s deadline and the 5 s poll. The controlled clock makes the wait a poll count, and
# the count is asserted as a literal, so a changed poll interval, deadline, or clock source fails it.
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE="$OPENINFO"
run / "$RST" pwr 10.9.8.7; LOG=$(cat "$STUB_LOG")
t_rc "pwr restore without a stock answer exits 1" 1
t_eq "pwr restore sent one upload before the wait" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_eq "pwr restore polls 60 times in a 300 s wait" "$(grep -c '^sleep 5$' "$STUB_LOG")" "60"
t_has "pwr restore probed /get_state during the wait" "$LOG" "http://10.9.8.7/get_state"; t_lacks "pwr restore calls no flash tool during the wait" "$LOG" "esptool"
# A rejected stock answer does not end the wait early, so these cases run a fixture copy whose WAIT_SECONDS is 10 s.
# That copy gives two 5 s polls. The 300 s deadline above keeps its own poll count, and this count fails here too when
# the poll interval or the deadline arithmetic changes.
RSTSHORT="$PW/products/pwr/tools/restore-stock-short.sh"
cp "$PW/products/pwr/tools/restore-stock.sh" "$RSTSHORT"; sed -i 's/^WAIT_SECONDS=300$/WAIT_SECONDS=10/' "$RSTSHORT"
grep -qx 'WAIT_SECONDS=10' "$RSTSHORT" || { echo "FAIL: the short-wait restore copy was not created"; exit 1; }
for body in '{"fw_version":"x"}' 'not json' '<html>captive portal</html>'; do
    reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE="$OPENINFO" STUB_STATE_AFTER="$body"
    run / "$RSTSHORT" 10.9.8.7; LOG=$(cat "$STUB_LOG")
    t_rc "pwr restore does not accept the stock probe answer [$body]" 1
    t_eq "pwr restore [$body] stops after 2 polls of a 10 s wait" "$(grep -c '^sleep 5$' "$STUB_LOG")" "2"
    t_has "pwr restore [$body] probes /get_state during the wait" "$LOG" "http://10.9.8.7/get_state"
done
# Interruption of the restore upload removes the temporary file.
reset; export STUB_DL_FILE="$STOCKIMG" STUB_SHA="$PWPINNED" STUB_INFO_BEFORE="$OPENINFO" STUB_HANG=1
run_signal / "$RST" pwr 10.9.8.7; LOG=$(cat "$STUB_LOG")
t_rc "pwr restore exits 143 after SIGTERM during the upload" 143
t_eq "pwr restore removes its temporary file after SIGTERM" "$(leftovers)" "0"; t_eq "pwr restore made one upload before SIGTERM" "$(grep -c -- '-X POST' "$STUB_LOG")" "1"
t_lacks "pwr restore calls no flash tool after SIGTERM" "$LOG" "esptool"
unset TMPDIR; reset

# ---- 14. Breath probe tools ------------------------------------------------------------------------------------------------
# Contract: contract.md sections 9.1 to 9.6, with amendment A3 replacing stock recognition. The Breath suite covers the
# C3 image rules, HTTP-only stock recognition (plain and gzip), one raw POST /ota with both headers, the pinned-hash
# restore before device access, and the credential rule.
# Defect: an unvalidated or repeated upload, a redirect or multipart upload, a hash check after device access, a
# leftover download, a credential sentinel in output, or a PWR request.
# Gap: the suite runs its own loopback fixture and its own stub curl. It does not download the pinned stock file, contact
# a device, or exercise the real 300 s boot time. The Breath host suites and the firmware build are separate.
OUT=$(cd / && PATH="$REAL_PATH" timeout 120 bash "$ROOT/test/tools/test_breath.sh" 2>&1); RC=$?
t_rc "breath tool suite passes" 0

echo "passed: $PASS, failed: $FAIL"
[ "$FAIL" -eq 0 ]
