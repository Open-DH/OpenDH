# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""SHA-256 helpers (hashlib only)."""
import hashlib

CHUNK = 1 << 20


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha256_file(path):
    h = hashlib.sha256()
    f = open(path, "rb")
    try:
        while True:
            chunk = f.read(CHUNK)
            if not chunk:
                break
            h.update(chunk)
    finally:
        f.close()
    return h.hexdigest()


def sha256_stream(fobj):
    """Hash a file object to EOF; returns (hexdigest, size)."""
    h = hashlib.sha256()
    n = 0
    while True:
        chunk = fobj.read(CHUNK)
        if not chunk:
            break
        h.update(chunk)
        n += len(chunk)
    return h.hexdigest(), n


def is_hex(s, n):
    if len(s) != n:
        return False
    for c in s:
        if c not in "0123456789abcdef":
            return False
    return True
