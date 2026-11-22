#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Light-document regression proof for the Breath patch series (finding U-7).

Contract: amendment R1. A light product renders the same light state document, and therefore the same Home
Assistant entity values, for the same printer feed before and after a heater-only patch series. This script loads
the mock device of git HEAD (the state before the uncommitted Breath series) and of the working tree, drives both
with one fixed printer feed, and compares the serialized light state and settings documents byte for byte.

Defect: the reviewer found no proof that the shared relay, printer, and settings changes left the light documents
unchanged. Every value that the light Home Assistant entity list reads comes from these two documents, so equal
bytes prove equal entity values.

Why no stronger test exists: the firmware light serializer needs ESP-IDF and a device, so it is not compiled here.
The mock is the executable form of the same documents and is the only light renderer available on the host. The
comparison is a one-time proof against the repository history; it is not a permanent golden file.
"""

import importlib.util
import json
import pathlib
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[3]


def load(path: pathlib.Path, name: str):
    """Loads one devserver.py copy as a module under name."""
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def documents(module, product: str, phase: str) -> tuple:
    """Returns the serialized light state and settings documents for one fixed feed."""
    module.PRODUCT = module.PRODUCTS[product]
    mock = module.Mock(False, phase)
    mock.link = "live"
    mock.cfg["source"] = "bambu"
    state = json.dumps(mock.state(), sort_keys=True, separators=(",", ":"))
    settings = json.dumps(mock.settings(False), sort_keys=True, separators=(",", ":"))
    return state, settings


def main() -> int:
    """Compares the light documents of HEAD and the working tree."""
    # Freeze the clock so uptime and ages do not differ between the two module copies.
    time.monotonic = lambda: 1000.0
    source = subprocess.run(["git", "-C", str(ROOT), "show", "HEAD:ui/devserver.py"], check=True,
                            capture_output=True, text=True).stdout
    with tempfile.TemporaryDirectory() as tmp:
        old_path = pathlib.Path(tmp) / "devserver_head.py"
        old_path.write_text(source)
        old = load(old_path, "devserver_head")
        new = load(ROOT / "ui" / "devserver.py", "devserver_work")
    failed = 0
    for product in ("status", "jetpack"):
        for phase in ("printing", "paused"):
            a_state, a_cfg = documents(old, product, phase)
            b_state, b_cfg = documents(new, product, phase)
            if a_state != b_state:
                failed += 1
                print(f"FAIL {product} {phase}: light state document changed")
            if a_cfg != b_cfg:
                failed += 1
                print(f"FAIL {product} {phase}: light settings document changed")
    print(f"light docs: 8 comparisons, {failed} failed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
