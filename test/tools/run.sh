#!/usr/bin/env bash
# Offline tests for tools/product.sh, the root scripts in tools/, and the stock tools in products/*/tools/.
# Usage: bash test/tools/run.sh
# Every case runs in a temporary repository-shaped fixture that holds copies of the real scripts and made-up products.
# curl, docker, bun, sleep, ssh, scp, and wget are replaced by stubs that log their calls. Nothing touches a device,
# the network, Docker, or the real dist/ and build/ folders. Rejection cases also assert that the stub log is empty.
# gen_corpus.py writes a corpus of product.conf and CMakeLists.txt files with expected results from an independent model.
# fake_stock_ws.py serves the stock Jetpack v2 /ws and POST /ota flow on 127.0.0.1 for the upload client tests.
# Justification rule: each numbered group names the contract it protects, a plausible defect it detects, and the stronger
# coverage that is absent. test/host/ota/test_ota.c builds a synthetic image head and checks the project field only.
# It therefore validates image-head handling only. For shell code, these tests are the only coverage for product
# resolution, target dispatch, package output, and the Jetpack v2 stock install and restore paths.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/panda-tools-test.XXXXXX")"
TMP="$(cd "$TMP" && pwd -P)"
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
    */ota) : >"$STUB_DIR/uploaded"; printf '{}\n%s' "${STUB_OTA_CODE:-200}"; exit 0 ;;
    https://*) if [ -n "$out" ]; then echo stock-image >"$out"; fi; exit 0 ;;
    */) if [ "${STUB_STOCK_PAGE:-0}" = 1 ]; then echo "<title>${STUB_STOCK_TITLE:-Panda Status V1}</title>"; exit 0; fi; exit 22 ;;
esac
exit 22
EOS
cat >"$STUBS/docker" <<'EOS'
#!/usr/bin/env bash
# Stub docker: logs the call and writes the fake firmware image named by STUB_BUILD_OUT.
echo "docker $*" >>"$STUB_LOG"
if [ -n "${STUB_BUILD_OUT:-}" ]; then
    mkdir -p "$(dirname "$STUB_BUILD_OUT")"; head -c "${STUB_BUILD_SIZE:-100}" /dev/zero >"$STUB_BUILD_OUT"
