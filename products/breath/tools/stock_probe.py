#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recognizes a stock Panda Breath from two bounded read-only HTTP requests.

Purpose: decides whether a device at one host still runs the stock Panda Breath firmware. It prints one fixed
verdict line and never prints a response body, a header, or a page fragment.
Owner: products/breath/tools/.
Contract: contract.md amendment A3, which replaces section 9.2. HTTP only: no WebSocket and no /ws request. A device
is stock when GET /api/info is not a JSON object with a string project, and GET / is HTTP 200 plain HTML of at most
512 KiB that holds all four stock markers. Gzip HTML is stock V1.0.1 or V1.0.2 and is refused.
Usage: stock_probe.py <host>       (host is a name or IPv4 address with an optional port)
Exit status: 0 stock plain HTML, 1 not recognized, 2 /api/info names a project, 3 gzip stock page, 64 usage error.
The script follows no redirect and uses a 5 s /api/info timeout and a 10 s page timeout.
"""
import json
import re
import sys
import urllib.error
import urllib.request

# Largest /api/info body that can hold a project field. A longer body is not parsed.
INFO_BODY_LIMIT = 64 * 1024
# Largest accepted stock root page, from amendment A3.
PAGE_LIMIT = 512 * 1024
# Bounded request timeouts in seconds.
INFO_TIMEOUT_S = 5
PAGE_TIMEOUT_S = 10
# Markers that every stock V1.0.3 or later root page holds.
PAGE_MARKERS = (b"Panda Breath", b"ota_fw", b"warehouse_temper", b"ptc_sensor_status")
# Safe host: a host name or IPv4 address with an optional port.
RE_HOST = re.compile(r"^[A-Za-z0-9][A-Za-z0-9.-]*(:[0-9]{1,5})?$")
# Exit statuses. They are fixed so the install scripts can name the outcome without printing a response.
EXIT_STOCK = 0
EXIT_NOT_STOCK = 1
EXIT_OPEN = 2
EXIT_GZIP = 3
EXIT_USAGE = 64


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    """Refuses every redirect, so a 3xx stays a 3xx and no other host is contacted."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        """Returns None, which makes urllib raise HTTPError for the redirect status."""
        return None


# Opener with redirects and environment proxies disabled, so a local or named host is the only target.
OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}), _NoRedirect)


def fetch(url, timeout, limit):
    """Reads one bounded GET answer and returns (status, headers, body), or None on a transport error."""
    try:
        with OPENER.open(url, timeout=timeout) as response:
            return response.status, response.headers, response.read(limit + 1)
    except urllib.error.HTTPError as error:
        # A redirect or an error status is still an answer. Keep its headers and at most limit + 1 body bytes.
        try:
            body = error.read(limit + 1)
        except Exception:
            body = b""
        return error.code, error.headers, body
    except Exception:
        return None


def info_names_project(host):
    """Returns True when GET /api/info is a JSON object with a string project."""
    answer = fetch("http://%s/api/info" % host, INFO_TIMEOUT_S, INFO_BODY_LIMIT)
    if answer is None or answer[0] != 200:
        return False
    try:
        document = json.loads(answer[2].decode("utf-8"))
    except (ValueError, UnicodeDecodeError):
        return False
    return isinstance(document, dict) and isinstance(document.get("project"), str)


def root_kind(host):
    """Classifies GET / as "plain", "gzip", "oversized", "other", or "none" without returning page content."""
    answer = fetch("http://%s/" % host, PAGE_TIMEOUT_S, PAGE_LIMIT)
    if answer is None:
        return "none"
    status, headers, body = answer
    if status != 200:
        return "other"
    encoding = (headers.get("Content-Encoding") or "").strip().lower()
    content_type = (headers.get("Content-Type") or "").strip().lower()
    if encoding == "gzip" or body.startswith(b"\x1f\x8b"):
        return "gzip"
    if content_type and "html" not in content_type:
        return "other"
    if len(body) > PAGE_LIMIT:
        return "oversized"
    if all(marker in body for marker in PAGE_MARKERS):
        return "plain"
    return "other"


def main():
    """Prints the fixed verdict for the host named on the command line."""
    if len(sys.argv) != 2 or not RE_HOST.fullmatch(sys.argv[1]):
        sys.stderr.write("usage: stock_probe.py <host>\n")
        return EXIT_USAGE
    host = sys.argv[1]
    if info_names_project(host):
        print("NOT-STOCK open-firmware")
        return EXIT_OPEN
    kind = root_kind(host)
    if kind == "gzip":
        print("REFUSE stock-image-gzip")
        return EXIT_GZIP
    if kind == "plain":
        print("STOCK panda_breath plain-html")
        return EXIT_STOCK
    print("NOT-STOCK identity")
    return EXIT_NOT_STOCK


if __name__ == "__main__":
    sys.exit(main())
