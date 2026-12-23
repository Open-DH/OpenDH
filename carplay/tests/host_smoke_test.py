# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Start the complete frontend on this computer with no adapter, sound card or X server.

It must start, keep retrying, refuse a second copy, and leave within a few seconds when the
stop file appears. The control files have fixed paths in /tmp, so this test refuses to run
beside a real frontend.
"""
import os
import subprocess
import sys
import time
from pathlib import Path

STOP = Path("/tmp/genesis_carplay_stop")
LEFT = [Path("/tmp/genesis_carplay.instance.lock"), Path("/tmp/genesis_carplay_state")]


def main(binary, work):
    for p in Path("/proc").glob("[0-9]*/comm"):
        try:
            if p.read_text().strip() == "genesis_carplay":
                print("SKIP a genesis_carplay process is already running")
                return 77
        except OSError:
            pass
    env = dict(os.environ, DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent-test")
    env.pop("DISPLAY", None)
    args = [binary, "--no-video", "--no-touch", "--snapshot-log", str(Path(work) / "snap.log")]
    fresh = [p for p in LEFT if not p.exists()]
    log = Path(work) / "run.log"
    with log.open("w") as f:
        app = subprocess.Popen(args, stdout=f, stderr=subprocess.STDOUT, env=env)
    try:
        time.sleep(2)
        assert app.poll() is None, log.read_text()
        second = subprocess.run(args, capture_output=True, text=True, env=env, timeout=10)
        assert second.returncode == 1 and "refusing startup" in second.stdout, second.stdout
        print("PASS runs with no hardware; a second copy refuses to start")
        STOP.touch()
        assert app.wait(timeout=15) == 0, log.read_text()
        print("PASS the stop file ends it cleanly")
    finally:
        if app.poll() is None:
            app.kill()
            app.wait()
        for p in [STOP, *fresh]:
            p.unlink(missing_ok=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2]))
