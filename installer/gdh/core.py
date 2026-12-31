# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""The updatable copy of this engine, and its relation to the base installation.

The one-time installation puts a base engine in a directory no package can write
(policy.RESERVED_PREFIXES). Updates install a second copy as the `engine`
component. The base engine installs it, recovers it after a power cut and rolls
it back when it is unhealthy, so the two must agree on the on-disk state: schema
1 of state.json, journal.json, the rollback slots and staged.json.
"""
import os
import re

from . import VERSION
from .state import Store
from .util import version_tuple

BASE_DIR = "/home/meego/opendh/gdh"
ENGINE_DIR = "/home/meego/opendh/apps/engine"
COMPONENT = "engine"
#: The oldest base engine a catalog may still be installed by (BUNDLE_FORMAT.md).
BOOTSTRAP_FLOOR = "0.3.6"
# RFC 8032 test 1: proves signature checking works on this interpreter.
_PUB = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
_SIG = ("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b")


def preload():
    """Import every module now: a running engine may replace its own files."""
    from . import (bundle, catalog, cli, compat, ed25519, errors, gate, lifecycle,  # noqa: F401
                   messages, overlay, policy, probe, retain, sha, state, txn, update, util)
    import tarfile, hashlib, json, subprocess, signal, shutil  # noqa: F401,E401


def selfcheck(root):
    from . import ed25519
    if not ed25519.verify(ed25519.unhexlify(_PUB), b"", ed25519.unhexlify(_SIG)):
        raise ValueError("signature verification does not work")
    store = Store(root or "/")
    state = store.read_state()
    if state is not None and state.get("schema") != 1:
        raise ValueError("unknown state schema")
    store.journal()
    for name in os.listdir(store.h(BASE_DIR)):      # the fallback must still be there
        if name == "bin":
            return
    raise ValueError("the base engine is missing")


def base_version(store):
    """Version of the engine that will run at the next start."""
    try:
        f = open(store.h(BASE_DIR + "/gdh/__init__.py"), "rb")
    except IOError:
        return VERSION
    try:
        found = re.search(r'^VERSION = "([0-9.]+)"', f.read().decode("utf-8", "replace"), re.M)
    finally:
        f.close()
    return found.group(1) if found else "0"


def base_can_install(store, manifest):
    """False when the base engine would refuse this package at the next start."""
    return version_tuple(manifest["min_installer"]) <= version_tuple(base_version(store))
