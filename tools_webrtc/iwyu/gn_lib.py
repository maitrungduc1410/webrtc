#!/usr/bin/env vpython3

# Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
#
# Use of this source code is governed by a BSD-style license
# that can be found in the LICENSE file in the root of the source
# tree. An additional intellectual property rights grant can be found
# in the file PATENTS.  All contributing project authors may
# be found in the AUTHORS file in the root of the source tree.
"""Helpers for querying and editing GN build files."""

from __future__ import annotations

import os
import pathlib
import re
import subprocess
import sys

_SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
_SRC_DIR = os.path.abspath(os.path.join(_SCRIPT_DIR, os.pardir, os.pardir))
sys.path.append(os.path.join(_SRC_DIR, "build"))
import find_depot_tools

_GN_BINARY_PATH = os.path.join(find_depot_tools.DEPOT_TOOLS_PATH, "gn.py")

_INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"')
_REMOVED_INCLUDE_RE = re.compile(r'^-\s*#\s*include\s+"([^"]+)"')


# Check that the file is part of a build target on this platform.
def is_built(filename, work_dir) -> bool:
    gn_cmd = (_GN_BINARY_PATH, "refs", "-C", work_dir, filename)
    gn_result = subprocess.run(gn_cmd,
                               capture_output=True,
                               text=True,
                               check=False)
    return gn_result.returncode == 0


def _gn_list(work_dir, command: str, *args: str) -> list[str]:
    gn_cmd = (_GN_BINARY_PATH, command, str(work_dir)) + args
    out = subprocess.run(gn_cmd, capture_output=True, text=True,
                         check=False).stdout
    return [line.strip() for line in out.splitlines() if line.strip()]


def _target_files(work_dir, label: str) -> set[str]:
    files = _gn_list(work_dir, "desc", label, "sources")
    files += [
        f for f in _gn_list(work_dir, "desc", label, "public") if f != "*"
    ]
    return {f[2:] for f in files if f.startswith("//")}


def _included_headers(path: str) -> set[str]:
    try:
        with open(path, encoding="utf-8") as file:
            return {m.group(1) for m in map(_INCLUDE_RE.match, file) if m}
    except OSError:
        return set()


def removed_includes(revision: str,
                     files: list[pathlib.Path]) -> dict[str, set[str]]:
    base = subprocess.run(["git", "merge-base", revision, "HEAD"],
                          capture_output=True,
                          text=True,
                          check=False).stdout.strip()
    result = subprocess.run(["git", "diff", "-U0", base or revision, "--"] +
                            [str(f) for f in files],
                            capture_output=True,
                            text=True,
                            check=False)
    removed = {}
    current = None
    for line in result.stdout.splitlines():
        if line.startswith("+++ "):
            current = line[len("+++ b/"):] if line != "+++ /dev/null" else None
            continue
        match = _REMOVED_INCLUDE_RE.match(line)
        if current and match:
            removed.setdefault(current, set()).add(match.group(1))
    return removed


# Removes deps that only existed for includes removed since `revision`.
# `gn check` reports missing deps but never unused ones.
def prune_unused_deps(revision: str, files: list[pathlib.Path],
                      work_dir) -> None:
    pruned = set()
    for edited, headers in removed_includes(revision, files).items():
        for target in _gn_list(work_dir, "refs", "//" + edited):
            target_headers = set()
            for path in _target_files(work_dir, target):
                target_headers |= _included_headers(path)
            deps = set(_gn_list(work_dir, "desc", target, "deps"))
            for header in headers:
                for dep in _gn_list(work_dir, "refs", "//" + header):
                    if (dep not in deps or (target, dep) in pruned
                            or target_headers & _target_files(work_dir, dep)):
                        continue
                    edit = subprocess.run((_GN_BINARY_PATH, "edit",
                                           "remove deps " + dep, target),
                                          capture_output=True,
                                          text=True,
                                          check=False)
                    output = (edit.stdout + edit.stderr).strip()
                    if edit.returncode != 0 or "WARNING" in output:
                        print(f"Not removing {dep} from {target}:\n{output}")
                        continue
                    pruned.add((target, dep))
                    print(f"Removed unused {dep} from {target}.")
