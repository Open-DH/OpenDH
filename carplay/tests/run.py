#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Build and run the host tests. Needs a C compiler and Python 3.8+, no other package.

    run.py [--build DIR] [--jobs N] [-k WORD] [--list]

Every test compiles the real source files of carplay/, screensavers/ or cluster/ with fake devices
around them.
Results count separately: pass, fail, skip. Exit status 0 only if nothing failed.
"""
import argparse
import concurrent.futures as cf
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SRC, ADAPTER = HERE.parent / "src", HERE.parent / "adapter"
SAVERS = HERE.parent.parent / "screensavers"
CLUSTER = HERE.parent.parent / "cluster/tests"
CC = shlex.split(os.environ.get("CC", "cc"))
FLAGS = ["-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-misleading-indentation",
         "-Wno-format-truncation", "-ffunction-sections", "-fdata-sections",
         f"-I{HERE / 'include'}", f"-I{SRC}", f"-I{ADAPTER}", f"-I{HERE}"]
LIBS = ["-Wl,--gc-sections", "-lpthread", "-ldl", "-lm"]
STUBS = HERE / "stub_libs.c"
FAKE_SEND = """#!/bin/sh
[ -e "$FAKE_HANG" ] && { sleep 10; exit 1; }
echo "$*" >> "$FAKE_LOG"
exit "${FAKE_RC:-0}"
"""
FAKE_MONITOR = """#!/bin/sh
cat <<'EOF'
signal time=1.0 sender=:1.5 -> destination=(null destination) serial=3 path=/SysInfo; interface=com.lge.car.micom.sysinfo; member=LgeDBus_AudioMainCHCtrl
   array of bytes [
      41 00
   ]
method call time=1.1 sender=:1.9 -> destination=com.lge.car.micom serial=4 path=/; interface=com.lge.car.micom.audioif; member=ProcessAudioControlMessage
   int32 274
   int32 1
   int32 1
signal time=1.2 sender=:1.5 -> destination=(null destination) serial=5 path=/SysInfo; interface=com.lge.car.micom.sysinfo; member=LgeDBus_AudioMixCHCtrl
   array of bytes [
      01 01
   ]
signal time=1.3 sender=:1.5 -> destination=(null destination) serial=6 path=/SysInfo; interface=com.lge.car.micom.sysinfo; member=LgeDBus_AudioMixCHCtrl
   array of bytes [ 01 00 ]
signal time=1.4 sender=:1.5 -> destination=(null destination) serial=7 path=/SysInfo; interface=com.lge.car.micom.sysinfo; member=LgeDBus_AudioMixCHCtrl
   array of bytes [
      0e 01
   ]
