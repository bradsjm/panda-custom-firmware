#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes a deterministic corpus of product.conf and CMakeLists.txt files, each with its expected result.

Contract: tools/product.sh accepts a product.conf with exactly one safe DEFAULT_HOST assignment, and a CMakeLists.txt
with exactly one accepted project(<name>) line and one accepted set(PROJECT_VER "<version>") line. Each case below is
built as a member of one input class. The class fixes the expected result, so a valid file carries the host, project,
and version that the builder inserted, and a violation carries ``fail``. Every rejected class below contributes
exactly one case, and every accepted host, project, and version contributes one case, so no class is left untested by
a sampling limit. The generator never parses its own output.
Defect this catches: a change to the shell rules for line order, duplicate lines, separators, comment adjacency, or
accepted characters. The real parser must agree with the class that built each file.
Gap: the classes cover the documented metadata rules only. They do not model CMake evaluation, so a rule that both
CMake and this corpus treat differently is invisible. There is one case per class, which bounds the run, and the
runner keeps a 120 s safety cap.

Usage: gen_corpus.py <output directory>
Each case is <kind>-NNNN.in (the file bytes) and <kind>-NNNN.expect. The expect file holds either `fail` or
`ok|<project>|<version>|<host>`.
"""
import random
import sys
from pathlib import Path

# Lines that may surround an accepted assignment without changing its class.
NOISE = [b"# generated case", b"# second comment", b""]
# Default hosts that the documented rule accepts: a host name or IPv4 address with an optional port.
HOSTS = [b"pandastatus.local", b"10.0.0.5", b"host:8080", b"a", b"fz.local", b"10.0.0.5:8080"]
# Project names and versions that the documented character classes accept.
PROJECTS = [b"fz_fw", b"alpha_fw", b"A_1", b"p2"]
VERSIONS = [b"1.0.0", b"2.1.0-rc+1_x", b"0.1.0", b"9"]
# Lines that are not project or version lines, so a valid CMakeLists.txt may hold them.
CMAKE_NOISE = [
    b"cmake_minimum_required(VERSION 3.16)",
    b"# a project comment",
    b"",
    b"include($ENV{IDF_PATH}/tools/cmake/project.cmake)",
    b'set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")',
]


def join_lf(rng, lines):
    """Joins the lines with LF and adds a final newline for most cases, as a text editor would."""
    data = b"\n".join(lines)
    return data + (b"\n" if rng.random() < 0.8 else b"")


def noisy(rng, lines):
    """Wraps a violating group in comment and blank lines. The violation keeps its class."""
    before = [rng.choice(NOISE) for _ in range(rng.randint(0, 2))]
    after = [rng.choice(NOISE) for _ in range(rng.randint(0, 2))]
    return b"\n".join(before + lines + after) + b"\n"


def conf_valid(rng, host):
    """One accepted product.conf: the chosen host, with comment and blank lines around it."""
    lines = [rng.choice(NOISE) for _ in range(rng.randint(0, 3))]
    lines.insert(rng.randint(0, len(lines)), b"DEFAULT_HOST=" + host)
    lines += [rng.choice(NOISE) for _ in range(rng.randint(0, 2))]
    return join_lf(rng, lines), b"ok|fz_fw|1.0.0|" + host


def conf_violations():
    """Returns one builder per rejected product.conf class. Each builder returns the violating lines."""
    return [
        lambda rng: [b"DEFAULT_HOST=fz.local", b"DEFAULT_HOST=other.local"],
        lambda rng: [b"DEFAULT_HOST=fz.local\nDEFAULT_HOST=fz.local"],
        lambda rng: [b"# only comments", b"", b"# DEFAULT_HOST=fz.local"],
        lambda rng: [b"OTHER=1"],
        lambda rng: [b"DEFAULT_HOST=fz.local", b"OTHER=1"],
        lambda rng: [b"DEFAULT_HOST = x"],
        lambda rng: [b"DEFAULT_HOST= x"],
        lambda rng: [b"default_host=x"],
        lambda rng: [b"export DEFAULT_HOST=x"],
        lambda rng: [b" DEFAULT_HOST=x"],
        lambda rng: [b"=x"],
        lambda rng: [b"[section]"],
        lambda rng: [b"not a setting"],
        lambda rng: [b"DEFAULT_HOST"],
        lambda rng: [b"DEFAULT_HOST="],
        lambda rng: [b"DEFAULT_HOST=-x"],
        lambda rng: [b"DEFAULT_HOST=.x"],
        lambda rng: [b"DEFAULT_HOST=x:"],
        lambda rng: [b"DEFAULT_HOST=x:123456"],
        lambda rng: [b"DEFAULT_HOST=x y"],
        lambda rng: [b'DEFAULT_HOST="x"'],
        lambda rng: [b"DEFAULT_HOST='x'"],
        lambda rng: [b"DEFAULT_HOST=$(id)"],
        lambda rng: [b"DEFAULT_HOST=`id`"],
        lambda rng: [b"DEFAULT_HOST=x;id"],
        lambda rng: [b"DEFAULT_HOST=x#c"],
        lambda rng: [b"DEFAULT_HOST=x "],
        lambda rng: [b"DEFAULT_HOST=x\r"],
        lambda rng: [b"DEFAULT_HOST=h\xc3\xa9"],
        lambda rng: [b"DEFAULT_HOST=a\\b"],
        lambda rng: [b"DEFAULT_HOST=fz.local\n\0"],
        lambda rng: [b"DEFAULT_HOST=fz.local", b"   "],
        lambda rng: [b"DEFAULT_HOST=fz.local", b"\t"],
    ]


def conf_valid_cases(rng):
    """One accepted product.conf per accepted host form, so every accepted value always runs."""
    return [conf_valid(rng, host) for host in HOSTS]


def conf_invalid(rng, builder):
    """One rejected product.conf: the chosen violation wrapped, at random, in comment and blank lines."""
    return noisy(rng, builder(rng)), b"fail"


def cmake_valid(rng, project, version):
    """One accepted CMakeLists.txt: the chosen project and version pair, among harmless lines."""
    required = [b"project(" + project + b")", b'set(PROJECT_VER "' + version + b'")']
    lines = [rng.choice(CMAKE_NOISE) for _ in range(rng.randint(0, 3))]
    for line in required:
        lines.insert(rng.randint(0, len(lines)), line)
    lines += [rng.choice(CMAKE_NOISE) for _ in range(rng.randint(0, 2))]
    return join_lf(rng, lines), b"ok|" + project + b"|" + version + b"|fz.local"


def cmake_valid_cases(rng):
    """One accepted CMakeLists.txt per accepted project name and version, paired round-robin."""
    return [cmake_valid(rng, PROJECTS[i % len(PROJECTS)], VERSIONS[i % len(VERSIONS)])
            for i in range(max(len(PROJECTS), len(VERSIONS)))]


def cmake_violations():
    """Returns one builder per rejected CMakeLists.txt class. Each builder returns the violating lines."""
    good_project = b"project(fz_fw)"
    good_version = b'set(PROJECT_VER "1.0.0")'
    return [
        lambda rng: [good_version],
        lambda rng: [good_project],
        lambda rng: [good_project, good_project, good_version],
        lambda rng: [good_project, good_version, good_version],
        lambda rng: [b"  project(fz_fw)", good_version],
        lambda rng: [b"project (fz_fw)", good_version],
        lambda rng: [b"PROJECT(fz_fw)", good_version],
        lambda rng: [b"Project(fz_fw)", good_version],
        lambda rng: [b"project(fz_fw) # note", good_version],
        lambda rng: [b"project( fz_fw)", good_version],
        lambda rng: [b"project(fz_fw )", good_version],
        lambda rng: [b"project(fz_fw LANGUAGES C)", good_version],
        lambda rng: [b"project(a-b)", good_version],
        lambda rng: [b"project()", good_version],
        lambda rng: [b"# project(fz_fw)", good_version],
        lambda rng: [good_project, b"  set(PROJECT_VER \"1.0.0\")"],
        lambda rng: [good_project, b'SET(PROJECT_VER "1.0.0")'],
        lambda rng: [good_project, b'set( PROJECT_VER "1.0.0")'],
        lambda rng: [good_project, b"set(PROJECT_VER 1.0.0)"],
        lambda rng: [good_project, b'set(PROJECT_VER "")'],
        lambda rng: [good_project, b'set(PROJECT_VER "1 2")'],
        lambda rng: [good_project, b'set(PROJECT_VER "1;2")'],
        lambda rng: [good_project, b'set(PROJECT_VER "$ENV{X}")'],
        lambda rng: [good_project, b'set(PROJECT_VER "a/b")'],
        lambda rng: [good_project, b'set(PROJECT_VER "1.0.0" CACHE STRING "")'],
        lambda rng: [good_project, b"set(PROJECT_VER)"],
        lambda rng: [good_project, b'set(PROJECT_VERSION "1.0.0")'],
        lambda rng: [good_project, b'set(OTHER "1.0.0")'],
        lambda rng: [good_project, b'# set(PROJECT_VER "9.9.9")'],
        lambda rng: [good_project + b"\n\0", good_version],
        lambda rng: [b"", b""],
    ]


def cmake_invalid(rng, builder):
    """One rejected CMakeLists.txt: the chosen violation among harmless lines."""
    lines = [rng.choice(CMAKE_NOISE) for _ in range(rng.randint(0, 2))] + builder(rng)
    lines += [rng.choice(CMAKE_NOISE) for _ in range(rng.randint(0, 2))]
    return b"\n".join(lines) + b"\n", b"fail"


def build(rng, valid_cases, classes, invalid):
    """Returns the accepted cases, then exactly one case for every rejected class."""
    return valid_cases(rng) + [invalid(rng, builder) for builder in classes()]


def main():
    """Writes both corpora and prints the case counts."""
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    rng = random.Random(20261103)
    total = {"ok": 0, "fail": 0}
    corpora = [
        ("conf", build(rng, conf_valid_cases, conf_violations, conf_invalid)),
        ("cmake", build(rng, cmake_valid_cases, cmake_violations, cmake_invalid)),
    ]
    for kind, cases in corpora:
        for i, (data, expect) in enumerate(cases):
            (out / f"{kind}-{i:04d}.in").write_bytes(data)
            (out / f"{kind}-{i:04d}.expect").write_bytes(expect)
            total["fail" if expect == b"fail" else "ok"] += 1
    print(f"cases={sum(total.values())} accepted={total['ok']} rejected={total['fail']}")


if __name__ == "__main__":
    main()
