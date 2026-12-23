#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Say what each step needs and what is missing here.

    doctor.py             report on every step; fails only if the host tests cannot run
    doctor.py --target    fail unless a head-unit binary can be compiled

Reads OPENDH_CC and OPENDH_DEVKIT from the environment. Changes nothing.
"""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROBE = """#define _GNU_SOURCE
#include <alsa/asoundlib.h>
#include <X11/Xlib.h>
#include <libusb-1.0/libusb.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <gnu/libc-version.h>
int XFreeDeviceList(void *);
int main(void)
{ return XOpenDisplay(0) && XFreeDeviceList(0) && libusb_init(0) && snd_pcm_close(0) && gnu_get_libc_version()
         && eglGetDisplay(0) && glCreateProgram(); }
"""


def host():
    problems = []
    if sys.version_info < (3, 8):
        problems.append("Python 3.8 or newer is needed, this is " + sys.version.split()[0])
    cc = os.environ.get("CC", "cc").split()
    if not shutil.which(cc[0]):
        problems.append(f"no C compiler ({cc[0]}); install gcc, or set CC")
    return problems


def target():
    """Compile and link one small program that uses every library the programs link."""
    cc = os.environ.get("OPENDH_CC", "")
    kit = os.environ.get("OPENDH_DEVKIT", "")
    if not cc:
        if not kit:
            return ["no target compiler: set OPENDH_DEVKIT to an OpenDH DevKit checkout, or OPENDH_CC to a compiler"]
        if not os.access(Path(kit) / "genesisctl", os.X_OK):
            return [f"OPENDH_DEVKIT={kit} has no genesisctl"]
        return [f"the DevKit's compiler is not installed; run: {kit}/genesisctl sdk setup"]
    if not shutil.which(cc):
        return [f"OPENDH_CC={cc} is not an executable file"]
    with tempfile.TemporaryDirectory(prefix="opendh-doctor-") as t:
        src, exe = Path(t) / "probe.c", Path(t) / "probe"
        src.write_text(PROBE)
        r = subprocess.run([cc, "-std=c99", "-o", str(exe), str(src), "-lusb-1.0", "-lX11", "-lXi", "-lasound",
                            "-lEGL", "-lGLESv2",
                            "-lpthread", "-ldl", "-lrt", "-lm"], capture_output=True, text=True)
        if r.returncode:
            lines = [x for x in r.stderr.splitlines() if "error" in x or "cannot find" in x] or r.stderr.splitlines()
            return ["the target compiler lacks a header or library the programs need:", *("  " + x for x in lines[:6])]
        head = exe.read_bytes()[:20]
        if head[:5] != b"\x7fELF\x01" or struct.unpack("<H", head[18:20])[0] != 3:
            return [f"{cc} does not produce 32-bit x86 programs, so its output cannot run on the head unit"]
    return []


def devkit():
    kit = os.environ.get("OPENDH_DEVKIT", "")
    if not kit:
        return ["OPENDH_DEVKIT is not set (ABI check and emulator need it)"]
    if not os.access(Path(kit) / "genesisctl", os.X_OK):
        return [f"OPENDH_DEVKIT={kit} has no genesisctl"]
    want = json.loads((ROOT / "devkit.json").read_text())["revision"]
    r = subprocess.run(["git", "-C", kit, "rev-parse", "HEAD"], capture_output=True, text=True)
    have = r.stdout.strip() if r.returncode == 0 else "unknown"
    if want and have != want:
        return [f"note: tested with DevKit {want[:12]}, this one is {have[:12]}"]
    return []


def main():
    steps = [("target build", target)] if "--target" in sys.argv[1:] else [
        ("host tests", host), ("target build", target), ("DevKit", devkit)]
    failed = set()
    for name, check in steps:
        problems = check()
        print(f"{name}: {'ready' if not problems else problems[0]}")
        for p in problems[1:]:
            print(p)
        if problems:
            failed.add(name)
    return 1 if failed & ({"target build"} if len(steps) == 1 else {"host tests"}) else 0


if __name__ == "__main__":
    sys.exit(main())
