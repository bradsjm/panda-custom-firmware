#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Prints the read-only probe report of one Panda Breath as a structured text report.
# It sends one GET /api/probe request and formats the JSON with the python3 standard library. It sends no POST,
# starts no output test, and never contacts the PWR. Fields absent from the document print as null.
# Usage: tools/report.sh [host]      (the host defaults to DEFAULT_HOST in products/breath/product.conf)
#        For example: products/breath/tools/report.sh panda-breath-red.iot
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT, VERSION, and DEFAULT_HOST from products/breath/.
product_load breath || exit 1
[ "$#" -le 1 ] || { echo "Usage: tools/report.sh [host]"; exit 1; }
# Device host name or IPv4 address, with an optional port.
HOST="${1:-$DEFAULT_HOST}"
# Safe host: a host name or IPv4 address with an optional port.
RE_HOST='^[A-Za-z0-9][A-Za-z0-9.-]*(:[0-9]{1,5})?$'
[[ "$HOST" =~ $RE_HOST ]] || { echo "ERROR: '$HOST' is not a host name or IPv4 address"; exit 1; }
# Temporary file that holds the JSON document. The report script writes nothing to the device.
TMP=$(mktemp "${TMPDIR:-/tmp}/panda-breath-probe.XXXXXX")
trap 'rm -f "$TMP"' EXIT
trap 'echo; echo "INTERRUPTED. No device request was repeated."; exit 130' INT
trap 'echo; echo "INTERRUPTED. No device request was repeated."; exit 143' TERM

# One read-only request. A 404, a 503, a timeout, or a transport error stops the script with status 1.
curl -fsS -m 10 "http://$HOST/api/probe" -o "$TMP" || {
    echo "ERROR: http://$HOST/api/probe did not return a report."
    exit 1
}

python3 - "$TMP" <<'PY'
import json
import sys


def fmt(value):
    """Formats one JSON value on a single line, with JSON booleans and null."""
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, (int, float)):
        return json.dumps(value)
    if isinstance(value, list):
        return "[" + ", ".join(fmt(item) for item in value) + "]"
    return str(value)


def emit(section, document, key):
    """Prints one field of an object as section.key: value; a missing object or field prints null."""
    value = document.get(key) if isinstance(document, dict) else None
    print("%s.%s: %s" % (section, key, fmt(value)))


def emit_list(section, items, keys):
    """Prints one numbered block for each object of a list."""
    if not isinstance(items, list):
        return
    for index, item in enumerate(items):
        for key in keys:
            emit("%s[%d]" % (section, index), item, key)


def group(document, key):
    """Returns a child object, or an empty object when it is absent or not an object."""
    value = document.get(key)
    return value if isinstance(value, dict) else {}


path = sys.argv[1]
try:
    with open(path, encoding="utf-8") as handle:
        report = json.load(handle)
except (ValueError, UnicodeDecodeError):
    print("ERROR: the device did not return a JSON probe report.")
    sys.exit(1)
if not isinstance(report, dict) or report.get("schema_version") != 1:
    print("ERROR: the device did not return a schema_version 1 probe report.")
    sys.exit(1)

print("Panda Breath probe report")
for key in ("schema_version", "product", "family", "project", "uptime_ms", "snapshot_seq", "ready", "ota_active"):
    print("%s: %s" % (key, fmt(report.get(key))))

boot = group(report, "boot")
emit("boot", boot, "reset_reason")
emit("boot", boot, "running_slot")
emit("boot", boot, "boot_slot")
emit("boot", boot, "next_update_slot")
emit("boot", boot, "running_ota_state")
emit("boot", boot, "app_rollback_enabled")
emit("boot", boot, "bootloader_rollback")

gpio18 = group(boot, "gpio18")
for key in ("input_enabled_at_entry", "raw_input_bit_at_entry", "input_level_before_output_setup",
            "configured_off_level", "active_level", "active_level_evidence"):
    emit("boot.gpio18", gpio18, key)

