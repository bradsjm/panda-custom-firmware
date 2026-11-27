#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Contract this file protects: contract.md sections 9.2 (as amendment A3 replaces it), 9.3, 9.4, 9.5, and 9.6.
# It serves the stock and open HTTP answers on 127.0.0.1 for the Breath offline tests: the stock page and its
# markers, gzip and oversized pages, a redirect, the open /api/info document, the heater state, and POST /ota.
# Defect that makes it fail: a stock page that holds a credential sentinel and reaches stdout or stderr, a client
# that follows a redirect, posts more than once, or sends a missing header. The fixture records every request and
# header, so the test can detect each one after the client exits.
# Why no stronger existing test covers it: the PWR and Jetpack fixtures speak other protocols (JSON /get_state and
# /ws), and test/tools/run.sh stubs every curl call. No existing fixture serves the Breath HTTP identity, the heater
# state, or the stock /ota response, and no device session is authorized here.
"""Fake stock and open Panda Breath HTTP device for the offline tests in test/tools/test_breath.sh.

It listens on 127.0.0.1 and answers from one scenario. It writes request facts to a state file as KEY=value lines
after every request, so the test can assert what the client did. It uses the standard library only and never
contacts a real device or the network.

Usage: fake_breath_stock.py --scenario <name> --state <state file> [--notify <fifo>] [--project P] [--version V] [--build B]
The ready file <state file>.ready holds the TCP port once the server listens. With --notify, the port is also written
to the FIFO, so the test blocks on a notification instead of polling the ready file.

Scenarios:
  stock-plain        /api/info 302; / is plain HTML with all four markers and the credential sentinels
  stock-gzip         / is gzip HTML
  oversized          / is plain HTML above the 512 KiB limit
  missing-marker     / is plain HTML without ptc_sensor_status
  redirect-root      / is 302 to /login; /login is recorded if a client follows it
  open               /api/info is the open project document
  state-idle         open /api/info and an idle heater before POST /ota; stock after it
  state-busy         open /api/info and a busy heater, as the --busy option selects
  upload-ok          stock before POST /ota; open /api/info with the configured version after it
  upload-wrong-version  as upload-ok, but /api/info reports version 9.9.9
  upload-500         POST /ota answers 500 and does not change the device
  upload-redirect    stock before POST /ota, which answers 302 to /ota-target; /ota-target is recorded
  upload-quiet       POST /ota answers 200 and /api/info stays 302
  upload-hang        POST /ota sleeps before it answers
  restore-quiet      like state-idle, but /api/info stays open after POST /ota
  restore-500        like state-idle, but POST /ota answers 500
  restore-redirect   like state-idle, but POST /ota answers 302 to /ota-target

The --chip option sets the chip of the open /api/info document. The --busy option selects which output of the
state-busy scenario reports a run: heater, blower, or both.
"""
import argparse
import gzip
import json
import signal
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

# Credential sentinels. No test output may contain them.
SENTINEL_WIFI = "SENTINEL-WIFI-PW"
SENTINEL_AP = "SENTINEL-AP-PW"
SENTINEL_CODE = "SENTINEL-ACCESS-CODE"
# Largest accepted stock page, from amendment A3.
PAGE_LIMIT = 512 * 1024
# Default open firmware identity. The test image carries the same build string.
DEFAULT_PROJECT = "panda_breath_open"
DEFAULT_VERSION = "0.1.0"
DEFAULT_BUILD = "Nov 21 2026 10:00:00"
# Request counters, written as KEY=value lines after every request. A lock serializes the worker threads.
STATE = {}
LOCK = threading.Lock()
# Path of the state file, set by serve().
STATE_PATH = ""
# Scenario, project, version, build, and busy output, set by serve().
SCENARIO = ""
BUSY = "both"
PROJECT = DEFAULT_PROJECT
VERSION = DEFAULT_VERSION
BUILD = DEFAULT_BUILD
CHIP = "esp32c3"


