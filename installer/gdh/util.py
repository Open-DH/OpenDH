# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Small shared helpers (2.6/3 compatible)."""
import json
import os
import sys
import time

PY3 = sys.version_info[0] >= 3


def to_bytes(s):
    if isinstance(s, bytes):
        return s
    return s.encode("utf-8")


def to_text(b):
    if isinstance(b, bytes) and PY3:
        return b.decode("utf-8")
    return b


def dumps(obj, indent=1):
    return to_bytes(json.dumps(obj, indent=indent, sort_keys=True,
                               separators=(",", ": ")) + "\n")


def loads(data):
    if isinstance(data, bytes) and PY3:
        data = data.decode("utf-8")
    return json.loads(data)


def utcnow():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def stamp():
    return time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())


def out(msg):
    sys.stdout.write(msg + "\n")


def err(msg):
    sys.stderr.write(msg + "\n")


def host_path(root, abspath):
    """Map an absolute target path into the --root tree."""
    return os.path.normpath(root + "/" + abspath.lstrip("/")) if root not in ("", "/") \
        else abspath


def version_tuple(v):
    out_ = []
    for part in str(v).split("."):
        digits = ""
        for c in part:
            if c.isdigit():
                digits += c
            else:
                break
        out_.append(int(digits or 0))
    return tuple(out_)
