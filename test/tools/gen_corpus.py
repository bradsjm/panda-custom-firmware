#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes a deterministic corpus of product.conf and CMakeLists.txt files, each with its expected result.

The corpus complements the named cases in test/tools/run.sh. A named example fixes one line and one context. It cannot
span the combinations of line order, line count, separator, and neighbouring line that a real product file mixes.
The corpus covers those boundaries as bytes, not as CMake evaluation. It proves agreement with the model below, which
restates the rules in tools/product.sh. It does not prove CMake semantics, because a wrong rule that both
implementations share stays invisible.

Usage: gen_corpus.py <output directory>
Each case is <kind>-NNNN.in (the file bytes) and <kind>-NNNN.expect. The expect file holds either `fail` or
`ok|<project>|<version>|<host>`. The expected results come from the reference model below, which restates the rules
in tools/product.sh with Python regular expressions. It shares no code with the shell parser.
"""
import random
import re
import sys
from pathlib import Path

# Fixed valid sibling file for each kind, so that one file at a time is under test.
BASE_CONF = b"DEFAULT_HOST=fz.local\n"
BASE_CMAKE = b'cmake_minimum_required(VERSION 3.16)\nset(PROJECT_VER "1.0.0")\nproject(fz_fw)\n'

HOST_RE = re.compile(rb"[A-Za-z0-9][A-Za-z0-9.-]*(:[0-9]{1,5})?")
CONF_LINE_RE = re.compile(rb"([A-Z][A-Z0-9_]*)=(.*)", re.DOTALL)
PROJECT_ANY_RE = re.compile(rb"\s*project\s*\(", re.IGNORECASE)
PROJECT_RE = re.compile(rb"project\(([A-Za-z0-9_]+)\)\s*")
VERSION_ANY_RE = re.compile(rb"\s*(?i:set)\s*\(\s*PROJECT_VER(\s|\)|$)")
VERSION_RE = re.compile(rb'set\(PROJECT_VER "([A-Za-z0-9._+-]+)"\)\s*')


def split_lines(data):
    """Splits file bytes the way `read -r` sees them: a final line without a newline still counts."""
    lines = data.split(b"\n")
    if lines and lines[-1] == b"":
        lines.pop()
    return lines


def model_conf(data):
    """Returns the host for an accepted product.conf, or None for a rejected one."""
    if b"\0" in data:
        return None
    hosts = []
    for line in split_lines(data):
        if line == b"" or line.startswith(b"#"):
            continue
        m = CONF_LINE_RE.fullmatch(line)
        if not m or m.group(1) != b"DEFAULT_HOST":
            return None
        hosts.append(m.group(2))
    if len(hosts) != 1 or not HOST_RE.fullmatch(hosts[0]):
        return None
    return hosts[0]


def model_cmake(data):
    """Returns (project, version) for an accepted CMakeLists.txt, or None for a rejected one."""
    if b"\0" in data:
        return None
    projects, versions = [], []
    for line in split_lines(data):
        if PROJECT_ANY_RE.match(line):
            m = PROJECT_RE.fullmatch(line)
            projects.append(m.group(1) if m else None)
        elif VERSION_ANY_RE.match(line):
            m = VERSION_RE.fullmatch(line)
            versions.append(m.group(1) if m else None)
    if len(projects) != 1 or projects[0] is None or len(versions) != 1 or versions[0] is None:
        return None
    return projects[0], versions[0]


CONF_POOL = [
    b"DEFAULT_HOST=pandastatus.local", b"DEFAULT_HOST=10.0.0.5", b"DEFAULT_HOST=host:8080", b"DEFAULT_HOST=a",
    b"DEFAULT_HOST=", b"DEFAULT_HOST = x", b"DEFAULT_HOST= x", b"DEFAULT_HOST=x y", b'DEFAULT_HOST="x"',
    b"DEFAULT_HOST='x'", b"DEFAULT_HOST=$(id)", b"DEFAULT_HOST=`id`", b"DEFAULT_HOST=x;id", b"DEFAULT_HOST=-x",
    b"DEFAULT_HOST=.x", b"DEFAULT_HOST=x:", b"DEFAULT_HOST=x:123456", b"DEFAULT_HOST=x\r", b"DEFAULT_HOST=h\xc3\xa9",
    b"DEFAULT_HOST=a\\b", b"DEFAULT_HOST=x#c", b"DEFAULT_HOST=x ", b"default_host=x", b"DEFAULT_HOST", b"OTHER=1",
    b"export DEFAULT_HOST=x", b" DEFAULT_HOST=x", b"=x", b"[section]", b"# comment", b"#DEFAULT_HOST=ignored",
    b"", b"   ", b"\t", b"DEFAULT_HOST=same.local", b"DEFAULT_HOST=same.local",
]

CMAKE_POOL = [
    b"project(fz_fw)", b"project(fz_fw) ", b"project(fz_fw)\r", b"project( fz_fw)", b"project(fz_fw )",
    b"project(fz_fw LANGUAGES C)", b"PROJECT(fz_fw)", b"Project(fz_fw)", b"project (fz_fw)", b"project(a-b)",
    b"project()", b"  project(fz_fw)", b"# project(fz_fw)", b"project(other_fw)", b"project(fz_fw) # note",
    b'set(PROJECT_VER "1.0.0")', b'set(PROJECT_VER "1.0.0")\r', b'set(PROJECT_VER "2.1.0-rc+1_x")',
    b"set(PROJECT_VER 1.0.0)", b'set(PROJECT_VER "")', b'set(PROJECT_VER "1 2")', b'set(PROJECT_VER "1;2")',
    b'set(PROJECT_VER "$ENV{X}")', b'set(PROJECT_VER "a/b")', b'# set(PROJECT_VER "9.9.9")',
    b'set(PROJECT_VER_X "9.9.9")', b'set( PROJECT_VER "1.0.0")', b'  set(PROJECT_VER "1.0.0")',
    b'SET(PROJECT_VER "1.0.0")', b'set(PROJECT_VER "1.0.0" CACHE STRING "")', b"set(PROJECT_VER)",
    b'set(PROJECT_VERSION "1.0.0")', b'set(OTHER "1.0.0")',
    b"cmake_minimum_required(VERSION 3.16)", b'set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")',
    b"include($ENV{IDF_PATH}/tools/cmake/project.cmake)", b"", b"   ",
]


def join(rng, lines):
    """Joins lines with LF or CRLF, with or without a final newline."""
    sep = rng.choice([b"\n", b"\n", b"\r\n"])
    data = sep.join(lines)
    return data + (sep if rng.random() < 0.8 else b"")


def build_cases(rng, pool, required, extra_nul):
    """Returns the case bytes: single lines, adjacency pairs, and random mixes of one to five lines.

    A single line pins one boundary. An adjacency pair pins the order and a blank or commented neighbour. A random mix
    pins the line count, the duplicates, and the separator. The named cases in run.sh cannot combine these dimensions.
    """
    cases = [b"", b"\n"]
    for line in pool:
        cases.append(line)
        cases.append(line + b"\n")
    for line in pool:
        for req in required:
            cases.append(req + b"\n" + line + b"\n")
            cases.append(line + b"\n" + req + b"\n")
    for _ in range(400):
        n = rng.randint(1, 5)
        lines = [rng.choice(pool) for _ in range(n)]
        if rng.random() < 0.7:
            for req in required:
                lines.insert(rng.randint(0, len(lines)), req)
        cases.append(join(rng, lines))
    cases.append(extra_nul)
    return cases


def main():
    """Writes both corpora and prints the case counts."""
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    rng = random.Random(20261103)
    total = {"ok": 0, "fail": 0}
    corpora = [
        ("conf", build_cases(rng, CONF_POOL, [b"DEFAULT_HOST=fz.local"], b"DEFAULT_HOST=fz.local\n\0\n")),
        ("cmake", build_cases(rng, CMAKE_POOL, [b"project(fz_fw)", b'set(PROJECT_VER "1.0.0")'],
                              BASE_CMAKE + b"\0")),
    ]
    for kind, cases in corpora:
        for i, data in enumerate(cases):
            if kind == "conf":
                host = model_conf(data)
                expect = b"fail" if host is None else b"ok|fz_fw|1.0.0|" + host
            else:
                res = model_cmake(data)
                expect = b"fail" if res is None else b"ok|" + res[0] + b"|" + res[1] + b"|fz.local"
            (out / f"{kind}-{i:04d}.in").write_bytes(data)
            (out / f"{kind}-{i:04d}.expect").write_bytes(expect)
            total["fail" if expect == b"fail" else "ok"] += 1
    print(f"cases={sum(total.values())} accepted={total['ok']} rejected={total['fail']}")


if __name__ == "__main__":
    main()