def page_text(markers=True):
    """Returns the stock root page with the credential sentinels that a real page can hold."""
    marker_line = "ptc_sensor_status" if markers else "ptc_sensor_missing"
    return (
        "<!DOCTYPE html>\n<html><head><title>Panda Breath</title></head><body>\n"
        "Panda Breath\nota_fw\nwarehouse_temper\n%s\nfw_version V1.0.4\n"
        "wifi_password=%s\nap_password=%s\naccess_code=%s\n</body></html>\n"
        % (marker_line, SENTINEL_WIFI, SENTINEL_AP, SENTINEL_CODE)
    )


def state_document(heater_on=False, blower_on=False):
    """Returns the heater members that the restore gate reads."""
    return {"heater": {"heater_on": heater_on, "blower_on": blower_on}}


def bump(key, amount=1):
    """Adds to one counter under the state lock."""
    with LOCK:
        STATE[key] = STATE.get(key, 0) + amount


def record(key, value):
    """Stores one string fact under the state lock."""
    with LOCK:
        STATE[key] = value


def write_state():
    """Writes the state file atomically as sorted KEY=value lines."""
    with LOCK:
        lines = ["%s=%s" % (key, value) for key, value in sorted(STATE.items())]
    temporary = STATE_PATH + ".tmp"
    Path(temporary).write_text("\n".join(lines) + "\n", encoding="utf-8")
    Path(temporary).replace(STATE_PATH)


def info_document(version):
    """Returns the open firmware /api/info document."""
    return {
        "product": "Panda Breath", "project": PROJECT, "version": version, "build": BUILD, "idf": "v5.5.5",
        "mac": "001122aabbcc", "chip": CHIP, "running": "app1", "safe_mode": False, "inactive": None,
        "features": {"light": False, "power": False},
    }


def is_uploaded():
    """Returns whether a POST /ota already succeeded."""
    with LOCK:
        return STATE.get("uploaded") == "yes"


class Handler(BaseHTTPRequestHandler):
    """Answers the HTTP requests of one scenario and records them."""

    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        """Silences the default per-request log line."""

    def send_body(self, code, body, content_type="text/html; charset=utf-8", extra=None):
        """Publishes the request facts, then sends one complete response with Content-Length and closes the connection."""
        # The facts of this request are on disk before the answer, so a client that has its answer has also been recorded
        # and the test needs no wait to read them.
        write_state()
        if isinstance(body, str):
            body = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for name, value in (extra or []):
            self.send_header(name, value)
        self.send_header("Connection", "close")
        self.end_headers()
        if body:
            self.wfile.write(body)
        self.close_connection = True

    def do_GET(self):
        """Serves one GET and records its path."""
        path = urlsplit(self.path).path
        bump("requests")
        bump("get_requests")
        record("host_header", self.headers.get("Host", ""))
        if path == "/api/info":
            bump("info_gets")
            self.serve_info()
        elif path == "/api/state":
            bump("state_gets")
            self.serve_state()
        elif path == "/":
            bump("root_gets")
            self.serve_root()
        elif path == "/login":
            bump("login_gets")
            self.send_body(200, "login page")
        elif path == "/ota-target":
            bump("redirect_gets")
            self.send_body(200, "upload target", "text/plain")
        else:
            bump("other_gets")
            self.send_body(404, "not found", "text/plain")

    def serve_info(self):
        """Serves /api/info for the scenario and the upload state."""
        open_now = SCENARIO == "open"
        if SCENARIO in ("state-idle", "state-busy", "restore-quiet", "restore-500", "restore-redirect"):
            open_now = SCENARIO == "restore-quiet" or not is_uploaded()
        if SCENARIO in ("upload-ok", "upload-wrong-version"):
            open_now = is_uploaded()
        if open_now:
            version = "9.9.9" if (SCENARIO == "upload-wrong-version" and is_uploaded()) else VERSION
            self.send_body(200, json.dumps(info_document(version)), "application/json")
        else:
            self.send_body(302, "", extra=[("Location", "/")])

    def serve_root(self):
        """Serves the stock root page, gzip, oversized, a redirect, or a page without one marker."""
        if SCENARIO == "redirect-root":
            self.send_body(302, "", extra=[("Location", "/login")])
        elif SCENARIO == "stock-gzip":
            body = gzip.compress(page_text().encode("utf-8"))
            self.send_body(200, body, extra=[("Content-Encoding", "gzip")])
        elif SCENARIO == "oversized":
            self.send_body(200, page_text() + "x" * (PAGE_LIMIT + 64))
        elif SCENARIO == "missing-marker":
            self.send_body(200, page_text(markers=False))
        else:
            self.send_body(200, page_text())

    def serve_state(self):
        """Serves /api/state for the scenario."""
        if SCENARIO in ("state-idle", "restore-quiet", "restore-500", "restore-redirect"):
            self.send_body(200, json.dumps(state_document()), "application/json")
        elif SCENARIO == "state-busy":
            self.send_body(200, json.dumps(state_document(BUSY in ("heater", "both"), BUSY in ("blower", "both"))),
                           "application/json")
        else:
            self.send_body(404, "not found", "text/plain")

    def do_POST(self):
        """Serves one POST /ota and records the headers and the body size."""
        path = urlsplit(self.path).path
        length = int(self.headers.get("Content-Length", "0") or "0")
        body = self.rfile.read(min(length, 4 * 1024 * 1024)) if length else b""
        bump("requests")
        bump("post_requests")
        record("post_path", path)
        record("ota_type", self.headers.get("OTA-Type", ""))
        record("content_type", self.headers.get("Content-Type", ""))
        record("upload_bytes", str(len(body)))
        if path != "/ota":
            self.send_body(404, "not found", "text/plain")
            return
        bump("ota_posts")
        if SCENARIO == "upload-hang":
            time.sleep(60)
            self.send_body(500, "upload rejected", "text/plain")
        elif SCENARIO in ("upload-500", "restore-500"):
            self.send_body(500, "upload rejected", "text/plain")
        elif SCENARIO in ("upload-redirect", "restore-redirect"):
            record("uploaded", "yes")
            self.send_body(302, "", "text/plain", extra=[("Location", "/ota-target")])
        else:
            record("uploaded", "yes")
            self.send_body(200, "ota accepted", "text/plain")


