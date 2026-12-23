#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Build the AppNavi shim for this computer and run test_cnshim.py on it, with a private D-Bus.

    shim_test.py UNUSED WORK_DIR        exit status 77: libdbus or dbus-daemon is missing
"""
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

HERE, WORK = Path(__file__).resolve().parent, Path(sys.argv[2]).resolve()
CC = shlex.split(os.environ.get("CC", "cc")) + ["-O1", "-Wall", "-Wextra", "-Werror"]


def cc(*args):
    return subprocess.run([*CC, *map(str, args)], capture_output=True, text=True)


def main():
    (WORK / "probe.c").write_text("int main(void) { return 0; }\n")
    if not shutil.which("dbus-daemon") or cc(WORK / "probe.c", "-l:libdbus-1.so.3", "-o", WORK / "probe").returncode:
        print("needs dbus-daemon and libdbus-1.so.3")
        return 77
    state, heading = WORK / "state", WORK / "heading"
    jobs = [("libcnshim.so", ["-std=c99", "-fPIC", "-shared", "-DCNSHIM_TEST", f'-DCNSHIM_STATE="{state}"', f'-DCNSHIM_HEADING="{heading}"',
                              HERE.parent / "shim/cnshim.c", "-ldl"]),
            ("canwrite", ["-std=c99", HERE / "test_canwrite.c"]),
            ("receiver", ["-std=c99", HERE / "test_receiver.c", "-l:libdbus-1.so.3"]),
            ("sender", ["-std=c99", HERE / "test_sender.c", "-l:libdbus-1.so.3"])]
    for name, args in jobs:
        r = cc(*args, "-o", WORK / name)
        if r.returncode:
            print(r.stderr)
            return 1
    env = dict(os.environ, CNSHIM_TEST_STATE=str(state), CNSHIM_TEST_HEADING=str(heading))
    return subprocess.run([sys.executable, "-B", str(HERE / "test_cnshim.py"), *(str(WORK / n) for n, _ in jobs),
                           str(WORK / "scratch")], env=env).returncode


if __name__ == "__main__":
    sys.exit(main())
