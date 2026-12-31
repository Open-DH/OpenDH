#!/usr/bin/env python
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""The updatable OpenDH engine's front door (installed as apps/engine/bin/gdh).

Runs the updated engine only when its installed files are exactly what was
recorded and no change is unfinished; otherwise the arguments go, unchanged, to
the base engine that the one-time installation put on the unit. Nothing here
imports the updated code before those checks. Python 2.6 and 3.
"""
import os
import sys

sys.dont_write_bytecode = True
ENGINE = "/home/meego/opendh/apps/engine"
BASE = "/home/meego/opendh/gdh"
#: Options the base engine does not know.
CORE_ONLY = ("--apply-now",)


def unit_root(here):
    """"" on a unit; the fake root's path in tests."""
    if not here.endswith(ENGINE):
        raise ValueError("the engine is not where it was installed")
    return here[:-len(ENGINE)]


def intact(root):
    """None when the updated engine may run, else why not."""
    import hashlib
    import json
    state_dir = root + "/home/meego/.gdh"
    if os.path.exists(state_dir + "/journal.json"):
        return "a change is unfinished"
    f = open(state_dir + "/state.json", "rb")
    try:
        record = json.loads(f.read().decode("utf-8"))["components"]["engine"]
    finally:
        f.close()
    for path, want in record["files"].items():
        f = open(root + path, "rb")
        try:
            if hashlib.sha256(f.read()).hexdigest() != want["sha256"]:
                return "%s differs from its record" % path
        finally:
            f.close()
    return None


def main():
    here = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    base = os.path.realpath(here + "/../../gdh")
    try:
        root = unit_root(here)
        why = intact(root)
        if why is None:
            # Trust stays with the base installation: the updated engine ships
            # no key of its own.
            os.environ.setdefault("GDH_TRUSTED_KEYS", base + "/trusted_keys")
            sys.path.insert(0, here)
            from gdh import core
            core.preload()      # before any change can replace these files
            from gdh.cli import main as gdh_main
    except Exception:
        why = "the updated engine cannot start: %s" % (sys.exc_info()[1],)
    if why is not None:
        if os.environ.get("GDH_DEBUG"):
            sys.stderr.write("opendh: base engine used: %s\n" % why)
        args = [a for a in sys.argv[1:] if a not in CORE_ONLY]
        os.execv(sys.executable, [sys.executable, "-E", "-B", base + "/bin/gdh"] + args)
    return gdh_main()


if __name__ == "__main__":
    sys.exit(main())
