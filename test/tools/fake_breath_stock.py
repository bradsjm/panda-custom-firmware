#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Contract this file protects: contract.md sections 9.2 (as amendment A3 replaces it), 9.3, 9.4, 9.5, and 9.6.
# It serves the stock and open HTTP answers on 127.0.0.1 for the Breath offline tests: the stock page and its
# markers, gzip and oversized pages, a redirect, the open /api/info document, the probe report, and POST /ota.
# Defect that makes it fail: a stock page or probe report that holds a credential sentinel and reaches stdout or
# stderr, a client that follows a redirect, posts more than once, or sends a missing header. The fixture records
# every request and header, so the test can detect each one after the client exits.
# Why no stronger existing test covers it: the PWR and Jetpack fixtures speak other protocols (JSON /get_state and
# /ws), and test/tools/run.sh stubs every curl call. No existing fixture serves the Breath HTTP identity, the
# probe report, or the stock /ota response, and no device session is authorized here.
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
  probe-ok           /api/probe is a valid report with credential sentinels in ignored fields
  probe-busy         /api/probe reports an active heater pulse
  probe-bad-layout   /api/probe reports a partition table that does not match
  probe-error        /api/probe answers 503
  probe-bad-json     /api/probe answers text that is not JSON
  upload-ok          stock before POST /ota; open /api/info with the configured version after it
  upload-wrong-version  as upload-ok, but /api/info reports version 9.9.9
  upload-500         POST /ota answers 500 and does not change the device
  upload-quiet       POST /ota answers 200 and /api/info stays 302
  upload-hang        POST /ota sleeps before it answers
  restore-ok         open /api/info and a valid probe report before POST /ota; stock after it
  restore-quiet      like restore-ok, but /api/info stays open after POST /ota
  restore-500        like restore-ok, but POST /ota answers 500
For the restore scenarios, --probe ok|bad-layout|busy|missing selects the probe report and --chip sets the chip.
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
# Scenario, project, version, and build, set by serve().
SCENARIO = ""
PROJECT = DEFAULT_PROJECT
VERSION = DEFAULT_VERSION
BUILD = DEFAULT_BUILD
CHIP = "esp32c3"
PROBE_MODE = "ok"


def page_text(markers=True):
    """Returns the stock root page with the credential sentinels that a real page can hold."""
    marker_line = "ptc_sensor_status" if markers else "ptc_sensor_missing"
    return (
        "<!DOCTYPE html>\n<html><head><title>Panda Breath</title></head><body>\n"
        "Panda Breath\nota_fw\nwarehouse_temper\n%s\nfw_version V1.0.4\n"
        "wifi_password=%s\nap_password=%s\n</body></html>\n" % (marker_line, SENTINEL_WIFI, SENTINEL_AP)
    )


