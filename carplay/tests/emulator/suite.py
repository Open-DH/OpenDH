# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""CarPlay checks in the DevKit's head-unit emulator, against its simulated adapter.

    genesisctl emulator test --suite-file carplay/tests/emulator/suite.py --build DIR

DIR holds the `genesis_carplay` you built. The DevKit starts the guest from your own firmware,
gives `run()` a clean factory HOME screen and writes the report.

SIMULATED: the adapter, the phone, the video decoder and sink, and the vehicle controller. The
frontend, the kernel, libusb, X and the factory screens are real. A pass says nothing about the
graphics hardware, the amplifier, the microphone, a real adapter or an iPhone.
"""
import os
import time

NAME = "carplay"
LABEL = "SIMULATED adapter, phone, video output and vehicle controller; the frontend is real"
HOME = "/home/meego/genesis_carplay"
EXE = "genesis_carplay"
STATE = "/tmp/genesis_carplay_state"
#: --panel: the emulator has one 1280x720 screen; the car's X root is 1280x1440
ARGS = ("--audio-route --keys --mic --mic-source phone --keys-grab --keys-grab-mech xtest "
        "--keys-grab-seconds 0 --native-source --panel 1280 720")
SHOWN = ("hidden", "carplay", "video", "fed", "pkt_in", "transport_stage", "covered_by", "video_age_s")


def number(text):
    try:
        return int(text)
    except (TypeError, ValueError):
        return 0


class Frontend:
    """The frontend in the guest, seen through its state file, its request files and its log."""

    def __init__(self, ctx):
        self.ctx = ctx

    def state(self):
        text = self.ctx.out("cat %s 2>/dev/null; true" % STATE)
        return dict(line.split("=", 1) for line in text.splitlines() if "=" in line)

    def until(self, wanted, timeout):
        """(reached, last state, seconds)"""
        start, st = time.time(), {}
        while time.time() - start < timeout:
            st = self.state()
            if st and wanted(st):
                return True, st, round(time.time() - start, 1)
            time.sleep(0.4)
        return False, st, round(time.time() - start, 1)

    def ask(self, what):
        self.ctx.run("su meego -c 'touch /tmp/genesis_carplay_%s'" % what)

    def log(self, lines=8):
        return self.ctx.out("grep -v '^.status' %s/run.log | tail -%d; true" % (HOME, lines)).splitlines()

    def start(self, first_on_path):
        self.ctx.run("rm -f /tmp/genesis_carplay_*; su meego -c 'cd %s; export DISPLAY=:0 HOME=/home/meego "
                     "PATH=%s:$PATH; nohup ./%s %s </dev/null >run.log 2>stderr.log &'"
                     % (HOME, first_on_path, EXE, ARGS))


def brief(st):
    return {k: st.get(k) for k in SHOWN}


def hidden(st):
    return st.get("hidden") == "1"


def visible(st):
    return st.get("hidden") == "0"


def run(ctx):
    exe = os.path.join(ctx.build_dir or "", EXE)
    if not ctx.build_dir or not os.path.isfile(exe):
        ctx.skip("carplay suite", "needs --build DIR holding %s" % EXE)
        return
    ctx.label = LABEL
    ctx.adapter.detach()
    hashes = ctx.push([(exe, HOME + "/" + EXE, 0o755)])
    ctx.run("chown -R meego:meego %s" % HOME)
    shims = ctx.install_media_shims()
    try:
        checks(ctx, Frontend(ctx), hashes.get(HOME + "/" + EXE), shims)
    finally:
        ctx.adapter.detach()
        ctx.run("killall -9 %s 2>/dev/null; true" % EXE)
        for log in ("run.log", "stderr.log"):       # the end only: the guest's serial line is slow
            with open(os.path.join(ctx.result_dir(), log), "w") as f:
                f.write(ctx.out("tail -c 20000 %s/%s 2>/dev/null; true" % (HOME, log)))
        ctx.ensure_home()


def checks(ctx, fe, sha256, shims):
    adapter, check = ctx.adapter, ctx.check

    # start without an adapter
    missing = ctx.out("ldd %s/%s | grep -i 'not found'; true" % (HOME, EXE)).strip()
    check("every shared library the frontend needs is in the factory image", not missing,
          {"sha256": sha256, "missing": missing})
    fe.start(shims)
    ok, st, _ = fe.until(lambda s: s.get("transport_stage") == "discovering", 20)
    check("without an adapter it starts, keeps looking and leaves the factory screen in front",
          ok and hidden(st) and ctx.on_home(), {"state": brief(st), "front": ctx.front(), "log": fe.log()})

    # adapter and phone arrive
    adapter.attach()
    find = "$(dirname $(grep -l 1314 /sys/bus/usb/devices/*/idVendor 2>/dev/null | head -1) 2>/dev/null)"
    speed, _ = ctx.wait(lambda: ctx.out("cat %s/speed 2>/dev/null; true" % find).strip() or None, 10)
    check("the factory kernel enumerates the adapter (1314:1520, high speed)", speed == "480", {"speed": speed})
    ok, st, secs = fe.until(lambda s: s.get("carplay") == "active", 25)
    counts = adapter.status().get("counts", {})
    check("it claims the adapter and completes the session start (open, settings, commands)",
          ok and counts.get("open") == 1 and counts.get("boxsettings", 0) > 0 and counts.get("sendfile") == 3
          and counts.get("command", 0) >= 2, {"seconds": secs, "counts": counts, "log": fe.log(12)})
    check("a connected phone does not take the screen by itself", ok and hidden(st), {"state": brief(st)})

    # video and media audio
    fe.ask("show")
    ok, st, secs = fe.until(lambda s: visible(s) and s.get("video") == "playing", 15)
    ctx.measure("carplay_show_to_video_s", secs)
    time.sleep(2)
    before = ctx.digest(ctx.frame())
    ctx.screenshot("streaming")
    time.sleep(0.7)
    check("Show maps the window and moving video is on the panel",
          ok and not ctx.on_home() and before != ctx.digest(ctx.frame()),
          {"seconds": secs, "state": brief(st), "log": fe.log()})
    fed, start = number(fe.state().get("fed")), time.time()
    time.sleep(10)       # long enough that one catch-up burst after a stall does not decide it
    fps = round((number(fe.state().get("fed")) - fed) / (time.time() - start), 1)
    ctx.measure("carplay_fed_fps", fps)
    pcm = ctx.out("ls -l /proc/$(pidof %s)/fd 2>/dev/null | grep -o pcmC0D0p; true" % EXE).split()
    check("video is fed at the simulated 15 fps and media audio plays to card 0",
          13 <= fps <= 17 and "pcmC0D0p" in pcm, {"fps": fps, "pcm": pcm})

    # a voice session beside the media stream
    pid = ctx.pids(EXE)
    fed = number(fe.state().get("fed"))
    adapter.mic(True)
    adapter.voice("voice", True)
    time.sleep(3)
    ctx.observe("log during a simulated Siri session", {"log": fe.log(12)})
    adapter.voice("voice", False)
    adapter.mic(False)
    time.sleep(2)
    st = fe.state()
    check("a voice stream and microphone start/stop leave the session and video running",
          bool(pid) and ctx.pids(EXE) == pid and visible(st) and number(st.get("fed")) > fed + 30,
          {"state": brief(st), "fed_before": fed, "log": fe.log(12)})

    # touch
    ctx.tap(320, 180)
    time.sleep(1.5)
    points = [e["points"][0] for e in adapter.events() if e.get("msg") == "multitouch" and e.get("points")]
    near = points and all(abs(p["x"] - 0.25) < 0.01 and abs(p["y"] - 0.25) < 0.01 for p in points)
    check("a tap at (320,180) reaches the adapter as down and up at (0.25, 0.25)",
          bool(near) and [points[0]["action"], points[-1]["action"]] == [1, 0], {"points": points[:6]})
    check("the picture answers the touch (the simulator switched clips)", adapter.status().get("clip") == 1)

    # HOME, Show, camera, the car icon
    ctx.key("home")
    ok, st, secs = fe.until(hidden, 6)
    time.sleep(1)
    decoder = ctx.out("pgrep -f %s/gst-launch; true" % shims).split()
    check("HOME hides it, stops the decoder and brings the factory HOME back", ok and ctx.on_home() and not decoder,
          {"seconds": secs, "front": ctx.front(), "decoder": decoder, "log": fe.log()})
    fe.ask("show")
    ok, st, secs = fe.until(visible, 12)
    check("Show brings it back with fresh video", ok, {"seconds": secs, "state": brief(st)})
    ctx.cover("AppCamera", 5)
    away, st, hide_s = fe.until(lambda s: s.get("camera") == "1" and hidden(s), 6)
    back, st, return_s = fe.until(lambda s: s.get("camera") == "0" and visible(s), 20)
    check("a reverse-camera window hides it and it returns afterwards", away and back,
          {"hide_s": hide_s, "return_s": return_s, "state": brief(st), "log": fe.log()})
    adapter.host_ui()
    ok, st, secs = fe.until(hidden, 6)
    check("the car icon inside CarPlay returns to the factory screen", ok and ctx.on_home(), {"seconds": secs})

    # the phone leaves, the adapter leaves, both return
    fe.ask("show")
    shown, _, _ = fe.until(visible, 12)
    adapter.unplug()
    ok, st, secs = fe.until(hidden, 14)
    check("the phone leaves while the adapter stays: the factory screen returns", shown and ok,
          {"was_shown": shown, "seconds": secs, "state": brief(st), "log": fe.log()})
    adapter.plug()
    time.sleep(6)
    adapter.detach()
    ok, st, secs = fe.until(hidden, 16)
    check("the adapter is pulled: the factory screen returns and the frontend stays up",
          ok and bool(ctx.pids(EXE)), {"seconds": secs, "log": fe.log()})
    adapter.attach()
    ok, st, secs = fe.until(lambda s: visible(s) and s.get("video") == "playing", 30)
    check("the adapter comes back: CarPlay returns by itself", ok,
          {"seconds": secs, "state": brief(st), "log": fe.log()})

    # decoder failure, late key frame, stop
    ctx.run("pkill -9 -f %s/gst-launch; true" % shims)
    ok, st, secs = fe.until(hidden, 6)
    check("the decoder dies while CarPlay is shown: the factory screen returns", ok,
          {"seconds": secs, "log": fe.log()})
    adapter.detach()
    adapter.attach(idr_delay=0.5)
    fe.until(lambda s: s.get("carplay") == "active", 30)
    results = []
    for _ in range(4):
        fe.ask("show")
        time.sleep(4)
        results.append(visible(fe.state()))
        fe.ask("hide")
        time.sleep(1.5)
    check("Show works 4 times out of 4 when the phone takes 0.5 s to send a key frame", all(results),
          {"shown": results, "log": fe.log()})
    running = bool(ctx.pids(EXE))
    fe.ask("stop")
    gone, _ = ctx.wait(lambda: not ctx.pids(EXE), 15)
    time.sleep(1)
    check("the stop file ends it cleanly and the factory screen is in front",
          running and bool(gone) and ctx.on_home(), {"was_running": running, "log": fe.log(4)})