bootloader = group(boot, "bootloader")
for key in ("offset", "length", "encoding", "raw_hex", "magic", "chip_id", "min_revision", "max_revision",
            "error"):
    emit("boot.bootloader", bootloader, key)

security = group(boot, "security")
for key in ("secure_boot", "flash_encryption", "dis_download_mode", "security_download_enabled"):
    emit("boot.security", security, key)

otadata = group(boot, "otadata")
emit("boot.otadata", otadata, "error")
emit_list("boot.otadata", otadata.get("entries"),
          ("index", "sequence", "state", "valid", "raw_hex", "error"))

table = group(boot, "partition_table")
for key in ("offset", "length", "matches_expected", "raw_hex", "error"):
    emit("boot.partition_table", table, key)
emit_list("boot.partition_table.entries", table.get("entries"),
          ("label", "type", "subtype", "offset", "size", "encrypted"))

stock_nvs = group(report, "stock_nvs")
for key in ("partition", "namespace", "error", "truncated"):
    emit("stock_nvs", stock_nvs, key)
records = stock_nvs.get("records")
if isinstance(records, list):
    for index, record in enumerate(records):
        section = "stock_nvs.records[%d]" % index
        for key in ("key", "type", "size_bytes", "value_policy", "error"):
            emit(section, record, key)
        # Only the four established 4-byte records carry a hex value. Length-only records never print a value, and
        # the key allowlist keeps a malformed report from printing a credential record by mistake.
        if (isinstance(record, dict) and record.get("value_policy") == "hex"
                and record.get("key") in ("sign", "ntc_bit", "ui_info", "hotspot_ip")):
            emit(section, record, "value_hex")

strap = group(report, "strap")
for key in ("gpio", "pull_up_levels", "pull_down_levels", "classification", "inferred_reference_ohm", "error"):
    emit("strap", strap, key)

emit_list("buttons", report.get("buttons"),
          ("gpio", "level", "active_low", "rising_edges", "falling_edges", "counter_overflow",
           "last_edge_age_ms"))

adc = group(report, "adc")
for key in ("unit", "bit_width", "attenuation_db", "supply_mv_assumed", "sample_period_ms", "conversion_model"):
    emit("adc", adc, key)
channels = adc.get("channels")
if isinstance(channels, list):
    for index, channel in enumerate(channels):
        section = "adc.channels[%d]" % index
        for key in ("channel", "gpio", "role", "role_evidence", "raw", "mv", "calibration", "age_ms", "fault",
                    "resistance_33000_ohm", "resistance_82000_ohm", "temperature_33000_c",
                    "temperature_82000_c", "conservative_temperature_c", "table_range"):
            emit(section, channel, key)

zero = group(report, "zero_cross")
for key in ("gpio", "edge", "raw_edges", "raw_periods", "raw_min_period_us", "raw_max_period_us",
            "raw_mean_period_us", "raw_edge_frequency_hz", "accepted_edges", "rejected_close_edges",
            "accepted_min_period_us", "accepted_max_period_us", "accepted_mean_period_us",
            "accepted_edge_frequency_hz", "mains_frequency_hz_assuming_two_edges", "last_edge_age_ms",
            "counter_overflow"):
    emit("zero_cross", zero, key)

outputs = group(report, "outputs")
for key in ("state", "heater_commanded_on", "blower_commanded_on", "led_gpio", "heater_pulse_consumed",
            "heater_admission_ready", "heater_inhibit_reason", "heater_remaining_ms", "blower_remaining_ms",
            "test_sequence", "last_stop_reason"):
    emit("outputs", outputs, key)
last_test = outputs.get("last_test")
if isinstance(last_test, dict):
    for key in ("kind", "requested_ms", "started_ms", "heater_on_ms", "heater_off_ms", "ended_ms", "outcome",
                "stop_reason", "element_peak_estimate_c"):
        emit("outputs.last_test", last_test, key)

emit_list("errors", report.get("errors"), ("section", "code"))
PY