def probe_document(kind="ok"):
    """Returns a probe report. Sentinels sit in ignored places: an unknown member and a length-only record."""
    document = {
        "schema_version": 1,
        "product": "Panda Breath",
        "family": "heater",
        "project": PROJECT,
        "uptime_ms": 123456,
        "snapshot_seq": 7,
        "ready": True,
        "ota_active": False,
        "boot": {
            "reset_reason": "power_on",
            "gpio18": {
                "input_enabled_at_entry": False,
                "raw_input_bit_at_entry": 0,
                "input_level_before_output_setup": 0,
                "configured_off_level": 0,
                "active_level": 1,
                "active_level_evidence": "inferred",
            },
            "bootloader": {
                "offset": 0, "length": 24, "raw_hex": "e9000000", "encoding": "plain", "magic": 233,
                "chip_id": 5, "min_revision": 3, "max_revision": 199, "error": None,
            },
            "security": {
                "secure_boot": False, "flash_encryption": False, "dis_download_mode": False,
                "security_download_enabled": False,
            },
            "running_slot": "app0",
            "boot_slot": "app0",
            "next_update_slot": "app1",
            "running_ota_state": "valid",
            "app_rollback_enabled": False,
            "bootloader_rollback": "unknown",
            "otadata": {
                "error": None,
                "entries": [{
                    "index": 0, "raw_hex": "01000000", "sequence": 1, "state": 2, "valid": True, "error": None,
                }],
            },
            "partition_table": {
                "offset": 32768, "length": 4096, "raw_hex": "aa50", "matches_expected": True, "error": None,
                "entries": [
                    {"label": "nvs", "type": 1, "subtype": 2, "offset": 36864, "size": 20480, "encrypted": False},
                    {"label": "app0", "type": 0, "subtype": 16, "offset": 65536, "size": 1966080,
                     "encrypted": False},
                    {"label": "app1", "type": 0, "subtype": 17, "offset": 2031616, "size": 1966080,
                     "encrypted": False},
                ],
            },
        },
        "stock_nvs": {
            "partition": "nvs", "namespace": "app_nvs", "error": None, "truncated": False,
            "records": [
                {
                    "key": "wifi_info", "type": "blob", "size_bytes": 228,
                    "value_hex": SENTINEL_CODE, "value_policy": "length_only", "error": None,
                },
                # A malformed record that claims a hex policy for a credential key. The report key allowlist must
                # still hide the value.
                {
                    "key": "wifi_info", "type": "blob", "size_bytes": 228,
                    "value_hex": SENTINEL_CODE, "value_policy": "hex", "error": None,
                },
            ],
        },
        "strap": {
            "gpio": 19, "pull_up_levels": [1, 1, 1], "pull_down_levels": [0, 0, 0],
            "classification": "high", "inferred_reference_ohm": 33000, "error": None,
        },
        "buttons": [
            {"gpio": 2, "level": 1, "active_low": True, "rising_edges": 0, "falling_edges": 0,
             "counter_overflow": False, "last_edge_age_ms": None},
            {"gpio": 8, "level": 1, "active_low": True, "rising_edges": 0, "falling_edges": 0,
             "counter_overflow": False, "last_edge_age_ms": None},
            {"gpio": 9, "level": 1, "active_low": True, "rising_edges": 0, "falling_edges": 0,
             "counter_overflow": False, "last_edge_age_ms": None},
            {"gpio": 10, "level": 1, "active_low": True, "rising_edges": 0, "falling_edges": 0,
             "counter_overflow": False, "last_edge_age_ms": None},
        ],
        "adc": {
            "unit": 1, "bit_width": 12, "attenuation_db": 12, "supply_mv_assumed": 3300,
            "sample_period_ms": 20, "conversion_model": "dragonbreath_table_estimate",
            "channels": [
                {"channel": 0, "gpio": 0, "role": "chamber", "role_evidence": "inferred", "raw": 2048,
                 "mv": 1650, "calibration": "curve_fitting", "age_ms": 10, "fault": "none",
                 "resistance_33000_ohm": 33.0, "resistance_82000_ohm": 82.0, "temperature_33000_c": 25.5,
                 "temperature_82000_c": 21.0, "conservative_temperature_c": 25.5, "table_range": "within"},
                {"channel": 1, "gpio": 1, "role": "element", "role_evidence": "inferred", "raw": 2100,
                 "mv": 1690, "calibration": "curve_fitting", "age_ms": 10, "fault": "none",
                 "resistance_33000_ohm": 34.0, "resistance_82000_ohm": 84.0, "temperature_33000_c": 25.0,
                 "temperature_82000_c": 20.5, "conservative_temperature_c": 25.0, "table_range": "within"},
            ],
        },
        "zero_cross": {
            "gpio": 7, "edge": "rising", "raw_edges": 100, "raw_periods": 99,
            "raw_min_period_us": 8000, "raw_max_period_us": 12000, "raw_mean_period_us": 10000.0,
            "raw_edge_frequency_hz": 100.0, "accepted_edges": 99, "rejected_close_edges": 1,
            "accepted_min_period_us": 9000, "accepted_max_period_us": 11000,
            "accepted_mean_period_us": 10000.0, "accepted_edge_frequency_hz": 100.0,
            "mains_frequency_hz_assuming_two_edges": 50.0, "last_edge_age_ms": 5, "counter_overflow": False,
        },
        "outputs": {
            "state": "idle", "heater_commanded_on": False, "blower_commanded_on": False, "led_gpio": None,
            "heater_pulse_consumed": False, "heater_admission_ready": True, "heater_inhibit_reason": None,
            "heater_remaining_ms": 0, "blower_remaining_ms": 0, "test_sequence": 0, "last_stop_reason": None,
            "last_test": None,
        },
        "errors": [],
        # An unknown member, to prove that the report tool prints only the documented fields.
        "wifi_password": SENTINEL_WIFI,
    }
    if kind == "busy":
        document["outputs"].update({
            "state": "heater_pulse", "heater_commanded_on": True, "blower_commanded_on": True,
            "heater_remaining_ms": 900,
        })
    if kind == "bad-layout":
        table = document["boot"]["partition_table"]
        table["matches_expected"] = False
        table["entries"] = []
    return document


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
        "features": {"light": False, "power": False, "probe": True},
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
        """Sends one complete response with Content-Length and closes the connection."""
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
        elif path == "/api/probe":
            bump("probe_gets")
            self.serve_probe()
        elif path == "/":
            bump("root_gets")
            self.serve_root()
        elif path == "/login":
            bump("login_gets")
            self.send_body(200, "login page")
        else:
            bump("other_gets")
            self.send_body(404, "not found", "text/plain")
        write_state()

    def serve_info(self):
        """Serves /api/info for the scenario and the upload state."""
        open_now = SCENARIO == "open"
        if SCENARIO in ("restore-ok", "restore-quiet", "restore-500"):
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

    def serve_probe(self):
        """Serves /api/probe for the scenario."""
        if SCENARIO == "probe-error":
            self.send_body(503, "probe unavailable", "text/plain")
        elif SCENARIO == "probe-bad-json":
            self.send_body(200, "not json " + SENTINEL_WIFI, "text/plain")
        elif SCENARIO in ("probe-ok", "probe-busy", "probe-bad-layout"):
            kind = {"probe-ok": "ok", "probe-busy": "busy", "probe-bad-layout": "bad-layout"}[SCENARIO]
            self.send_body(200, json.dumps(probe_document(kind)), "application/json")
        elif SCENARIO in ("restore-ok", "restore-quiet", "restore-500"):
            if PROBE_MODE == "missing":
                self.send_body(404, "not found", "text/plain")
            else:
                self.send_body(200, json.dumps(probe_document(PROBE_MODE)), "application/json")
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
            write_state()
            return
        bump("ota_posts")
        if SCENARIO == "upload-hang":
            time.sleep(60)
            self.send_body(500, "upload rejected", "text/plain")
        elif SCENARIO in ("upload-500", "restore-500"):
            self.send_body(500, "upload rejected", "text/plain")
        else:
            record("uploaded", "yes")
            self.send_body(200, "ota accepted", "text/plain")
        write_state()


def serve(args):
    """Starts the loopback server and runs until the process is stopped."""
    global STATE_PATH, SCENARIO, PROJECT, VERSION, BUILD, CHIP, PROBE_MODE
    SCENARIO = args.scenario
    PROJECT = args.project
    VERSION = args.version
    BUILD = args.build
    CHIP = args.chip
    PROBE_MODE = args.probe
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
        "stock-plain", "stock-gzip", "oversized", "missing-marker", "redirect-root", "open", "probe-ok",
        "probe-busy", "probe-bad-layout", "probe-error", "probe-bad-json", "upload-ok", "upload-wrong-version",
        "upload-500", "upload-quiet", "upload-hang", "restore-ok", "restore-quiet", "restore-500"))
    parser.add_argument("--state", required=True)
    parser.add_argument("--notify")
    parser.add_argument("--project", default=DEFAULT_PROJECT)
    parser.add_argument("--version", default=DEFAULT_VERSION)
    parser.add_argument("--build", default=DEFAULT_BUILD)
    parser.add_argument("--chip", default="esp32c3")
    parser.add_argument("--probe", default="ok", choices=("ok", "bad-layout", "busy", "missing"))
    args = parser.parse_args(argv)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    return serve(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