signal time=1.5 sender=:1.5 -> destination=(null destination) serial=8 path=/SysInfo; interface=com.lge.car.micom.sysinfo; member=LgeDBus_AudioMixCHCtrl
   array of bytes [
      01
signal time=1.6 sender=:1.5 -> destination=(null destination) serial=9 path=/SysInfo; interface=com.lge.car.micom.sysinfo; member=LgeDBus_AudioMainCHCtrl
   array of bytes [
      42 00
   ]
EOF
sleep 3
"""


# Stands in for dbus-monitor: AppNavi's 1 Hz SetETAInfo, metres read from a file; its empty destination on demand.
FAKE_NAVI = """#!/bin/sh
while :; do
  m=$(cat DIR/metres 2>/dev/null)
  if [ "$m" != "-1" ]; then
    echo "method call time=1.0 sender=:1.11 -> destination=com.dhavn.mostmanager.qtdbus serial=9 path=/navigation; interface=(null); member=SetETAInfo"
    echo "   uint32 0"; echo "   uint32 2"; echo "   uint32 $m"; echo "   uint32 3"
  fi
  if [ -f DIR/tp ]; then
    echo "method call time=1.1 sender=:1.11 -> destination=com.lge.car.micom serial=10 path=/Dtc; interface=com.lge.car.micom.dtc; member=LgeDBus_CANTPSendMsg"
    echo "   array of bytes ["; echo "      04 9b 04 f4 00 00 00"; echo "   ]"
  fi
  sleep 0.4
done
"""


def test(name, source, sources=(), flags=(), args=(), setup=None, runs=((),)):
    return dict(name=name, source=source, sources=sources, flags=flags, args=args, setup=setup, runs=runs)


def script(path, text):
    path.write_text(text)
    path.chmod(0o755)


def mix_setup(work):
    script(work / "dbus-send", FAKE_SEND)
    return {"env": {"FAKE_LOG": str(work / "dbus.log"), "FAKE_HANG": str(work / "hang")},
            "flags": [f'-DMIC_MIX_DBUS_SEND="{work / "dbus-send"}"', f'-DMIC_MIX_MARKER="{work / "mix_open"}"',
                      "-DSEND_TIMEOUT_MS=600", "-DACK_TIMEOUT_MS=300"]}


def monitor_setup(work):
    script(work / "dbus-monitor", FAKE_MONITOR)
    return {"env": {"PATH": f"{work}:{os.environ['PATH']}",
                    "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent-test"}}


def lease_setup(work):
    return {"flags": [f'-DARCADE_INPUT_LEASE_PATH="{work / "lease"}"']}


def touch_setup(work):
    # The reader is compiled apart from the test so that only its own calls are replaced.
    subprocess.run([*CC, *FLAGS, "-D_GNU_SOURCE", "-Dioctl=fake_ioctl", "-Dread=fake_read", "-Wno-implicit-function-declaration",
                    "-fpermissive", "-c", str(SRC / "touch.c"), "-o", str(work / "touch.o")], check=True,
                   stderr=subprocess.PIPE, text=True)
    return {"sources": [work / "touch.o"], "args": [work / "touch.fifo", "2"]}


def saver_setup(work):
    """The generated headers of the screensavers, and directories of the test's own."""
    subprocess.run([sys.executable, str(SAVERS / "tools/glsl.py"), str(SAVERS / "src/glsl"), str(work / "glsl.h")], check=True)
    if "Topo" in work.name:
        tool = work / "make_terrain"
        subprocess.run([*CC, "-O2", "-o", str(tool), str(SAVERS / "tools/make_terrain.c"), "-lm"], check=True)
        subprocess.run([str(tool), str(work / "terrain.h"), str(work / "terrain.ppm")], check=True, stdout=subprocess.DEVNULL)
    return {"flags": ["-D_XOPEN_SOURCE=700", f"-I{SAVERS / 'src'}", f"-I{SAVERS.parent / 'installer/applet/shared'}", f"-I{SAVERS / 'tests/include'}", f"-I{work}",
                      *(f'-D{k}="{work / v}"' for k, v in (("SS_TMP", "tmp"), ("SS_FRONTEND", "frontend"), ("SS_HOME", "home")))]}


def cluster_setup(work):
    """The model writes the vectors that the C code must reproduce."""
    script(work / "navi", FAKE_NAVI.replace("DIR", str(work)))
    subprocess.run([sys.executable, "-B", str(CLUSTER / "gen_vectors.py"), str(work / "vectors.txt")], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    return {"args": [work / "vectors.txt", work / "metres"],
            "flags": ["-DCN_TEST", "-DCN_FACTORY_STALE_MS=1500", f'-DCN_DBUS_MONITOR="{work / "navi"}"',
                      *(f'-DCLUSTER_NAV_{k.upper()}="{work / k}"' for k in ("marker", "state", "heading"))]}


def saver(title, sources):
    return test(f"screensavers: {title} ends when it must", SAVERS / "tests/saver_test.c",
                [SAVERS / "tests/fake_gl.c", "fake_x.c", *(SAVERS / "src" / s for s in sources)],
                ["-Dmain=saver_main", "-Dclock_gettime=fake_clock_gettime"], setup=saver_setup)


WORK = object()          # replaced by the test's own empty directory
ROUTE, POLICY, ECHO = SRC / "audio_route.c", SRC / "source_policy.c", SRC / "echo_cancel.c"
ALL = sorted(SRC.glob("*.c")) + sorted(ADAPTER.glob("*.c"))
TESTS = [
    test("adapter: session handshake and faults", "session_fault_test.c"),
    test("adapter: USB transfer results", "usb_fault_test.c"),
    test("adapter: Android Auto settings, phone type, touch and work mode", "test_wireless.c"),
    test("audio: playback to the ALSA boundary", "playback_test.c"),
    test("audio: prompts mixed over music", "prompt_mix_test.c"),
    test("audio: format conversion bounds", "audio_bounds_test.c"),
    test("audio: factory route monitor", "route_monitor_test.c", [ROUTE], setup=monitor_setup),
    test("audio: source selection and takeover", "native_source_test.c", [POLICY]),
    test("mic: capture to uplink packets", "mic_capture_test.c"),
    test("mic: gain and limiter", "mic_gain_test.c"),
    test("mic: clock check", "mic_clock_test.c", [SRC / "mic_clock.c"], ["-DMIC_CLOCK_TEST", "-D_GNU_SOURCE"]),
    test("mic: mixing channel open, close, faults", "mic_mix_test.c", [SRC / "mic_mix.c"],
         ["-DCLOSE_HOLD_MS=0"], setup=mix_setup),
    test("mic: mixing close hold", "mic_mix_hold_test.c", [SRC / "mic_mix.c"], setup=mix_setup),
    test("mic: factory calls, voice and prompts on the same path", "mic_owner_test.c", [SRC / "mic_mix.c"],
         ["-DREOPEN_SETTLE_MS=400", "-DNAV_SETTLE_MS=100", "-DCLOSE_HOLD_MS=300"], setup=mix_setup),
    test("mic: voice output", "voice_out_test.c"),
    test("mic: Siri, call and session events", "voice_events_test.c", [POLICY, ECHO], args=(WORK,)),
    test("ui: foreground, session end, HOME, camera", "foreground_test.c", ["fake_x.c", POLICY, ECHO]),
    test("input: touch reader", "touch_idle_test.c", setup=touch_setup),
    test("input: hard-key grab and forwarding", "keys_grab_test.py"),
    test("input: grab release argument", "grab_ioctl_test.c"),
    test("input: cooperative loan to another app", "input_lease_test.c", setup=lease_setup, flags=["-DRELAY_NO_X11"]),
    test("lifecycle: single instance", "instance_lock_test.c", args=(WORK,)),
    test("lifecycle: session replaced under load (keys)", "session_retire_test.c", flags=["-DRETIRE_KEYS"]),
    test("lifecycle: session replaced under load (mic)", "session_retire_test.c"),
    test("lifecycle: worker start failure (audio)", "worker_failure_test.c", flags=["-DFAIL_AUDIO"]),
    test("lifecycle: worker start failure (touch)", "worker_failure_test.c", flags=["-DFAIL_TOUCH"]),
    test("lifecycle: worker start failure (keys)", "worker_failure_test.c", flags=["-DFAIL_KEYS"],
         sources=[SRC / "uinput_relay.c"]),
    test("lifecycle: worker start failure (route)", "worker_failure_test.c"),
    test("lifecycle: worker start failure (main)", "worker_start_test.c",
         [p for p in ALL if p.name != "main.c"], runs=(("1",), ("2",), ("3",))),
    test("logs: run.log rotation", "owned_log_test.c", args=(WORK,)),
    test("logs: decoder log cap", "video_log_test.c", args=(WORK,)),
    test("emulator suite: fails on a dead frontend", "emulator_suite_test.py"),
    test("screensavers: settings, inputs, keys", SAVERS / "tests/inputs_test.c", [SAVERS / "tests/fake_gl.c"], setup=saver_setup),
    test("screensavers: settings, inputs, keys (Space)", SAVERS / "tests/inputs_test.c", [SAVERS / "tests/fake_gl.c"],
         ["-DSPACE"], setup=saver_setup),
    saver("Space", ["ss_space.c"]),
    saver("River", ["ss_river.c", "sshost.c"]),
    saver("Aurora", ["ss_aurora.c", "sshost.c"]),
    saver("Topo", ["ss_topo.c", "sshost.c"]),
    test("cluster: reference model", CLUSTER / "test_adapter_model.py"),
    test("cluster: adapter matches the model, threads, faults", CLUSTER / "test_cluster_nav.c", [SRC / "cluster_nav.c"], setup=cluster_setup),
    test("cluster: frontend hooks, off by default", CLUSTER / "hooks_test.c",
         [p for p in ALL if p.name not in ("main.c", "cluster_nav.c")], runs=[(str(i),) for i in range(9)]),
    test("cluster: AppNavi shim", CLUSTER / "shim_test.py"),
    test("whole frontend: start, single copy, stop", "host_smoke_test.py", ALL),
]
# These use the frontend's fixed /tmp paths, so they never overlap.
SERIAL = {"cluster: frontend hooks, off by default", "lifecycle: worker start failure (main)", "whole frontend: start, single copy, stop"}


def run_one(t, root):
    work = root / "".join(c if c.isalnum() else "_" for c in t["name"])
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    began, out = time.monotonic(), ""

    def done(status, text):
        (work / "output.txt").write_text(text)
        return t["name"], status, text, time.monotonic() - began

    try:
        extra = t["setup"](work) if t["setup"] else {}
        srcs = [HERE / s if isinstance(s, str) else s for s in t["sources"]] + extra.get("sources", [])
        exe = work / "test"
        if str(t["source"]).endswith(".c"):
            srcs = [HERE / t["source"], *srcs]
        else:
            exe = work / "genesis_carplay"
        if srcs:
            r = subprocess.run([*CC, *FLAGS, *t["flags"], *extra.get("flags", []), *map(str, srcs), str(STUBS),
                                "-o", str(exe), *LIBS], capture_output=True, text=True)
            if r.returncode:
                return done("fail", r.stderr)
        env = dict(os.environ, **extra.get("env", {}))
        for run in t["runs"]:
            args = [str(work) if a is WORK else str(a) for a in [*t["args"], *extra.get("args", []), *run]]
            cmd = [str(exe), *args]
            if str(t["source"]).endswith(".py"):
                cmd = [sys.executable, str(HERE / t["source"]), str(exe), str(work)]
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=120, env=env, cwd=work)
            out += r.stdout + r.stderr
            if r.returncode == 77:
                return done("skip", out)
            if r.returncode:
                return done("fail", out + f"\nexit status {r.returncode}")
        return done("pass", out)
    except subprocess.TimeoutExpired:
        return done("fail", out + "\ntimed out")
    except subprocess.CalledProcessError as e:
        return done("fail", e.stderr or str(e))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--build", type=Path, help="working directory (default: a temporary one)")
    ap.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    ap.add_argument("-k", metavar="WORD", default="", help="only tests whose name contains WORD")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    tests = [t for t in TESTS if a.k.lower() in t["name"].lower()]
    if a.list:
        print("\n".join(t["name"] for t in tests))
        return 0
    if not tests:
        print("no test matches", file=sys.stderr)
        return 2
    if not shutil.which(CC[0]):
        print(f"no C compiler: {CC[0]} (set CC)", file=sys.stderr)
        return 2
    tmp = None
    if a.build:
        root = a.build.resolve()
        root.mkdir(parents=True, exist_ok=True)
    else:
        tmp = tempfile.TemporaryDirectory(prefix="opendh-host-")
        root = Path(tmp.name)
    counts = {"pass": 0, "fail": 0, "skip": 0}

    def report(result):
        name, status, text, secs = result
        counts[status] += 1
        print(f"{status.upper():4}  {name}  ({secs:.1f} s)", flush=True)
        if status == "fail":
            print("      " + "\n      ".join(text.strip().splitlines()[-25:]), flush=True)
        elif status == "skip":
            print("      " + (text.strip().splitlines() or ["no reason given"])[-1], flush=True)

    with cf.ThreadPoolExecutor(max(1, a.jobs)) as pool:
        for f in cf.as_completed([pool.submit(run_one, t, root) for t in tests if t["name"] not in SERIAL]):
            report(f.result())
    for t in tests:
        if t["name"] in SERIAL:
            report(run_one(t, root))
    print(f"host tests: {counts['pass']} passed, {counts['fail']} failed, {counts['skip']} skipped")
    if tmp:
        tmp.cleanup()
    return 1 if counts["fail"] else 0


if __name__ == "__main__":
    sys.exit(main())
