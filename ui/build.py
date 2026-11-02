#!/usr/bin/env python3
"""Build the Panda Status device UI into components/pd_common/www/index.html.gz.

Usage: python3 ui/build.py [--html PATH]

The script inlines style.css, the JavaScript files in js/, and the used icons from
icons.svg into index.html. It strips comments and indentation, checks that every
static string key exists in the English table, and writes the page with gzip -9
and no timestamp. --html also writes the plain page, for inspection.
Only the Python standard library is used. Icons: Lucide (ISC license).
"""
import gzip
import pathlib
import re
import sys

# Directory of the UI sources.
UI = pathlib.Path(__file__).resolve().parent
# The embedded, compressed page that components/pd_common/CMakeLists.txt embeds.
OUT = UI.parent / "components" / "pd_common" / "www" / "index.html.gz"
# JavaScript files in load order. i18n.js holds the string tables.
JS_FILES = ["i18n.js", "core.js", "app.js", "lights.js", "ha.js", "device.js", "setup.js", "main.js"]
# Gzip size target and ceiling in bytes.
TARGET, CEILING = 80 * 1024, 100 * 1024
# String key families that the code builds at run time, with their expansions.
FAMILIES = {
    "fx_": ["static", "breathing", "strobe", "wave", "marquee", "color_cycle", "rainbow", "progress"],
    "st_": ["idle", "preparing", "printing", "paused", "finished", "error"],
    "sth_": ["idle", "preparing", "printing", "paused", "finished", "error"],
    "th_": ["classic", "calm", "party", "work", "classic_n", "calm_n", "party_n", "work_n"],
    "ph_": ["unknown", "idle", "preparing", "printing", "paused", "finished", "failed"],
    "l_": ["off", "connecting", "live", "stale", "offline", "auth_failed"],
    "lh_": ["offline"],
    "src_": ["bambu", "ha", "none", "bambu_n", "ha_n", "none_n"],
    "k_": ["light", "select", "number", "switch", "sensor"],
    "e_": [f"{e}{s}" for e in ["light", "mode", "speed", "standby", "reverse", "pstate", "progress", "remaining", "stage"] for s in ["", "_h"]],
    "sig_": ["1", "2", "3", "4"],
    "c_": ["R", "G", "B"],
    "grp_": ["device", "wifi", "source", "printer", "ha", "light"],
    "cf_": [f"{c}_{s}" for c in ["restart", "lighting_reset", "factory_reset"] for s in ["t", "p", "yes", "done"]],
    "": ["never", "after", "hold_0", "for", "hour1", "hours", "nozzle", "bed"],
}


def strip_js(src: str) -> str:
    """Removes whole-line comments and indentation outside template literals. Keeps line breaks."""
    out = []  # Output lines.
    in_tpl = False  # True while inside a multi-line template literal.
    in_cmt = False  # True while inside a multi-line block comment.
    for line in src.split("\n"):
        if in_tpl:
            out.append(line)
        else:
            s = line.strip()  # The line without indentation.
            if in_cmt:
                in_cmt = "*/" not in s
                continue
            if s.startswith("//") or not s:
                continue
            if s.startswith("/*"):
                if "*/" not in s:
                    in_cmt = True
                    continue
                if s.endswith("*/") and s.count("*/") == 1:
                    continue
            out.append(s)
        ticks = len(re.findall(r"(?<!\\)`", line))  # Unescaped backticks on this line.
        if ticks % 2:
            in_tpl = not in_tpl
    return "\n".join(out)


def strip_css(src: str) -> str:
    """Removes comments and needless white space from CSS."""
    src = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    src = re.sub(r"\s+", " ", src)
    return re.sub(r"\s*([{};])\s*", r"\1", src).strip()


def strip_html(src: str) -> str:
    """Removes HTML comments, except build markers, and line breaks between tags."""
    src = re.sub(r"<!--(?!@).*?-->", "", src, flags=re.S)
    src = re.sub(r">\s*\n\s*<", "><", src)
    return re.sub(r"\s*\n\s*", " ", src).strip()


