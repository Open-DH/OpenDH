# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""The screensavers beside the CarPlay frontend, in the DevKit's head-unit emulator.

    make emulator-test-screensavers OPENDH_DEVKIT=DIR

The generic app checks (window, touch, HOME, camera, factory screen, restart) run from the
.ini files next to this one. Here: what a screensaver and the real frontend do together, and
when a screensaver refuses to start.

SIMULATED: OpenGL ES (a software renderer), the adapter, the phone, video output, the vehicle
controller. A pass says nothing about frame rate or the graphics hardware.
"""
import os
import struct
import time
import zlib

NAME = "screensavers"
LABEL = "SIMULATED OpenGL ES, adapter, phone and vehicle controller; the programs are real"
SAVERS = ("ss_space", "ss_river", "ss_aurora", "ss_topo")
DIR = "/home/meego/genesis_space"
CARPLAY = "/home/meego/genesis_carplay"
GLES = "/home/meego/opendh/qemu-gles"
LIBS = ("libEGL.so.1", "libGLESv2.so.2")
STATE = "/tmp/genesis_carplay_state"
CARPLAY_ARGS = ("--audio-route --keys --mic --mic-source phone --keys-grab --keys-grab-mech xtest "
                "--keys-grab-seconds 0 --native-source --panel 1280 720")


class Saver:
    def __init__(self, ctx, name):
        self.ctx, self.name = ctx, name
        self.log, self.rc = "/tmp/%s.log" % name, "/tmp/%s.rc" % name

    def start(self, args="--carplay --demo", env=""):
        self.ctx.run("rm -f %s %s; su meego -c '(cd %s; DISPLAY=:0 LD_LIBRARY_PATH=%s %s ./%s %s >%s 2>&1; "
                     "echo $? >%s) </dev/null >/dev/null 2>&1 &'"
                     % (self.rc, self.log, DIR, GLES, env, self.name, args, self.log, self.rc))

    def shown(self, timeout=40):
        """Its window is in front and it has drawn: the log says when the loop starts."""
        return bool(self.ctx.wait(lambda: self.ctx.front() == self.name and "running" in self.text(), timeout)[0])

    def ended(self, timeout=20):
        """(exit code or None, seconds)"""
        code, secs = self.ctx.wait(lambda: self.ctx.out("cat %s 2>/dev/null; true" % self.rc).strip() or None, timeout)
        return (int(code) if code and code.isdigit() else None), round(secs, 1)

    def text(self):
        return self.ctx.out("tail -8 %s 2>/dev/null; true" % self.log)


def lit(path):
    """How many pixels of a panel screenshot (8-bit RGB, unfiltered rows) are clearly not black."""
    data = open(path, "rb").read()
    width, height, depth, colour = struct.unpack(">IIBB", data[16:26])
    if (depth, colour) != (8, 2):
        raise ValueError("%s: not an 8-bit RGB PNG" % path)
    at, packed = 8, b""
    while at < len(data):
        size, kind = struct.unpack(">I4s", data[at:at + 8])
        if kind == b"IDAT":
            packed += data[at + 8:at + 8 + size]
        at += size + 12
    raw, row, count = zlib.decompress(packed), width * 3 + 1, 0
    for y in range(height):
        line = raw[y * row:(y + 1) * row]
        if line[0]:
            raise ValueError("%s: filtered PNG rows" % path)
        count += sum(1 for px in zip(line[1::3], line[2::3], line[3::3]) if max(px) > 60)
    return count


def hidden(ctx):
    for line in ctx.out("cat %s 2>/dev/null; true" % STATE).splitlines():
        if line.startswith("hidden="):
            return line[7:].strip()
    return None


def carplay_is(ctx, value, timeout=15):
    return bool(ctx.wait(lambda: hidden(ctx) == value, timeout)[0])


def run(ctx):
    build, gles = ctx.build_dir or "", os.environ.get("OPENDH_GLES", "")
    missing = [f for f in [os.path.join(build, n) for n in SAVERS + ("genesis_carplay",)]
               + [os.path.join(gles, n) for n in LIBS] if not os.path.isfile(f)]
    if missing:
        ctx.skip("screensaver suite", "missing: %s" % ", ".join(missing))
        return
    ctx.label = LABEL
    ctx.adapter.detach()
    ctx.push([(os.path.join(build, n), "%s/%s" % (DIR, n), 0o755) for n in SAVERS]
             + [(os.path.join(build, "genesis_carplay"), CARPLAY + "/genesis_carplay", 0o755)]
             + [(os.path.join(gles, n), "%s/%s" % (GLES, n), 0o755) for n in LIBS])
    ctx.run("chown -R meego:meego %s %s /home/meego/opendh; rm -f /tmp/genesis_carplay_*" % (DIR, CARPLAY))
    shims = ctx.install_media_shims()
    try:
        alone(ctx)
        beside_carplay(ctx, shims)
    finally:
        ctx.adapter.detach()
        ctx.run("killall -9 genesis_carplay %s 2>/dev/null; true" % " ".join(SAVERS))
        ctx.ensure_home()


def alone(ctx):
    """No frontend running."""
    ctx.cover("AppCamera", 25)
    up = ctx.wait(lambda: ctx.window("AppCamera"), 10)[0]
    for name in SAVERS:
        s = Saver(ctx, name)
        s.start()
        code, _ = s.ended(10)
        ctx.check("%s refuses to start under the reverse-camera window" % name,
                  bool(up) and bool(ctx.window("AppCamera")) and code == 6 and not ctx.window(name),
                  {"exit": code, "log": s.text()})
    ctx.wait(lambda: not ctx.window("AppCamera"), 40)
    ctx.ensure_home()


def beside_carplay(ctx, shims):
    """The real frontend, with the simulated phone's video in front when a screensaver starts."""
    ctx.run("su meego -c 'cd %s; export DISPLAY=:0 HOME=/home/meego PATH=%s:$PATH; nohup ./genesis_carplay %s "
            "</dev/null >run.log 2>stderr.log &'" % (CARPLAY, shims, CARPLAY_ARGS))
    ctx.adapter.attach()
    ready = ctx.wait(lambda: "carplay=active" in ctx.out("cat %s 2>/dev/null; true" % STATE), 40)[0]
    ctx.check("the frontend has a session", bool(ready), {"state": ctx.out("cat %s; true" % STATE)})

    def show():
        ctx.run("su meego -c 'touch /tmp/genesis_carplay_show'")
        return carplay_is(ctx, "0", 20)

    for name in SAVERS:
        s = Saver(ctx, name)
        before = show()
        s.start()
        up, gone = s.shown(), carplay_is(ctx, "1", 10)
        time.sleep(4)            # past the 2 s in which CarPlay may still unmap
        alive = bool(ctx.pids(name))
        # Some start black for a few frames, and the software renderer may need seconds for them.
        drawn, secs = ctx.wait(lambda: lit(ctx.screenshot(name)) > 2000, 45)
        ctx.check("%s draws a picture" % name, bool(drawn) and ctx.front() == name,
                  {"seconds": round(secs, 1), "front": ctx.front(), "log": s.text()})
        ctx.tap(640, 360)
        code, secs = s.ended()
        back = carplay_is(ctx, "0")
        ctx.check("%s hides CarPlay, stays, and a tap brings CarPlay back" % name,
                  before and up and gone and alive and code == 0 and back,
                  {"shown_before": before, "up": up, "hidden": gone, "alive": alive, "exit": code,
                   "seconds": secs, "back": back, "log": s.text()})

    for what, act in (("HOME", lambda: ctx.key("home")), ("the reverse camera", lambda: ctx.cover("AppCamera", 6))):
        s = Saver(ctx, "ss_space")
        before = show()
        s.start(env="AO_DRIVE=1")
        up = s.shown() and carplay_is(ctx, "1", 10)
        time.sleep(3)
        act()
        code, secs = s.ended()
        time.sleep(3)
        ctx.check("%s ends ss_space with exit 20 and CarPlay stays hidden" % what,
                  before and up and code == 20 and hidden(ctx) == "1",
                  {"shown_before": before, "up": up, "exit": code, "seconds": secs, "front": ctx.front(), "log": s.text()})
        ctx.wait(lambda: not ctx.window("AppCamera"), 15)
        ctx.ensure_home()
