#!/usr/bin/python
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""What a tap on one of OpenDH's HOME entries does. Python 2.6 and 3.

    odh_open.py apps | repair | manager | carplay | android-auto

Apps tapped three times within 30 seconds opens Repair: the way in when Apps
opens but does not work.

No entry is ever dead: Manager or a projection app that is gone or damaged opens Apps, and
Apps that is gone, damaged or never appears opens the Installer (Repair). Once Apps
has appeared nothing is opened after it: HOME, Media, the camera or a call may close
it at once, and the Installer must not come up over them. The
Installer is asked from the loopback service of the signed Home component, which
depends on neither Apps nor the Manager, and started directly if that is down.
"""
import hashlib
import json
import os
import signal
import subprocess
import sys
import time

try:
    from urllib2 import urlopen
except ImportError:
    from urllib.request import urlopen

HOME = "/home/meego"
STATE = HOME + "/.gdh/state.json"
APPS = HOME + "/opendh/apps"
RUNTIME = APPS + "/projection/projection"
INSTALLER = APPS + "/installer/installer"
MANAGER = APPS + "/manager/manager"
DASHBOARD = "http://127.0.0.1:8899/launch/apps"
REPAIR = "http://127.0.0.1:8897/installer"
MODES = {"carplay": "carplay", "android-auto": "androidauto"}
TAPS = "/tmp/opendh-home/apps-taps"
WAIT = 5                            # seconds for a loopback service to answer
INSIST = (3, 30.0)                  # taps on Apps, within seconds: open Repair


def log(text):
    sys.stderr.write("%s %s\n" % (time.strftime("%H:%M:%S"), text))


def intact(component, state=STATE):
    """Every file gdh recorded for `component` is present and unchanged."""
    try:
        with open(state) as f:
            files = json.load(f)["components"][component]["files"]
        for path, record in files.items():
            with open(path, "rb") as f:
                if hashlib.sha256(f.read()).hexdigest() != record["sha256"]:
                    return False
            if int(str(record["mode"]), 8) & 0o100 and not os.access(path, os.X_OK):
                return False
        return bool(files)
    except (IOError, OSError, KeyError, ValueError):
        return False


def running(needle):
    """Pids whose command line contains `needle` (bytes)."""
    found = []
    for pid in os.listdir("/proc"):
        if pid.isdigit() and int(pid) != os.getpid():
            try:
                with open("/proc/%s/cmdline" % pid, "rb") as f:
                    if needle in f.read().replace(b"\0", b" "):
                        found.append(int(pid))
            except (IOError, OSError):
                pass
    return found


def spawn(argv):
    env = dict(os.environ, DISPLAY=os.environ.get("DISPLAY", ":0"), HOME=HOME)
    out = open("/tmp/opendh-home/launch.log", "ab")
    try:
        # An App Kit app stops when its parent exits, and this program exits at once: a
        # shell stays as the parent for as long as the app runs.
        subprocess.Popen(["/bin/sh", "-c", '"$0" "$@"; exit $?'] + argv,
                         cwd=os.path.dirname(argv[0]), env=env, stdout=out, stderr=out,
                         close_fds=True, preexec_fn=os.setsid)
    finally:
        out.close()


def ask(url):
    reply = urlopen(url, None, WAIT).read()
    log("%s -> %s" % (url, reply.strip()[:120]))
    return reply


def repair():
    try:
        if b"started" in ask(REPAIR) or running(INSTALLER.encode("ascii")):
            return "repair"
    except Exception as error:      # refused, hung or garbled
        log("repair service: %s" % error)
    if not running(INSTALLER.encode("ascii")):
        spawn([INSTALLER])
    return "repair-direct"


def uptime():
    with open("/proc/uptime") as f:    # not the clock, which the car can set back
        return float(f.read().split()[0])


def insisted(path=TAPS, now=None):
    """Count this tap on Apps; true on the third within 30 seconds."""
    now = uptime() if now is None else now
    try:
        with open(path) as f:
            before = [float(x) for x in f.read().split()]
    except (IOError, OSError, ValueError):
        before = []
    recent = [t for t in before if 0 <= now - t <= INSIST[1]] + [now]
    again = len(recent) >= INSIST[0]
    try:
        with open(path, "w") as f:
            f.write("" if again else " ".join("%.2f" % t for t in recent))
    except (IOError, OSError) as error:
        log("tap count: %s" % error)
    return again


def apps(seconds=25):
    if not intact("dashboard"):
        log("Apps is missing or changed: Repair")
        return repair()
    try:
        ask(DASHBOARD)
    except Exception as error:      # refused, hung or garbled
        log("launcher: %s" % error)
        if running(b"ao_drive.bin"):
            return "apps"
        return repair()
    end = time.time() + seconds
    while True:
        if running(b"ao_drive.bin"):
            return "apps"
        if time.time() >= end:
            break
        time.sleep(0.2)
    log("Apps never appeared: Repair")
    return repair()


def manager():
    if not intact("manager"):
        log("manager is missing or changed: Apps")
        return apps()
    if not running(MANAGER.encode("ascii")):
        spawn([MANAGER])
    return "manager"


def projection(app):
    if not (intact(app) and intact("projection-runtime")):
        log("%s is missing or changed: Apps" % app)
        return apps()
    if not running(("%s --mode %s" % (RUNTIME, MODES[app])).encode("ascii")):
        spawn([APPS + "/%s/%s" % (app, app)])
    return app


def main(argv):
    what = argv[1] if len(argv) == 2 else ""
    if what == "apps":
        if insisted():
            log("Apps tapped %d times in %ds: Repair" % INSIST)
            for pid in running(b"ao_drive.bin"):    # it may be stuck in front
                try:
                    os.kill(pid, signal.SIGTERM)
                except OSError:
                    pass
            result = repair()
        else:
            result = apps()
    elif what == "repair":
        result = repair()
    elif what == "manager":
        result = manager()
    elif what in MODES:
        result = projection(what)
    else:
        sys.exit(__doc__)
    log("%s: %s" % (what, result))


if __name__ == "__main__":
    main(sys.argv)
