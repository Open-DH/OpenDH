# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Read-only identity probe over a --root: kernel release, variant, file hashes."""
import os

from . import VERSION
from .sha import sha256_file
from .util import host_path, utcnow

DEFAULT_PATHS = ("/etc/version.txt", "/etc/meego-release", "/etc/rc.local")


def _first_line(path, limit=200):
    try:
        f = open(path, "rb")
        try:
            data = f.read(4096)
        finally:
            f.close()
    except (IOError, OSError):
        return None
    line = data.split(b"\n")[0].strip()[:limit]
    return line.decode("utf-8", "replace") if line else None


def kernel_release(root):
    k = _first_line(host_path(root, "/proc/sys/kernel/osrelease"))
    if k is None and root in ("", "/") and hasattr(os, "uname"):
        k = os.uname()[2]
    return k


def hash_path(root, path):
    p = host_path(root, path)
    if os.path.isfile(p) and os.access(p, os.R_OK):
        try:
            return sha256_file(p)
        except (IOError, OSError):
            return None
    return None


def profile_paths(profiles, extra=()):
    s = set(DEFAULT_PATHS)
    for p in profiles:
        s.update(p["fingerprints"].keys())
    s.update(extra)
    return sorted(s)


def probe(root, paths):
    hashes = {}
    for p in paths:
        hashes[p] = hash_path(root, p)
    return {"schema": 1, "installer": VERSION, "taken": utcnow(),
            "kernel": kernel_release(root),
            "variant": _first_line(host_path(root, "/etc/version.txt")),
            "hashes": hashes}