def serve(args):
    """Starts the loopback server and runs until the process is stopped."""
    global STATE_PATH, SCENARIO, PROJECT, VERSION, BUILD, CHIP, BUSY
    SCENARIO = args.scenario
    PROJECT = args.project
    VERSION = args.version
    BUILD = args.build
    CHIP = args.chip
    BUSY = args.busy
    STATE_PATH = args.state
    STATE.update({"scenario": SCENARIO, "uploaded": "no", "post_path": "", "ota_type": "",
                  "content_type": "", "upload_bytes": "0", "host_header": ""})
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    port = server.server_address[1]
    ready = Path(STATE_PATH + ".ready")
    temporary = Path(str(ready) + ".tmp")
    temporary.write_text("%d\n" % port, encoding="ascii")
    temporary.replace(ready)
    if args.notify:
        # Blocks until the test opens the FIFO for reading, so the server is listening before the test connects.
        with open(args.notify, "w", encoding="ascii") as fifo:
            fifo.write("%d\n" % port)
    write_state()
    server.serve_forever()
    return 0


def main(argv):
    """Parses the arguments and runs the fixture."""
    parser = argparse.ArgumentParser(description="Fake stock and open Panda Breath device for offline tests.")
    parser.add_argument("--scenario", required=True, choices=(
        "stock-plain", "stock-gzip", "oversized", "missing-marker", "redirect-root", "open", "state-idle",
        "state-busy", "upload-ok", "upload-wrong-version", "upload-500", "upload-redirect", "upload-quiet",
        "upload-hang", "restore-quiet", "restore-500", "restore-redirect"))
    parser.add_argument("--state", required=True)
    parser.add_argument("--notify")
    parser.add_argument("--project", default=DEFAULT_PROJECT)
    parser.add_argument("--version", default=DEFAULT_VERSION)
    parser.add_argument("--build", default=DEFAULT_BUILD)
    parser.add_argument("--chip", default="esp32c3")
    parser.add_argument("--busy", default="both", choices=("both", "heater", "blower"))
    args = parser.parse_args(argv)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    return serve(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
