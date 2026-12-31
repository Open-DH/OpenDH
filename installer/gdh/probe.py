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


# Factory programs that a root step may stand in front of with a bind mount (the
# lab HOME wheel option), and where that step keeps a bind of the factory file.
STOCK_BINDS = {"/app/bin/AppHomeMenu": "/tmp/opendh-boot/stock/AppHomeMenu"}


def _factory_file(root, path):
    """The file to identify the firmware by. Normally `path`. When root has mounted
    something over it and kept a second root mount of the factory file, that one:
    only root can make either mount, so this reads the factory bytes themselves."""
    stock = STOCK_BINDS.get(path)
    if not stock:
        return path
    try:
        with open(host_path(root, "/proc/mounts"), "rb") as f:
            mounted = [line.split()[1] for line in f if len(line.split()) > 1]
    except (IOError, OSError):
        return path
    # /proc/mounts names the resolved path, and /tmp on the unit is a symlink.
    top = os.path.realpath(root)
    real = os.path.realpath(host_path(root, stock))
    if top != "/" and real.startswith(top + "/"):
        real = real[len(top):]
    if path.encode("ascii") in mounted and real.encode("utf-8") in mounted:
        return stock
    return path


def hash_path(root, path):
    p = host_path(root, _factory_file(root, path))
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