fi
EOS
cat >"$STUBS/bun" <<'EOS'
#!/usr/bin/env bash
echo "bun $*" >>"$STUB_LOG"
EOS
printf '#!/usr/bin/env bash\nexit 0\n' >"$STUBS/sleep"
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
    : >"$STUB_LOG"; rm -f "$STUB_DIR/uploaded"
    unset STUB_INFO_BEFORE STUB_INFO_AFTER STUB_STOCK_PAGE STUB_STOCK_TITLE STUB_OTA_CODE STUB_SHA STUB_BUILD_OUT STUB_BUILD_SIZE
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
    cp "$ROOT"/tools/*.sh "$r/tools/"
    echo "$r"
}
# Adds a made-up product: add_product <repo> <name> <project> <version> <host>.
add_product() {
    local d="$1/products/$2"
    mkdir -p "$d/install"
    printf 'cmake_minimum_required(VERSION 3.16)\nset(PROJECT_VER "%s")\ninclude($ENV{IDF_PATH}/tools/cmake/project.cmake)\nproject(%s)\n' \
        "$4" "$3" >"$d/CMakeLists.txt"
    printf '# test product\nDEFAULT_HOST=%s\n' "$5" >"$d/product.conf"
    printf 'Name,Type,SubType,Offset,Size\napp0, app, ota_0, 0x10000, 0x1000,\n' >"$d/partitions.csv"
    echo notes >"$d/install/README.txt"; printf 'x' >"$d/install/boot.bin"
}
# Writes an app image with the esp_app_desc_t fields the scripts read: mkimage <file> <project> <version>.
mkimage() {
    mkdir -p "$(dirname "$1")"
    python3 - "$@" <<'PY'
import struct, sys
path, project, version = sys.argv[1:4]
d = bytearray(0x100)
struct.pack_into("<I", d, 0x20, 0xABCD5432)
for off, val in ((0x30, version), (0x50, project), (0x70, "19:00:00"), (0x80, "Nov 3 2026")):
    d[off:off + len(val)] = val.encode()
open(path, "wb").write(d)
PY
}
# Prints an /api/info answer: info_json <project> <version>.
info_json() { printf '{"project":"%s","version":"%s","build":"%s","running":"app0"}' "$1" "$2" "$BUILD"; }
# Writes an ESP32 app image with the header and app description the Jetpack install script checks.
# jetimage <file> <project> <version> <chip id> <minimum revision> <size in bytes>
jetimage() {
    mkdir -p "$(dirname "$1")"
    python3 - "$@" <<'PY'
import struct, sys
path, project, version, chip, minrev, size = sys.argv[1:7]
d = bytearray(int(size))
d[0] = 0xE9
struct.pack_into("<H", d, 12, int(chip))
d[14] = min(int(minrev), 255)
struct.pack_into("<H", d, 15, int(minrev))
struct.pack_into("<I", d, 0x20, 0xABCD5432)
for off, val in ((0x30, version), (0x50, project), (0x70, "19:00:00"), (0x80, "Nov 3 2026")):
    d[off:off + len(val)] = val.encode()
open(path, "wb").write(d)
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
t_has "failed load names the problem" "$OUT" "not KEY=value"
sh_in "$R" "product_load alpha; product_load nope || echo rc=\$?; $EMPTY"
t_has "unknown name returns 1" "$OUT" "rc=1"; t_has "unknown name clears every variable" "$OUT" "[]"
t_has "unknown name lists known products" "$OUT" "Known products: alpha beta"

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
FIRST="$OUT"
sh_in "$R3" 'product_list | paste -sd, -'
t_eq "list is stable between calls" "$OUT" "$FIRST"
LC_ALL=en_US.UTF-8 LC_COLLATE=en_US.UTF-8 sh_in "$R3" 'product_list | paste -sd, -'
t_eq "list order does not depend on the locale" "$OUT" "$FIRST"
t_lacks "docs-only jetpack_v2 is not listed" ",$FIRST," ",jetpack_v2,"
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

# ---- 4. helper: invalid, missing, and duplicate metadata ---------------------------------------------------------------
# Contract: accepted metadata holds exactly one project(...) line, one set(PROJECT_VER ...) line, and one
# DEFAULT_HOST= line. It holds no unknown key, NUL byte, or CRLF.
# Defect: a first-match read such as grep -m1 that accepts a duplicate or a commented line. The builder and the OTA
# script could then disagree on the project or the version.
# Gap: each named case tests one rule. Section 5 covers rule combinations, and no host test runs CMake itself.
# Expects product_load of <slug> to fail with a message that holds <text>: expect_reject <name> <repo> <slug> <text>.
expect_reject() {
    sh_in "$2" "product_load $3 || echo rc=\$?; $EMPTY"
    t_has "$1: rejected" "$OUT" "rc=1"; t_has "$1: reason" "$OUT" "$4"; t_has "$1: nothing loaded" "$OUT" "[]"
}
M=$(new_repo)
fresh() { rm -rf "$M/products/m"; add_product "$M" m m_fw 1.0.0 m.local; }
fresh; printf 'project(a_fw)\nproject(b_fw)\nset(PROJECT_VER "1.0.0")\n' >"$M/products/m/CMakeLists.txt"
expect_reject "two project lines" "$M" m "exactly one line project("
fresh; printf 'project(a_fw)\nset(PROJECT_VER "1.0.0")\nset(PROJECT_VER "1.0.0")\n' >"$M/products/m/CMakeLists.txt"
expect_reject "two version lines" "$M" m "exactly one line set(PROJECT_VER"
fresh; printf 'set(PROJECT_VER "1.0.0")\n' >"$M/products/m/CMakeLists.txt"
expect_reject "no project line" "$M" m "exactly one line project("
fresh; printf 'project(a_fw)\n# set(PROJECT_VER "1.0.0")\n' >"$M/products/m/CMakeLists.txt"
expect_reject "commented version only" "$M" m "exactly one line set(PROJECT_VER"
fresh; printf 'project(a-b)\nset(PROJECT_VER "1.0.0")\n' >"$M/products/m/CMakeLists.txt"
expect_reject "unsafe project name" "$M" m "exactly one line project("
fresh; printf 'project(a_fw)\nset(PROJECT_VER "1.0;touch x")\n' >"$M/products/m/CMakeLists.txt"
expect_reject "unsafe version" "$M" m "exactly one line set(PROJECT_VER"
fresh; printf 'DEFAULT_HOST=a.local\nDEFAULT_HOST=a.local\n' >"$M/products/m/product.conf"
expect_reject "two DEFAULT_HOST lines" "$M" m "exactly one DEFAULT_HOST"
fresh; printf '# nothing\n' >"$M/products/m/product.conf"
expect_reject "no DEFAULT_HOST line" "$M" m "exactly one DEFAULT_HOST"
fresh; printf 'DEFAULT_HOST=a.local\nOTHER=1\n' >"$M/products/m/product.conf"
expect_reject "unknown key" "$M" m "unknown key OTHER"
fresh; printf 'DEFAULT_HOST=$(touch %s/CANARY2)\n' "$M" >"$M/products/m/product.conf"
expect_reject "command substitution as value" "$M" m "unsafe DEFAULT_HOST"
fresh; printf 'touch %s/CANARY2\nDEFAULT_HOST=a.local\n' "$M" >"$M/products/m/product.conf"
expect_reject "shell command as a line" "$M" m "not KEY=value"
fresh; printf 'DEFAULT_HOST=a.local\r\n' >"$M/products/m/product.conf"
expect_reject "CRLF value" "$M" m "unsafe DEFAULT_HOST"
fresh; printf 'DEFAULT_HOST=a\0b\n' >"$M/products/m/product.conf"
expect_reject "NUL byte" "$M" m "NUL byte"
t_eq "rejected config never runs a command" "$([ -e "$M/CANARY2" ] && echo ran || echo clean)" "clean"
fresh; rm "$M/products/m/product.conf"
expect_reject "missing product.conf" "$M" m "no product.conf"
fresh; rm "$M/products/m/CMakeLists.txt"
expect_reject "missing CMakeLists.txt" "$M" m "no CMakeLists.txt"
fresh; printf '\n# header\n\nDEFAULT_HOST=10.0.0.5:8080\n' >"$M/products/m/product.conf"
sh_in "$M" "product_load m; $SHOW"; t_has "comments, blank lines, and host:port are accepted" "$OUT" "|m_fw|1.0.0|10.0.0.5:8080"
fresh; printf 'project(a_fw)\nset(PROJECT_VER "1.0.0")' >"$M/products/m/CMakeLists.txt"
sh_in "$M" "product_load m; $SHOW"; t_has "last line without a newline is read" "$OUT" "|a_fw|1.0.0|m.local"

# ---- 5. helper: generated corpus ----------------------------------------------------------------------------------------
# Contract: the shell parser accepts and rejects the generated files exactly as the Python model says, and a rejected
# file leaves no product variable set. At least 20 accepted cases must exist.
# Defect: drift between the shell parser and the documented rules on line order, CRLF, or comment adjacency. A real
# product would then fail to build or to receive an update.
# Gap: the model restates the shell rules and does not model CMake, so a wrong rule in both files stays invisible. The
# runner has a 120 s cap, which limits the corpus size.
CORPUS="$TMP/corpus"
SUMMARY=$(python3 "$HERE/gen_corpus.py" "$CORPUS")
t_has "corpus is generated" "$SUMMARY" "cases="
C=$(new_repo); add_product "$C" fz fz_fw 1.0.0 fz.local
cp "$C/products/fz/CMakeLists.txt" "$C/CMakeLists.orig"; cp "$C/products/fz/product.conf" "$C/product.orig"
cat >"$TMP/corpus_runner.sh" <<'EOS'
# Loads product fz once per corpus file in one shell and compares the result with the .expect file.
set -euo pipefail
R="$1"; CORPUS="$2"; n=0; bad=0
source "$R/tools/product.sh"
for f in "$CORPUS"/*.in; do
    name=$(basename "$f" .in); n=$((n + 1))
    cp "$R/CMakeLists.orig" "$R/products/fz/CMakeLists.txt"; cp "$R/product.orig" "$R/products/fz/product.conf"
    if [ "${name%%-*}" = conf ]; then cp "$f" "$R/products/fz/product.conf"; else cp "$f" "$R/products/fz/CMakeLists.txt"; fi
    if product_load fz 2>/dev/null; then
        got="ok|$PROJECT|$VERSION|$DEFAULT_HOST"
    elif [ -z "$PRODUCT$PDIR$PROJECT$VERSION$DEFAULT_HOST" ]; then
        got="fail"
    else
        got="fail-with-leftovers"
    fi
    if [ "$got" != "$(cat "${f%.in}.expect")" ]; then
        bad=$((bad + 1)); echo "MISMATCH $name: expected [$(cat "${f%.in}.expect")] got [$got]"
    fi
done
echo "checked=$n mismatches=$bad"
EOS
OUT=$(timeout 120 bash "$TMP/corpus_runner.sh" "$C" "$CORPUS" 2>&1); RC=$?
t_has "corpus: parser agrees with the reference model" "$OUT" "mismatches=0"
t_rc "corpus: runner finished" 0
t_has "corpus: both accepted and rejected cases exist" "$SUMMARY" "accepted="
ACCEPTED=${SUMMARY##*accepted=}; ACCEPTED=${ACCEPTED%% *}
if [ "$ACCEPTED" -ge 20 ]; then pass; else fail "corpus: too few accepted cases" "$SUMMARY"; fi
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
run "$S" "$S/tools/ota.sh" jetpack_v2
t_has "docs-only target is unsupported" "$OUT" "not a supported product"; t_has "docs-only target lists known products" "$OUT" "Known products: alpha beta"
run "$S" "$S/tools/ota.sh"; t_rc "ota without a product" 1; t_nocalls "ota without a product makes no external call"
run "$S" "$S/tools/ota.sh" alpha h extra; t_rc "ota with too many arguments" 1; t_has "ota usage" "$OUT" "Usage"; t_nocalls "ota usage makes no call"
run "$S" "$S/tools/ota.sh" alpha; t_rc "ota without an image" 1; t_has "ota names the missing image" "$OUT" "alpha_fw.bin not found"; t_nocalls "missing image makes no call"
mkimage "$S/dist/alpha/alpha_fw.bin" other_fw 1.2.3
run "$S" "$S/tools/ota.sh" alpha 10.1.2.3
t_rc "ota refuses an image of another project" 1; t_has "ota names both projects" "$OUT" "is for project other_fw, but product alpha builds alpha_fw"
t_nocalls "wrong image makes no curl call"
head -c 256 /dev/zero >"$S/dist/alpha/alpha_fw.bin"
run "$S" "$S/tools/ota.sh" alpha 10.1.2.3; t_rc "ota refuses an image without an app description" 1; t_nocalls "bad image makes no curl call"
# The image version differs from the CMake version on purpose: only the project must match.
mkimage "$S/dist/alpha/alpha_fw.bin" alpha_fw 7.7.7
export STUB_INFO_BEFORE="$(info_json alpha_fw 7.7.6)" STUB_INFO_AFTER="$(info_json alpha_fw 7.7.7)"
run "$DECOY" "$S/tools/ota.sh" alpha
t_rc "ota succeeds from another working directory" 0; t_has "ota reports the running image" "$OUT" "running: alpha_fw 7.7.7"
LOG=$(cat "$STUB_LOG")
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
t_rc "ota refuses a device that runs another project" 1; t_has "ota names the device project" "$OUT" "the device runs other_fw, the image is beta_fw"
t_lacks "ota does not upload to that device" "$LOG" "-X POST"
reset; export STUB_INFO_BEFORE="$(info_json beta_fw 1.0.0)" STUB_INFO_AFTER="$(info_json beta_fw 2.0.0)" STUB_OTA_CODE=500
run / "$S/tools/ota.sh" beta; t_rc "ota reports an upload error" 1; t_has "ota prints the HTTP status" "$OUT" "HTTP 500"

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
t_rc "install refuses a product without a stock install" 1; t_has "install names the missing script" "$OUT" "has no stock install"
run / "$S/tools/restore-stock.sh" beta
t_rc "restore refuses a product without a stock restore" 1; t_has "restore names the missing script" "$OUT" "has no stock restore"
for tgt in jetpack_v2 nope ''; do
    run / "$S/tools/install-from-stock.sh" "$tgt" 1.2.3.4; t_rc "install refuses target '$tgt'" 1
    run / "$S/tools/restore-stock.sh" "$tgt"; t_rc "restore refuses target '$tgt'" 1
done
run / "$S/tools/install-from-stock.sh" jetpack_v2 1.2.3.4; t_has "install of docs-only target is unsupported" "$OUT" "not a supported product"
run / "$S/tools/install-from-stock.sh" alpha; t_rc "install needs a host" 1; t_has "install usage" "$OUT" "Usage"; t_lacks "install without host runs nothing" "$OUT" "stub-"
run / "$S/tools/install-from-stock.sh" alpha ''; t_rc "install refuses an empty host" 1; t_lacks "install with an empty host runs nothing" "$OUT" "stub-"
run / "$S/tools/install-from-stock.sh" alpha h extra; t_rc "install refuses extra arguments" 1
run / "$S/tools/restore-stock.sh" alpha h extra; t_rc "restore refuses extra arguments" 1
t_nocalls "dispatcher rejections make no external call"

# ---- 8. V1 scripts with the real status metadata -------------------------------------------------------------------------
# Contract: the V1 scripts use the real products/status metadata. They refuse a device that runs another project or
# the open firmware, and they check the download SHA-256 before they contact the device.
# Defect: a hash check after the device request, or a hardcoded host. A corrupt stock image would be flashed, or the
# wrong host would receive it.
# Gap: curl and sha256sum are stubs, so TLS and the real release file are untested. The assertions cover one pinned
# hash and one stock URL.
V=$(new_repo); mkdir -p "$V/products/status"
cp "$ROOT/products/status/CMakeLists.txt" "$ROOT/products/status/product.conf" "$V/products/status/"
cp -r "$ROOT/products/status/tools" "$V/products/status/tools"
VPROJECT=$(sed -nE 's/^project\(([A-Za-z0-9_]+)\)/\1/p' "$ROOT/products/status/CMakeLists.txt")
reset
run / "$V/tools/install-from-stock.sh" status 10.0.0.9; t_rc "V1 install without an image" 1; t_has "V1 install names the missing image" "$OUT" "$VPROJECT.bin not found"
t_nocalls "V1 install without an image makes no call"
mkimage "$V/dist/status/$VPROJECT.bin" panda_status 1.0.0
run / "$V/tools/install-from-stock.sh" status 10.0.0.9
t_rc "V1 install refuses an image of another project" 1; t_has "V1 install names both projects" "$OUT" "is for project panda_status, but product status builds $VPROJECT"
t_nocalls "V1 install with a wrong image makes no curl call"
run / "$V/tools/install-from-stock.sh" status; t_rc "V1 install needs a host" 1; t_nocalls "V1 install without a host makes no call"
run / bash "$V/products/status/tools/install-from-stock.sh"; t_rc "V1 local install needs a host" 1; t_has "V1 local install usage" "$OUT" "Usage"
t_nocalls "V1 local install without a host makes no call"
run / bash "$V/products/status/tools/install-from-stock.sh" ''; t_rc "V1 local install refuses an empty host" 1; t_nocalls "empty host makes no call"
# The image version differs from the CMake version on purpose.
mkimage "$V/dist/status/$VPROJECT.bin" "$VPROJECT" 9.9.9
export STUB_INFO_BEFORE="$(info_json "$VPROJECT" 9.0.0)"
run / "$V/tools/install-from-stock.sh" status 10.0.0.9; LOG=$(cat "$STUB_LOG")
t_rc "V1 install refuses a device that already runs the open firmware" 1; t_has "V1 install names the ota script" "$OUT" "Use tools/ota.sh status 10.0.0.9"
t_lacks "V1 install does not upload to that device" "$LOG" "-X POST"
reset; export STUB_STOCK_PAGE=1 STUB_INFO_AFTER="$(info_json "$VPROJECT" 9.9.9)"
run / "$V/tools/install-from-stock.sh" status 10.0.0.9; LOG=$(cat "$STUB_LOG")
t_rc "V1 install of a stock device succeeds" 0; t_has "V1 install reports the running image" "$OUT" "running: $VPROJECT 9.9.9 built $BUILD"
t_has "V1 install keeps the stock upload header" "$LOG" "OTA-Type: ota_fw"; t_has "V1 install uploads the image of the product" "$LOG" "--data-binary @$V/dist/status/$VPROJECT.bin"
BEFORE=${LOG%%-X POST*}; t_has "V1 install checks the device before the upload" "$BEFORE" "http://10.0.0.9/api/info"
reset; export STUB_SHA="$PINNED_SHA" STUB_INFO_BEFORE="$(info_json "$VPROJECT" 0.3.0)" STUB_STOCK_PAGE=1
run / bash "$V/products/status/tools/restore-stock.sh"; LOG=$(cat "$STUB_LOG")
t_rc "V1 restore with the default host succeeds" 0; t_has "V1 restore uses the status default host" "$LOG" "http://pandastatus.local/api/info"
t_has "V1 restore uploads to the default host" "$LOG" "http://pandastatus.local/ota"; t_has "V1 restore reports stock" "$OUT" "running: stock Panda Status V1"
reset; export STUB_SHA="$PINNED_SHA" STUB_INFO_BEFORE="$(info_json "$VPROJECT" 0.3.0)" STUB_STOCK_PAGE=1
run "$DECOY" "$V/tools/restore-stock.sh" status 10.20.30.40; LOG=$(cat "$STUB_LOG")
t_rc "V1 restore through the dispatcher succeeds" 0; t_has "V1 restore uses an explicit host" "$LOG" "http://10.20.30.40/ota"
t_lacks "V1 restore does not use the default host" "$LOG" "pandastatus.local"
reset; export STUB_INFO_BEFORE="$(info_json "$VPROJECT" 0.3.0)"
run / "$V/tools/restore-stock.sh" status 10.20.30.40; LOG=$(cat "$STUB_LOG")
t_rc "V1 restore refuses a wrong download hash" 1; t_has "V1 restore names the hash error" "$OUT" "SHA-256"
t_lacks "V1 restore does not contact the device after a bad hash" "$LOG" "10.20.30.40"
reset; export STUB_SHA="$PINNED_SHA" STUB_INFO_BEFORE="$(info_json other_fw 1.0.0)"
run / "$V/tools/restore-stock.sh" status 10.20.30.40; LOG=$(cat "$STUB_LOG")
t_rc "V1 restore refuses a device that runs another project" 1; t_has "V1 restore names the needed project" "$OUT" "the script needs $VPROJECT"
t_lacks "V1 restore does not upload to that device" "$LOG" "-X POST"
reset; run / "$V/tools/restore-stock.sh" status h extra; t_rc "V1 restore refuses extra arguments" 1; t_nocalls "extra argument makes no call"
for k in install-from-stock restore-stock; do
    t_eq "V1 $k keeps the stock URL" "$(grep -c 'raw.githubusercontent.com/bigtreetech/Panda_Status' "$ROOT/products/status/tools/$k.sh" || true)" "$([ "$k" = restore-stock ] && echo 1 || echo 0)"
done
t_has "V1 restore keeps the pinned hash" "$(cat "$ROOT/products/status/tools/restore-stock.sh")" "STOCK_SHA=\"$PINNED_SHA\""

# ---- 9. build script ------------------------------------------------------------------------------------------------------
# Contract: tools/build.sh rejects a bad target before bun or docker, enforces the app0 slot size, and writes
# dist/<product> with the image, the install files, and the checksums.
# Defect: a size check against the wrong partition or unit, or a package built before the size check. A too-large
# image would ship, or the slot message would be wrong.
# Gap: docker is a stub, so no idf.py or CMake build runs. One partition layout and one size pair are asserted.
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
t_rc "build of a made-up product succeeds" 0; t_has "build reports the slot usage" "$OUT" "app image: 100 bytes of 4096 slot bytes (2%)"
t_has "build uses the version from CMake in the package" "$OUT" "package: dist/alpha/alpha_fw-1.2.3.zip"
t_has "build passes fullclean to idf.py" "$LOG" "-B build/alpha fullclean build"; t_has "build installs UI packages" "$LOG" "bun install --frozen-lockfile"
t_eq "build writes the image under dist/<product>" "$([ -f "$B/dist/alpha/alpha_fw.bin" ] && echo yes)" "yes"
ZIPLIST=$(python3 -m zipfile -l "$B/dist/alpha/alpha_fw-1.2.3.zip" 2>&1)
t_has "zip holds the image" "$ZIPLIST" "alpha_fw.bin"; t_has "zip holds the install files" "$ZIPLIST" "boot.bin"; t_has "zip holds the checksums" "$ZIPLIST" "SHA256SUMS.txt"
t_has "checksums cover the image" "$(cat "$B/dist/alpha/SHA256SUMS.txt")" "alpha_fw.bin"
reset; export STUB_BUILD_OUT="$B/build/alpha/alpha_fw.bin" STUB_BUILD_SIZE=5000
run / "$B/tools/build.sh" alpha; t_rc "build refuses an image larger than app0" 1; t_has "build names the size error" "$OUT" "does not fit the app slot"

# ---- 10. real repository -------------------------------------------------------------------------------------------------
# Contract: the real repository loads status and lists the implemented targets, including the Jetpack v2 maintenance
# firmware. It keeps stock network code in products/<product>/tools instead of tools/.
# Defect: a script that sources product.conf, or stock code moved back to tools/. Config code would execute, or two
# copies would drift. A product with missing metadata would silently leave the build list.
# Gap: the checks are text greps. An indirect source or a renamed helper passes. The list check proves metadata only,
# not that the Jetpack v2 firmware builds.
reset
OUT=$(cd / && bash -c 'set -euo pipefail; source "$1/tools/product.sh"; product_load status; echo "$PRODUCT|$PROJECT|$VERSION|$DEFAULT_HOST"; product_list | paste -sd, -' _ "$ROOT" 2>&1)
RPROJECT=$(sed -nE 's/^project\(([A-Za-z0-9_]+)\)/\1/p' "$ROOT/products/status/CMakeLists.txt")
RVERSION=$(sed -nE 's/^set\(PROJECT_VER "([^"]+)"\)/\1/p' "$ROOT/products/status/CMakeLists.txt")
t_has "real status loads project, version, and default host" "$OUT" "status|$RPROJECT|$RVERSION|pandastatus.local"
t_has "real list includes status" ",$(echo "$OUT" | tail -n1)," ",status,"
t_has "real list includes the jetpack_v2 maintenance target" ",$(echo "$OUT" | tail -n1)," ",jetpack_v2,"
t_eq "real status config has exactly one DEFAULT_HOST line" "$(grep -c '^DEFAULT_HOST=' "$ROOT/products/status/product.conf")" "1"
t_eq "real status config has that exact line" "$(grep '^DEFAULT_HOST=' "$ROOT/products/status/product.conf")" "DEFAULT_HOST=pandastatus.local"
t_eq "no script sources product.conf" "$(grep -lE '(source|^\.)[[:space:]].*product\.conf' "$ROOT"/tools/*.sh "$ROOT"/products/*/tools/*.sh 2>/dev/null | wc -l | tr -d ' ')" "0"
t_eq "root stock wrappers hold no network code" "$(grep -lE 'curl|OTA-Type' "$ROOT/tools/install-from-stock.sh" "$ROOT/tools/restore-stock.sh" | wc -l | tr -d ' ')" "0"
t_eq "stock implementations moved out of tools/" "$([ -f "$ROOT/products/status/tools/install-from-stock.sh" ] && [ -f "$ROOT/products/status/tools/restore-stock.sh" ] && echo yes)" "yes"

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
cp "$ROOT/products/jetpack_v2/CMakeLists.txt" "$ROOT/products/jetpack_v2/product.conf" "$JET/products/jetpack_v2/"
cp -r "$ROOT/products/jetpack_v2/tools" "$JET/products/jetpack_v2/tools"
JPROJECT=$(sed -nE 's/^project\(([A-Za-z0-9_]+)\)/\1/p' "$ROOT/products/jetpack_v2/CMakeLists.txt")
JIMAGE="$JET/dist/jetpack_v2/$JPROJECT.bin"
JSTOCK_SHA="05d3fe408dc59e1279ae1bc4fb3b97cb88714f8068fd3cb5eb5a426f3231588e"
reset
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install without an image" 1
t_has "Jetpack install names the missing image" "$OUT" "$JPROJECT.bin not found"
t_lacks "Jetpack install failure text does not mention USB" "$OUT" "USB"
t_nocalls "Jetpack install without an image makes no call"
jetimage "$JIMAGE" other_fw 0.1.0 5 3 4096
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses an image of another project" 1
t_has "Jetpack install names both projects" "$OUT" "is for project other_fw, but product jetpack_v2 builds $JPROJECT"
t_nocalls "Jetpack install with a wrong project makes no call"
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 9 3 4096
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses another chip ID" 1
t_has "Jetpack install names the chip IDs" "$OUT" "chip ID 9, but Panda Jetpack v2 is chip ID 5"
t_nocalls "Jetpack install with a wrong chip ID makes no call"
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 5 4 4096
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses a minimum revision above 3" 1
t_has "Jetpack install names the revision limit" "$OUT" "revision 4 or later, above the accepted maximum 3"
t_nocalls "Jetpack install with a too-high revision makes no call"
# Contract: the install refuses an image one byte above the measured 0x1e0000 app slot before any network call, and
# accepts the exact slot size. Defect: a limit left at the old stock image size refuses valid images, and an off-by-one
# or missing limit sends an oversized image to the stock updater. No other test covers it: the stock updater's own
# size check and the build-time slot check in tools/build.sh do not run on this script's input.
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 5 3 1966081
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses an image above the slot size" 1
t_has "Jetpack install names the size limit" "$OUT" "1966081 bytes, above the 1966080-byte limit"
t_nocalls "Jetpack install with a too-large image makes no call"
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 5 3 1966080
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install passes the size check at the exact slot size" 1
t_has "Jetpack install checks the device after the size check" "$OUT" "does not serve the stock Panda Jetpack page"
t_lacks "Jetpack install does not refuse the slot size itself" "$OUT" "above the 1966080-byte limit"
jetimage "$JIMAGE" "$JPROJECT" 0.1.0 5 3 4096
reset; export STUB_INFO_BEFORE="$(info_json "$JPROJECT" 0.1.0)"
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses a device that answers /api/info" 1
t_has "Jetpack install sends that device to the update path" "$OUT" "Use tools/ota.sh jetpack_v2 10.0.0.9"
t_lacks "Jetpack install does not read the page of that device" "$(cat "$STUB_LOG")" "--compressed"
reset; export STUB_STOCK_PAGE=1 STUB_STOCK_TITLE="Panda Jetpack maintenance"
run / "$JET/tools/install-from-stock.sh" jetpack_v2 10.0.0.9
t_rc "Jetpack install refuses the maintenance page" 1
t_has "Jetpack install names the stock page" "$OUT" "does not serve the stock Panda Jetpack page"
t_lacks "Jetpack install does not upload to the maintenance page" "$OUT" "uploading to"
# Defect: stock v1.0.0 answers /api/info with a 302 captive-portal body that curl reports as success. A check that
# trusts any answer refuses every stock device. Port 1 on loopback refuses the upload connection at once.
reset; export STUB_INFO_BEFORE="Redirect to the captive portal" STUB_STOCK_PAGE=1 STUB_STOCK_TITLE="Panda Jetpack"
run / "$JET/tools/install-from-stock.sh" jetpack_v2 127.0.0.1:1
t_lacks "Jetpack install does not treat the stock redirect as the maintenance firmware" "$OUT" "answers /api/info"
t_has "Jetpack install accepts the stock device behind the redirect" "$OUT" "device: stock Panda Jetpack v1.0.0"
reset
run / "$JET/tools/restore-stock.sh" jetpack_v2 10.20.30.40
t_rc "Jetpack restore refuses a wrong download hash" 1
t_has "Jetpack restore names the hash error" "$OUT" "SHA-256"
t_lacks "Jetpack restore does not contact the device after a bad hash" "$(cat "$STUB_LOG")" "10.20.30.40"
reset; export STUB_SHA="$JSTOCK_SHA" STUB_INFO_BEFORE="$(info_json other_fw 1.0.0)"
run / "$JET/tools/restore-stock.sh" jetpack_v2 10.20.30.40
t_rc "Jetpack restore refuses a device that runs another project" 1
t_has "Jetpack restore names the needed project" "$OUT" "the script needs $JPROJECT"
t_lacks "Jetpack restore does not upload to that device" "$(cat "$STUB_LOG")" "-X POST"
reset; export STUB_SHA="$JSTOCK_SHA" STUB_INFO_BEFORE="$(info_json "$JPROJECT" 0.1.0)" STUB_STOCK_PAGE=1 STUB_STOCK_TITLE="Panda Jetpack"
run / "$JET/tools/restore-stock.sh" jetpack_v2
LOG=$(cat "$STUB_LOG")
t_rc "Jetpack restore with the default host succeeds" 0
t_has "Jetpack restore uses the Jetpack default host" "$LOG" "http://pandajetpack.local/api/info"
t_has "Jetpack restore uploads the stock image to the default host" "$LOG" "http://pandajetpack.local/ota"
t_has "Jetpack restore sends the stock upload header" "$LOG" "OTA-Type: ota_fw"
t_has "Jetpack restore reports the stock page" "$OUT" "running: stock Panda Jetpack v1.0.0"
t_has "Jetpack restore names the stock hotspot" "$OUT" "Panda_Jetpack_XXXXXXXXXXXX"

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
# Starts the fake stock device for one scenario and waits for its port. Sets FAKE_PID and FAKE_PORT.
start_fake() {
    python3 "$HERE/fake_stock_ws.py" --scenario "$1" --state "$2" &
    FAKE_PID=$!
    FAKE_PORT=$(python3 - "$2.ready" <<'PY'
import os, sys, time
end = time.monotonic() + 10
while time.monotonic() < end:
    try:
        port = open(sys.argv[1]).read().strip()
    except FileNotFoundError:
        port = ""
    if port:
        print(port); sys.exit(0)
    time.sleep(0.01)
sys.exit(1)
PY
    ) || true
}
# Prints one observed value of a fake device state file, or nothing.
fake_value() { sed -n "s/^$2=//p" "$1" 2>/dev/null; }
reset; start_fake ok "$TMP/ws-ok"
run "$TMP" python3 "$WSC" upload "127.0.0.1:$FAKE_PORT" "$WSIMAGE"
t_rc "stock_ws upload exits 0 on ok:1" 0
wait "$FAKE_PID" 2>/dev/null || true
t_eq "stock_ws uploads the whole image" "$(fake_value "$TMP/ws-ok" upload_bytes)" "$WSSIZE"
t_eq "stock_ws declares the exact image length" "$(fake_value "$TMP/ws-ok" content_length)" "$WSSIZE"
t_eq "stock_ws sends the stock upload type" "$(fake_value "$TMP/ws-ok" upload_type)" "ota_fw"
t_eq "stock_ws sends the octet-stream type" "$(fake_value "$TMP/ws-ok" upload_content_type)" "application/octet-stream"
t_eq "stock_ws sends the restart after ok:1" "$(fake_value "$TMP/ws-ok" reset)" "yes"
t_eq "stock_ws answers the stock ping" "$(fake_value "$TMP/ws-ok" pong)" "yes"
t_eq "the fake device sent an unrelated message" "$(fake_value "$TMP/ws-ok" unrelated)" "yes"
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
t_eq "the fake device saw no protocol error on a fragment" "$(fake_value "$TMP/ws-fragment" error)" ""
reset; start_fake quiet "$TMP/ws-quiet"
export PANDA_STOCK_WS_TIMEOUT=1
run "$TMP" python3 "$WSC" upload "127.0.0.1:$FAKE_PORT" "$WSIMAGE"
unset PANDA_STOCK_WS_TIMEOUT
t_rc "stock_ws exits 5 when no result arrives" 5
wait "$FAKE_PID" 2>/dev/null || true
t_eq "stock_ws sends no restart after a timeout" "$(fake_value "$TMP/ws-quiet" reset)" "no"
t_eq "the fake device saw no protocol error on a timeout" "$(fake_value "$TMP/ws-quiet" error)" ""

echo "passed: $PASS, failed: $FAIL"
[ "$FAIL" -eq 0 ]