def sprite(text: str) -> tuple[str, int]:
    """Returns the sprite with only the icons that the page uses, and the icon count."""
    src = (UI / "icons.svg").read_text()  # The full icon set.
    symbols = {name: sym for sym, name in re.findall(r'(<symbol id="i-([a-z0-9-]+)".*?</symbol>)', src, re.S)}
    used = set(re.findall(r"#i-([a-z0-9-]+)", text)) | set(re.findall(r"'([a-z0-9-]+)'", text))
    names = sorted(n for n in symbols if n in used)  # Icons that the page references.
    body = "".join(symbols[n] for n in names)
    return f'<svg xmlns="http://www.w3.org/2000/svg" hidden aria-hidden="true">{body}</svg>', len(names)


def first_arg(js: str, start: int) -> str:
    """Returns the first argument text of the call whose opening parenthesis is at start."""
    depth, i, quote = 0, start, ""  # Bracket depth, scan position, and the open quote character.
    while i < len(js):
        c = js[i]
        if quote:
            if c == "\\":
                i += 1
            elif c == quote:
                quote = ""
        elif c in "'\"`":
            quote = c
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
            if depth == 0:
                return js[start + 1:i]
        elif c == "," and depth == 1:
            return js[start + 1:i]
        i += 1
    return ""


def keys_in(expr: str) -> set[str]:
    """Returns the quoted keys in an expression, without comparison operands and prefixes."""
    expr = re.sub(r"[!=]==\s*'\w+'", "", expr)
    return set(re.findall(r"'(\w+)'(?!\s*\+)", expr)) - {k for k in re.findall(r"'(\w+_|_\w+)'", expr)}


def check_keys(html: str, js: str, table: str) -> list[str]:
    """Returns the string keys that the page uses but the English table lacks."""
    en = table[table.index("en: {"): table.index("zh: {")]
    have = set(re.findall(r"^\s*(\w+):", en, re.M))  # Keys in the English table.
    used = set(re.findall(r'data-t[pa]?="(\w+)"', html))  # Keys that the page uses.
    for m in re.finditer(r"\bt\(", js):
        used |= keys_in(first_arg(js, m.end() - 1))
    for m in re.finditer(r"dataset\.ta = ([^;]+);", js):
        used |= keys_in(m.group(1))
    for prefix, items in FAMILIES.items():
        used |= {prefix + i for i in items}
    return sorted(used - have)


def main() -> int:
    """Builds the page and prints its sizes. Returns the exit code."""
    html = (UI / "index.html").read_text()
    css = (UI / "style.css").read_text()
    js_src = {n: (UI / "js" / n).read_text() for n in JS_FILES}  # Source of each JavaScript file.
    js_all = "\n".join(js_src.values())
    missing = check_keys(html, js_all, js_src["i18n.js"])
    if missing:
        print("Missing English strings: " + ", ".join(missing), file=sys.stderr)
        return 1
    icons, count = sprite(html + js_all)
    js = "\n".join(strip_js(js_src[n]) for n in JS_FILES)
    page = strip_html(html)
    page = page.replace("/*@CSS*/", strip_css(css)).replace("<!--@ICONS-->", icons)
    page = page.replace("/*@JS*/", safe_script(js))
    raw = page.encode()
    gz = gzip.compress(raw, compresslevel=9, mtime=0)
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(gz)
    if "--html" in sys.argv:
        pathlib.Path(sys.argv[sys.argv.index("--html") + 1]).write_bytes(raw)
    print(f"{OUT.relative_to(UI.parent.parent)}: raw {len(raw)} bytes, gzip {len(gz)} bytes "
          f"({len(gz) / 1024:.1f} KiB, target {TARGET // 1024} KiB, ceiling {CEILING // 1024} KiB), {count} icons")
    if len(gz) > CEILING:
        print("The page is larger than the ceiling.", file=sys.stderr)
        return 1
    return 0


def safe_script(js: str) -> str:
    """Returns the script text safe for an inline script element."""
    if "</script" in js.lower():
        raise SystemExit("The script contains </script, which would end the inline script element.")
    return js


if __name__ == "__main__":
    sys.exit(main())
