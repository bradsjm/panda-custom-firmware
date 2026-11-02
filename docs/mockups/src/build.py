#!/usr/bin/env python3
"""Assemble the self-contained mockup design/mockups/panda-status.html.

Usage: python3 build.py [path-to-lucide-static/icons]
src/panda-status.html holds the markers <!--@ICONS--> and /*@SHARED*/.
Only icons that the file references as #i-<name> go into its sprite.
Icons: Lucide (ISC license), https://lucide.dev.
"""
import gzip
import pathlib
import re
import sys

SRC = pathlib.Path(__file__).resolve().parent
OUT = SRC.parent
ICONS = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/tmp/lucide/package/icons")
shared = (SRC / "shared.js").read_text()


def symbol(name: str) -> str:
    svg = (ICONS / f"{name}.svg").read_text()
    body = re.search(r"<svg[^>]*>(.*)</svg>", svg, re.S).group(1)
    body = re.sub(r"\s*\n\s*", "", body).replace(" />", "/>")
    return f'<symbol id="i-{name}" viewBox="0 0 24 24">{body}</symbol>'


for src in [SRC / "panda-status.html"]:
    html = src.read_text()
    found = re.findall(r"#i-([a-z0-9-]+)", html + shared) + re.findall(r"\bic\('([a-z0-9-]+)'", html)
    for extra in re.findall(r"/\* icons: ([a-z0-9 -]+) \*/", html):
        found += extra.split()
    names = sorted(set(found))
    sprite = (
        '<svg xmlns="http://www.w3.org/2000/svg" hidden aria-hidden="true">'
        + "".join(symbol(n) for n in names)
        + "</svg><!-- Icons: Lucide, ISC license -->"
    )
    html = html.replace("<!--@ICONS-->", sprite).replace("/*@SHARED*/", shared)
    out = OUT / src.name
    out.write_text(html)
    raw = len(html.encode())
    gz = len(gzip.compress(html.encode(), 9))
    print(f"{out.name}: {raw} bytes, gzip {gz} bytes, {len(names)} icons")
