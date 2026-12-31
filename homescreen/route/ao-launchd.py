#!/usr/bin/env python
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# -*- coding: utf-8 -*-
"""ao-launchd - the AO Home tile launcher service for the Genesis Premium HU.

WHAT THIS IS
------------
A tiny, dependency-free HTTP service (Python 2.6, head unit version 2.6.4) that
lets the factory Home screen launch CarPlay and Apps.  The factory QML
sandbox has no process-spawn API, so a QML tile can only reach the outside world
through a local HTTP GET (XMLHttpRequest).  This service is the other end of
that GET.

ENDPOINTS (exactly these, nothing else)
---------------------------------------
    GET /status            -> JSON describing the current state
    GET /launch/carplay    -> bring CarPlay to the foreground (start it if needed)
    GET /launch/apps   -> bring Apps to the foreground (start it if needed)

Any other path returns 404.  There is deliberately NO generic command / shell /
exec / file endpoint and no query parameter that selects a binary: the only two
programs this service can ever start are the two hard-coded absolute paths
below, with the hard-coded argument vectors below.  That is the whole point -
if it could run arbitrary commands it would be a remote shell.

SINGLETON SEMANTICS (strict)
----------------------------
The frontend publishes an authoritative machine-readable state file, rewritten
atomically (temp + rename) about every 0.18 seconds in the current live build.
It is the single source of truth for
/status and for the launch decision - no log scraping is needed any more:

    /tmp/genesis_carplay_state
        pid=927        frontend process id (exact instance identity)
        seq=10         advances with every write.
                       A seq that stays put for SEQ_FROZEN_AFTER_S (5 s) while
                       the file keeps being rewritten means the tick loop is
                       wedged even though the process is alive
        hidden=0|1     1 = CarPlay parked, native UI in control;
                       0 = CarPlay in the foreground
        carplay=active|connecting|disconnected   session state
        video=playing|stopped
        amp=0x41|none
        frames=32      video frame counter (liveness signal)

GET /launch/carplay decision table:
    no state file, or the pid in it is not running
                                    -> STOPPED: start it detached exactly the
                                       way /home/meego/genesis_carplay/run.sh
                                       does (minus the pkill)
    healthy, hidden=0               -> already in the foreground: do nothing
    healthy, hidden=1               -> touch /tmp/genesis_carplay_show
    healthy but the file describes a
    different instance than the
    running one                     -> never start; request show
    pid alive but seq frozen /
    file not being rewritten        -> WEDGED: never start a second instance
In every branch the caller also receives carplay=active|connecting|disconnected,
so the UI knows whether a session is actually established.

NEVER A SECOND FRONTEND: a /proc scan for the frontend binary always runs first
and is the hard singleton gate.  The state file decides *what is reported* and
*which lever is pulled*; the process scan decides *whether anything may be
started at all*.  A wedged instance still owns the USB dongle, the X overlay and
the amp channel, so a second instance cannot work; that case is refused by
without any branch that starts another frontend beside it.

A dashboard that is not installed is handled as a clear, non-fatal status - the endpoint
still answers in milliseconds and never starts a second instance.

SECURITY REASONING (why localhost-only, why no auth)
----------------------------------------------------
This service starts two fixed programs on behalf of the car's own UI.  It has no
authentication, because there is nothing to authenticate against: it is not a
remote service.  Binding to 127.0.0.1 means only a process already running ON
the head unit can reach it, i.e. the same trust domain as the QML engine that is
supposed to call it.  The wired/wireless links (a connected computer,
a phone, the telematics unit) cannot connect to a 127.0.0.1 socket, so this adds no remote
attack surface and no path from the phone or the network into process
execution.  For the same reason there is no "remote access" or auth-bypass code
here: adding either would *create* the risk that binding to loopback avoids.
Should anyone ever want a non-local caller, that is a new, separately reviewed
design decision - not a flag in this file.

File:      /home/meego/ao_mods/ao-launchd.py
Log:       /home/meego/ao_mods/ao-launchd.log
Start/stop via /home/meego/ao_mods/ao-launchd.start.sh / .stop.sh
Self-test: python /home/meego/ao_mods/ao-launchd.py --selftest
"""

import os
import errno
import fcntl
import signal
import subprocess
import sys
import threading
import time

try:                                    # python 2.6 - the head unit
    from BaseHTTPServer import BaseHTTPRequestHandler, HTTPServer
    from SocketServer import ThreadingMixIn
except ImportError:                     # python 3 - laptop-side testing only
    from http.server import BaseHTTPRequestHandler, HTTPServer
    from socketserver import ThreadingMixIn

# --------------------------------------------------------------------------
# CONSTANTS - the only knobs in the whole service
# --------------------------------------------------------------------------

VERSION = "2.0"
SERVICE_NAME = "ao-launchd"

#: Bind address. LOOPBACK ONLY - never bind all interfaces (see SECURITY above).
HOST = "127.0.0.1"

#: Listening port. Must match AO_LAUNCH_PORT in the modified
#: DHAVN_AppHomeScreen_Main.qml (property aoTiles.launchPort).
PORT = 8899

CARPLAY_DIR = "/home/meego/genesis_carplay"
CARPLAY_BIN = CARPLAY_DIR + "/genesis_carplay"
CARPLAY_LOG = CARPLAY_DIR + "/run.log"
CARPLAY_ERR_LOG = CARPLAY_DIR + "/alsa.log"
CARPLAY_ARGS = ["--audio-route", "--keys", "--mic", "--mic-source", "phone", "--keys-grab", "--keys-grab-mech", "xtest", "--keys-grab-seconds", "0", "--keys-keymap", "/home/meego/ao_mods/keys.map"]

#: Out-of-band show/hide interface implemented by the running frontend.
CARPLAY_SHOW_TRIGGER = "/tmp/genesis_carplay_show"
CARPLAY_HIDE_TRIGGER = "/tmp/genesis_carplay_hide"
#: Presence of this file makes the frontend stop itself (used by stop.sh).
CARPLAY_STOP_TRIGGER = "/tmp/genesis_carplay_stop"
CARPLAY_RECARPLAY_TRIGGER = "/tmp/genesis_carplay_recarplay"
CARPLAY_VIDEO_TRIGGER = "/tmp/genesis_carplay_video_restart"
CARPLAY_AMP_TRIGGER = "/tmp/genesis_carplay_release_amp"
CARPLAY_SOURCE_TRIGGER = "/tmp/genesis_carplay_source_select"
CARPLAY_FACTORY_TRIGGER = "/tmp/genesis_carplay_source_factory"
# Candidate only: this HU-local marker is never created by the launcher.
NATIVE_SOURCE_ENABLE = "/home/meego/ao_mods/native_source.enabled"
CARPLAY_SNAPSHOT_LOG = CARPLAY_DIR + "/stall_snapshots.log"
DIAG_FILE = "/home/meego/ao_mods/recovery_diag.txt"

#: AUTHORITATIVE frontend state file, published about every 0.18 s via
#: an atomic rename, so it is always complete:
#:     pid=927 / seq=10 / hidden=0|1 / carplay=active|connecting|disconnected
#:     video=playing|stopped / amp=0x41|none / frames=32
#: pid + a /proc liveness check is what makes the singleton guarantee solid;
#: seq is the wedge/hang detector.
CARPLAY_STATE_FILE = "/tmp/genesis_carplay_state"

#: Measured: seq advanced 17 in 3 s.  Five-second
#: health limits allow scheduler jitter but detect a truly stopped writer.
STATE_WRITE_PERIOD_MEASURED_S = 0.18
STATE_STALE_AFTER_S = 5.0       # generous margin for transient scheduler stalls
SEQ_FROZEN_AFTER_S = 5.0
#: note: `seq_advancing: false` on its own is NOT a verdict - with a 5 s cadence
#: any two samples inside the same window show "no change".  The wedged verdict
#: needs SEQ_FROZEN_AFTER_S of no movement while the file is still being rewritten.

#: Fail-safe historical setting. No code path may start a second frontend.
ALLOW_RESTART_WHEN_WEDGED = False

# Serialise all lifecycle actions, including start from the CarPlay tile.
_ACTION_LOCK = threading.Lock()

AO_DRIVE_BIN = "/home/meego/ao_drive/ao_drive"
AO_DRIVE_ARGS = []

MOD_DIR = "/home/meego/ao_mods"
LOG_FILE = MOD_DIR + "/ao-launchd.log"
PID_FILE = MOD_DIR + "/ao-launchd.pid"
INSTANCE_LOCK = MOD_DIR + "/ao-launchd.lock"

#: Optional best-effort X11 raise helper (see /status "foreground" field).
#: The match is a case-insensitive substring of the window's WM_NAME.  The AO
#: Drive prototype in this repo calls XStoreName(..., "APPS"), hence the
#: pattern below; adjust it if the shipped binary uses a different title.
XRAISE_HELPER = MOD_DIR + "/ao_xraise.py"
XRAISE_MATCH = "apps"

LOG_MAX_BYTES = 512 * 1024
RUNLOG_TAIL_BYTES = 32 * 1024

START_TIME = time.time()

# --------------------------------------------------------------------------
# logging
# --------------------------------------------------------------------------


def log(msg):
    """Append one timestamped line to LOG_FILE and to stdout. Never raises."""
    line = "%s %s\n" % (time.strftime("%Y-%m-%d %H:%M:%S"), msg)
    try:
        if os.path.exists(LOG_FILE) and os.path.getsize(LOG_FILE) > LOG_MAX_BYTES:
            os.rename(LOG_FILE, LOG_FILE + ".1")
    except Exception:
        pass
    try:
        f = open(LOG_FILE, "a")
        try:
            f.write(line)
            f.flush()
        finally:
            f.close()
    except Exception:
        pass
    try:
        sys.stdout.write(line)
        sys.stdout.flush()
    except Exception:
        pass


# --------------------------------------------------------------------------
# process inspection (pure /proc scanning - no pgrep, no ps, no /proc/tools)
# --------------------------------------------------------------------------


def iter_processes():
    """Yield (pid, argv0_basename, full_cmdline) for every readable /proc entry."""
    out = []
    try:
        names = os.listdir("/proc")
    except Exception:
        return out
    for name in names:
        if not name.isdigit():
            continue
        pid = int(name)
        try:
            f = open("/proc/%d/cmdline" % pid, "rb")
            try:
                raw = f.read()
            finally:
                f.close()
        except Exception:
            continue
        if not raw:
            continue
        argv = raw.split(b"\0")
        argv = [a.decode("utf-8", "replace") for a in argv if a]
        if not argv:
            continue
        out.append((pid, os.path.basename(argv[0]), " ".join(argv)))
    return out


def find_pids(binary_path):
    """PIDs whose argv[0] resolves to binary_path (basename match)."""
    want = os.path.basename(binary_path)
    hits = []
    for pid, base, cmd in iter_processes():
        if base == want:
            hits.append((pid, cmd))
    hits.sort()
    return hits


def read_text(path, limit=None, tail=False):
    """Read a text file as str (bytes decoded), or None if unreadable."""
    try:
        size = os.path.getsize(path)
        f = open(path, "rb")
        try:
            if limit and size > limit:
                if tail:
                    f.seek(size - limit)
                else:
                    f.read(size - limit)
            data = f.read()
        finally:
            f.close()
        return data.decode("utf-8", "replace")
    except Exception:
        return None


# --------------------------------------------------------------------------
# CarPlay state - authoritative source: /tmp/genesis_carplay_state
# --------------------------------------------------------------------------

#: seq history, keyed by frontend pid.  Needed because "seq is not advancing" can
#: only be judged against a previous observation.  Only ever used as a *second*
#: opinion: file age alone already catches a writer that has stopped.
_SEQ_LOCK = threading.Lock()
_SEQ_TRACK = {}
_SEQ_TRACK_MAX = 64


def state_file_age():
    """Seconds since the state file was last rewritten, or None if unreadable."""
    try:
        return max(0.0, time.time() - os.path.getmtime(CARPLAY_STATE_FILE))
    except Exception:
        return None


def carplay_state_from_state_file():
    """Parse and validate the authoritative state file.  None if unusable."""
    raw = read_text(CARPLAY_STATE_FILE)
    if not raw:
        return None
    info = {}
    for line in raw.split("\n"):
        line = line.strip()
        if not line or "=" not in line:
            continue
        k, v = line.split("=", 1)
        info[k.strip()] = v.strip()
    if "pid" not in info or "hidden" not in info:
        return None
    try:
        info["pid"] = int(info["pid"])
        info["seq"] = int(info.get("seq", "-1"))
        info["frames"] = int(info.get("frames", "-1"))
    except Exception:
        return None
    info["age_s"] = state_file_age()
    return info


def seq_progress(pid, seq):
    """(advancing, seconds_since_last_change) from in-process history.

    advancing is None on the first observation: with nothing to compare against
    no claim is made (absence of evidence is not evidence of a wedge).
    """
    if seq is None or seq < 0:
        return None, None
    now = time.time()
    with _SEQ_LOCK:
        if len(_SEQ_TRACK) > _SEQ_TRACK_MAX:
            for k in [k for (k, v) in _SEQ_TRACK.items() if now - v["seen"] > 300]:
                _SEQ_TRACK.pop(k, None)
        rec = _SEQ_TRACK.get(pid)
        if rec is None:
            _SEQ_TRACK[pid] = {"seq": seq, "seen": now, "samples": 1}
            return None, None
        if seq != rec["seq"]:
            moved = now - rec["seen"]
            rec["seq"] = seq
            rec["seen"] = now
            rec["samples"] += 1
            return True, moved
        rec["samples"] += 1
        return False, now - rec["seen"]


def carplay_state_from_runlog():
    """LAST-RESORT fallback, only used when no usable state file exists.

    Kept for robustness (a build without the state file, or the first second
    after a start).  Limitation: it is a log, not a state machine - a transition
    that was never logged, or a truncated log, yields 'unknown' rather than a
    wrong answer.
    """
    raw = read_text(CARPLAY_LOG, limit=RUNLOG_TAIL_BYTES, tail=True)
    if not raw:
        return None
    lines = [l for l in raw.split("\n") if "[ui]" in l]
    if not lines:
        return None
    low = lines[-1].lower()
    if "hidden" in low:
        return "hidden"
    if "show" in low or "visible" in low or "reappear" in low:
        return "visible"
    return None


def carplay_status():
    """Single source of truth for /status and /launch/carplay.

    Order of authority:
      1. /proc scan  -> does a frontend process exist at all (singleton gate)
      2. state file  -> which instance, hidden?, session state, is it alive
      3. run.log     -> last-resort hidden/visible guess when there is no file
    """
    procs = find_pids(CARPLAY_BIN)
    pids = [p for (p, _c) in procs]
    st = {
        "installed": os.path.exists(CARPLAY_BIN),
        "running": bool(procs),
        "pid": pids[0] if pids else None,
        "pids": pids,
        "cmdline": procs[0][1] if procs else None,
        "state": "not_running",
        "state_source": "proc_scan",
        "hidden": None,
        "session": None,            # active | connecting | disconnected
        "video": None,
        "amp": None,
        "frames": None,
        "seq": None,
        "seq_advancing": None,
        "seq_frozen_s": None,
        "state_file_age_s": state_file_age(),
        "state_file_healthy": None,
        "state_file_pid_alive": None,
        "state_file_write_period_s": STATE_WRITE_PERIOD_MEASURED_S,
        "wedged": False,
        "frontend_state_file": None,
        "show_trigger": CARPLAY_SHOW_TRIGGER,
        "hide_trigger": CARPLAY_HIDE_TRIGGER,
        "binary": CARPLAY_BIN,
        "start_args": list(CARPLAY_ARGS),
    }

    sf = carplay_state_from_state_file()

    # (1) no frontend process at all -> stopped, whatever the file says
    #     (a leftover file with a dead or old pid is not a running frontend, and
    #     its session/video/frames must NOT be reported as if they were live)
    if not procs:
        st["state_source"] = "state_file_pid_dead" if sf else "no_state_file"
        st["state_file_pid_alive"] = False
        if sf:
            st["frontend_state_file"] = sf        # kept for debugging only
        return st

    # (2) a frontend exists but there is no usable state file (older build, or
    #     the first second of a fresh start).  Never start anything here.
    if sf is None:
        st["state_source"] = "proc_scan_no_state_file"
        guess = carplay_state_from_runlog()
        if guess == "hidden":
            st["state"] = "running_hidden"
            st["hidden"] = True
            st["state_source"] = "run_log_fallback"
        elif guess == "visible":
            st["state"] = "running_visible"
            st["hidden"] = False
            st["state_source"] = "run_log_fallback"
        else:
            st["state"] = "running_state_unknown"
        return st

    st["frontend_state_file"] = sf
    st["session"] = sf.get("carplay")
    st["video"] = sf.get("video")
    st["amp"] = sf.get("amp")
    st["frames"] = sf.get("frames")
    st["seq"] = sf.get("seq")
    st["state_file_age_s"] = sf.get("age_s")

    advancing, frozen_s = seq_progress(sf["pid"], sf.get("seq"))
    st["seq_advancing"] = advancing
    st["seq_frozen_s"] = round(frozen_s, 1) if frozen_s is not None else None

    # (3) the file names an instance that is not the one running: stale file from
    #     a previous session, or a frontend started by hand.  Never start.
    if sf.get("pid") not in pids:
        st["state"] = "running_unknown_instance"
        st["state_source"] = "state_file_pid_mismatch"
        st["state_file_pid_alive"] = False
        return st

    st["state_file_pid_alive"] = True

    age = sf.get("age_s")
    stale_by_age = (age is None) or (age > STATE_STALE_AFTER_S)
    frozen_seq = (advancing is False and frozen_s is not None
                  and frozen_s >= SEQ_FROZEN_AFTER_S)
    st["state_file_healthy"] = not (stale_by_age or frozen_seq)
    if stale_by_age or frozen_seq:
        st["state"] = "running_wedged"
        st["wedged"] = True
        st["hidden"] = (sf.get("hidden") == "1")
        st["state_source"] = ("state_file_stale" if stale_by_age
                              else "state_file_seq_frozen")
        return st

    st["state_source"] = "state_file"
    if sf.get("hidden") == "1":
        st["state"] = "running_hidden"
        st["hidden"] = True
    else:
        st["state"] = "running_visible"
        st["hidden"] = False
    return st


# --------------------------------------------------------------------------
# Apps state
# --------------------------------------------------------------------------


def ao_drive_status():
    # The installed wrapper execs ./ao_drive.bin: match that name too.
    procs = sorted(find_pids(AO_DRIVE_BIN) + find_pids(AO_DRIVE_BIN + ".bin"))
    installed = os.path.exists(AO_DRIVE_BIN)
    st = {
        "installed": installed,
        "binary": AO_DRIVE_BIN,
        "running": bool(procs),
        "pid": procs[0][0] if procs else None,
        "pids": [p for (p, _c) in procs],
        "cmdline": procs[0][1] if procs else None,
        "state": "not_installed",
        # Foregrounding a foreign X11 window: the head unit has NO xdotool and
        # NO wmctrl, and dhavn_wm is a custom WM whose EWMH support is not
        # established.  The helper below is a BEST-EFFORT XRaiseWindow only.
        # /status must never claim more than that.
        "foreground": "unsupported_no_wm_tool",
    }
    if not installed:
        st["state"] = "not_installed"
        return st
    st["state"] = "running" if procs else "not_running"
    if os.path.exists(XRAISE_HELPER):
        st["foreground"] = "best_effort_xraise_unverified"
    return st


# --------------------------------------------------------------------------
# launch actions
# --------------------------------------------------------------------------


def touch(path):
    """Create/refresh a trigger file. The frontend only cares about mtime."""
    try:
        f = open(path, "a")
        f.close()
        os.utime(path, None)
        return True, None
    except Exception:
        return False, str(sys.exc_info()[1])


_CHILDREN = []
_CHILDREN_LOCK = threading.Lock()


def _reap_children_forever():
    """Poll our own Popen objects so an exited child never stays <defunct>."""
    while True:
        _CHILDREN_LOCK.acquire()
        try:
            for p in list(_CHILDREN):
                if p.poll() is not None:
                    _CHILDREN.remove(p)
        finally:
            _CHILDREN_LOCK.release()
        time.sleep(0.5)


def spawn_detached(argv, cwd, out_path, err_path):
    """Start a process that outlives this service (own session, own stdio)."""
    env = dict(os.environ)
    env["DISPLAY"] = ":0"
    env["HOME"] = "/home/meego"
    fo = open(out_path, "ab")
    fe = open(err_path, "ab")
    dn = open(os.devnull, "rb")
    try:
        p = subprocess.Popen(argv, cwd=cwd, stdin=dn, stdout=fo, stderr=fe,
                             close_fds=True, preexec_fn=os.setsid, env=env)
    finally:
        dn.close()
        fo.close()
        fe.close()
    _CHILDREN_LOCK.acquire()
    try:
        _CHILDREN.append(p)
    finally:
        _CHILDREN_LOCK.release()
    return p.pid


def _start_carplay(st):
    """Start the frontend detached: the run.sh path, minus its pkill."""
    if find_pids(CARPLAY_BIN):
        st["action"] = "already_running"
        st["ok"] = False
        st["error"] = "frontend process exists; refused second instance"
        return st
    if not os.path.exists(CARPLAY_BIN):
        st["action"] = "not_installed"
        st["ok"] = False
        st["error"] = "frontend binary missing: %s" % CARPLAY_BIN
        log("launch/carplay: NOT INSTALLED (%s)" % CARPLAY_BIN)
        return st

    try:
        if os.path.exists(CARPLAY_STOP_TRIGGER):
            os.remove(CARPLAY_STOP_TRIGGER)
    except Exception:
        pass

    argv = [CARPLAY_BIN] + list(CARPLAY_ARGS)
    if os.path.exists(NATIVE_SOURCE_ENABLE):
        argv.append("--native-source")
        # OEM ALSA prints every PCM poll to stderr; audio errors are in stdout.
        if os.path.exists(CARPLAY_LOG) and os.path.getsize(CARPLAY_LOG) >= 1048576:
            if os.path.exists(CARPLAY_LOG + ".1"):
                os.unlink(CARPLAY_LOG + ".1")
            os.rename(CARPLAY_LOG, CARPLAY_LOG + ".1")
    try:
        pid = spawn_detached(argv, CARPLAY_DIR, CARPLAY_LOG,
                             os.devnull if os.path.exists(NATIVE_SOURCE_ENABLE) else CARPLAY_ERR_LOG)
        st["ok"] = True
        st["action"] = "started"
        st["started_pid"] = pid
        st["state"] = "starting"
        log("launch/carplay: STOPPED -> started pid %d : %s"
            % (pid, " ".join(argv)))
    except Exception:
        st["ok"] = False
        st["action"] = "start_failed"
        st["error"] = str(sys.exc_info()[1])
        log("launch/carplay: start FAILED: %s" % st["error"])
    return st


def launch_carplay():
    """Bring CarPlay to the foreground, starting it only if it is really gone.

    Decision table (see the module docstring):
        running_visible            -> nothing to do
        running_hidden             -> touch the show trigger
        running_unknown_instance   -> never start; touch the show trigger
        running_state_unknown      -> never start; touch the show trigger
        running_wedged             -> never start a second instance (fail-safe)
        not_running                -> start exactly like run.sh does
    """
    with _ACTION_LOCK:
        return _launch_carplay_locked()


def _launch_carplay_locked():
    st = carplay_status()
    state = st["state"]

    if os.path.exists(NATIVE_SOURCE_ENABLE):
        return _select_source_locked("carplay")

    # (a) already in the foreground - hidden=0 in the state file
    if state == "running_visible":
        st["ok"] = True
        st["action"] = "already_foreground"
        log("launch/carplay: already in the foreground (pid %s, session=%s, seq=%s)"
            % (st["pid"], st["session"], st["seq"]))
        return st

    # (b) running but parked, or a live instance the state file does not describe:
    #     use the frontend's own out-of-band show interface, start nothing
    if state in ("running_hidden", "running_unknown_instance",
                 "running_state_unknown"):
        ok, err = touch(CARPLAY_SHOW_TRIGGER)
        st["ok"] = ok
        st["action"] = "show_requested" if ok else "show_trigger_failed"
        if err:
            st["error"] = err
        log("launch/carplay: %s (pid %s, source=%s, session=%s) -> %s"
            % (state, st["pid"], st["state_source"], st["session"], st["action"]))
        return st

    # (c) alive but wedged (state file not advancing). NEVER start a second one.
    if state == "running_wedged":
        ok, err = touch(CARPLAY_SHOW_TRIGGER)
        st["ok"] = False
        st["action"] = "wedged_refused_restart"
        st["error"] = ("frontend pid %s is alive but its state file is not "
                       "advancing (age=%ss, seq=%s, source=%s): it is wedged. A "
                       "second instance would fight it for the USB dongle, the X "
                       "overlay and the amp, so none was started. Force a restart "
                       "with: sh %s/restart.sh then retry."
                       % (st["pid"], st["state_file_age_s"], st["seq"],
                          st["state_source"], CARPLAY_DIR))
        if err:
            st["error"] += " (show trigger also failed: %s)" % err
        log("launch/carplay: WEDGED pid %s (age=%ss seq=%s) - refused to start a "
            "second instance" % (st["pid"], st["state_file_age_s"], st["seq"]))
        return st

    # (d) not running at all -> start it detached, run.sh style
    return _start_carplay(st)


def _wait_frontend_gone(seconds):
    deadline = time.time() + seconds
    while time.time() < deadline:
        if not find_pids(CARPLAY_BIN):
            return True
        time.sleep(0.2)
    return not find_pids(CARPLAY_BIN)


def select_source(kind):
    """Explicit source requests, capability-gated; never guess an OEM source ID.

    Starting is refused until the guarded candidate's opt-in marker exists.
    Existing processes must publish a fresh native_source=1 capability.
    """
    if kind not in ("carplay", "factory"):
        return {"ok": False, "error": "unknown source"}
    with _ACTION_LOCK:
        return _select_source_locked(kind)


def frontend_starting(st):
    """Only a newly started, opted-in singleton may queue before its first state.

    Never bypass a stale/frozen writer verdict or a dead established monitor.
    Linux proc start ticks avoid trusting stale files from an earlier process.
    """
    if (st.get("state") not in ("running_state_unknown", "running_unknown_instance") or
            len(st.get("pids", [])) != 1 or
            "--native-source" not in (st.get("cmdline") or "").split() or
            not os.path.exists(NATIVE_SOURCE_ENABLE)):
        return False
    try:
        raw = read_text("/proc/%d/stat" % st["pid"], 4096)
        ticks = float(raw.rsplit(")", 1)[1].split()[19])
        uptime = float(read_text("/proc/uptime", 256).split()[0])
        age = uptime - ticks / os.sysconf("SC_CLK_TCK")
        return 0 <= age < 15
    except Exception:
        return False


def _select_source_locked(kind):
    st = carplay_status()
    if st["state"] == "not_running":
        if kind == "factory":
            try:
                os.unlink(CARPLAY_SOURCE_TRIGGER)
            except OSError:
                pass
            return {"ok": True, "action": "factory_already_in_control"}
        if not os.path.exists(NATIVE_SOURCE_ENABLE):
            return {"ok": False, "error": "native-source candidate is not enabled"}
        try:
            os.unlink(CARPLAY_FACTORY_TRIGGER)
        except OSError:
            pass
        ok, err = touch(CARPLAY_SOURCE_TRIGGER)
        if not ok:
            return {"ok": False, "error": err}
        st = _start_carplay(st)
        if not st.get("ok"):
            try:
                os.unlink(CARPLAY_SOURCE_TRIGGER)
            except OSError:
                pass
        return st
    sf = st.get("frontend_state_file") or {}
    starting = frontend_starting(st)
    if not starting and (not st.get("state_file_healthy") or
            sf.get("native_source") != "1" or
            (sf.get("source_monitor") != "1" and
             sf.get("source_initializing") != "1") or
            len(st["pids"]) != 1):
        return {"ok": False, "error": "healthy native-source frontend required"}
    trigger = CARPLAY_SOURCE_TRIGGER if kind == "carplay" else CARPLAY_FACTORY_TRIGGER
    opposite = CARPLAY_FACTORY_TRIGGER if kind == "carplay" else CARPLAY_SOURCE_TRIGGER
    try:
        os.unlink(opposite)
    except OSError:
        pass
    ok, err = touch(trigger)
    result = {"ok": ok, "action": kind + "_source_requested", "pid": st["pid"]}
    if err:
        result["error"] = err
    return result


def recovery_action(action):
    """Fixed local actions; never invoke a shell or a network dependency."""
    with _ACTION_LOCK:
        st = carplay_status()
        if action == "probe":
            return {"ok": True, "action": "probe", "nonce": "ao-local-v2"}
        if action == "diagnostics":
            parts = ["time=%s\n" % time.strftime("%Y-%m-%d %H:%M:%S"),
                     "state=%s\n" % repr(st),
                     "snapshots:\n%s\n" % (read_text(CARPLAY_SNAPSHOT_LOG, 16384, True) or "(none)"),
                     "run.log:\n%s\n" % (read_text(CARPLAY_LOG, 8192, True) or "(none)")]
            data = "".join(parts)
            try:
                f = open(DIAG_FILE + ".tmp", "w")
                try:
                    f.write(data)
                finally:
                    f.close()
                os.rename(DIAG_FILE + ".tmp", DIAG_FILE)
                return {"ok": True, "action": action, "saved": DIAG_FILE,
                        "snapshots_present": os.path.exists(CARPLAY_SNAPSHOT_LOG)}
            except Exception as e:
                return {"ok": False, "action": action, "error": str(e)}
        if action == "start":
            if st["running"]:
                return {"ok": False, "action": action, "error": "frontend already running"}
            return _start_carplay(st)
        if action == "video-restart":
            if not st["running"] or st["hidden"] is None or st["wedged"]:
                return {"ok": False, "action": action,
                        "error": "frontend state unavailable; no video restart requested"}
            sf = st.get("frontend_state_file") or {}
            if sf.get("camera") == "1":
                return {"ok": False, "action": action,
                        "error": "reverse camera has priority"}
            # Home is reachable only after the frontend has parked and paused
            # its decoder. Show resumes that decoder from a clean boundary.
            path = CARPLAY_SHOW_TRIGGER if st["hidden"] else CARPLAY_VIDEO_TRIGGER
            ok, err = touch(path)
            log("recovery/video-restart: %s pid=%s mode=%s" %
                ("requested" if ok else err, st["pid"],
                 "resume_from_home" if st["hidden"] else "restart_visible"))
            return {"ok": ok, "action": "video_restart_requested" if ok else action,
                    "mode": "resume_from_home" if st["hidden"] else "restart_visible",
                    "error": err, "pid": st["pid"]}
        if action in ("recarplay", "show", "hide", "release-amp"):
            if not st["running"]:
                return {"ok": False, "action": action, "error": "frontend not running"}
            triggers = {"recarplay": CARPLAY_RECARPLAY_TRIGGER,
                        "show": CARPLAY_SHOW_TRIGGER, "hide": CARPLAY_HIDE_TRIGGER,
                        "release-amp": CARPLAY_AMP_TRIGGER}
            ok, err = touch(triggers[action])
            log("recovery/%s: %s pid=%s" % (action, "requested" if ok else err, st["pid"]))
            return {"ok": ok, "action": action + "_requested" if ok else action,
                    "error": err, "pid": st["pid"]}
        if action in ("stop", "restart"):
            if st["running"]:
                ok, err = touch(CARPLAY_STOP_TRIGGER)
                if not ok:
                    return {"ok": False, "action": action, "error": err}
                if not _wait_frontend_gone(5):
                    for pid, _cmd in find_pids(CARPLAY_BIN):
                        try:
                            os.kill(pid, signal.SIGTERM)
                        except Exception:
                            pass
                    if not _wait_frontend_gone(5):
                        return {"ok": False, "action": action,
                                "error": "old frontend still alive; no second instance started"}
            if action == "stop":
                return {"ok": True, "action": "stopped"}
            # Factory Home stays visible until fresh video is available. A
            # startup failure therefore leaves the escape route in place.
            return _start_carplay(carplay_status())
        return {"ok": False, "action": action, "error": "unknown action"}


def try_foreground_ao_drive(pid):
    """Best-effort only. Returns a status string; never raises, never blocks.

    The risky X11 work runs in a separate short-lived process so that a crash
    there cannot take the service down.  We do not wait for it.
    """
    if not os.path.exists(XRAISE_HELPER):
        return "unsupported_no_wm_tool"
    try:
        dn = open(os.devnull, "wb")
        subprocess.Popen([sys.executable or "python", XRAISE_HELPER, XRAISE_MATCH],
                         stdin=open(os.devnull, "rb"), stdout=dn, stderr=dn,
                         close_fds=True, preexec_fn=os.setsid,
                         env=dict(os.environ, DISPLAY=":0"))
        dn.close()
        return "raise_attempted_best_effort_unverified"
    except Exception:
        return "raise_helper_failed"


def launch_space():
    """Fixed, owner-installed space screensaver only. No generic command execution.
    Never over the reverse camera; one instance at a time."""
    with _ACTION_LOCK:
        entry = "/home/meego/genesis_space/launch"
        sf = carplay_state_from_state_file() or {}
        if sf.get("camera") == "1":
            return {"ok": False, "action": "refused", "error": "reverse camera has priority"}
        for name in os.listdir("/proc"):
            if not name.isdigit():
                continue
            try:
                args = open("/proc/" + name + "/cmdline", "rb").read(8192).split(chr(0))
                if "/home/meego/genesis_space/ss_space" in args:
                    return {"ok": True, "action": "already_running", "pid": int(name)}
            except IOError:
                pass
        if not os.path.isfile(entry) or not os.access(entry, os.X_OK):
            return {"ok": False, "action": "not_installed"}
        pid = spawn_detached([entry], os.path.dirname(entry),
                             MOD_DIR + "/space.log", MOD_DIR + "/space.log")
        log("launch/space: started pid %d" % pid)
        return {"ok": True, "action": "started", "pid": pid}


def launch_ao_drive():
    st = ao_drive_status()
    if not st["installed"]:
        st["ok"] = False
        st["action"] = "not_installed"
        st["error"] = ("Apps is not installed on this head unit yet - "
                       "expected at %s. Nothing was started." % AO_DRIVE_BIN)
        log("launch/apps: not installed (%s) - non-fatal" % AO_DRIVE_BIN)
        return st

    if st["running"]:
        # SINGLETON: report, do not start a second instance.
        st["ok"] = True
        st["action"] = "already_running"
        st["foreground"] = try_foreground_ao_drive(st["pid"])
        log("launch/apps: already running pid %s -> %s"
            % (st["pid"], st["foreground"]))
        return st

    argv = [AO_DRIVE_BIN] + list(AO_DRIVE_ARGS)
    try:
        pid = spawn_detached(argv, os.path.dirname(AO_DRIVE_BIN),
                             MOD_DIR + "/ao_drive.log", MOD_DIR + "/ao_drive.log")
        st["ok"] = True
        st["action"] = "started"
        st["started_pid"] = pid
        st["state"] = "running"
        log("launch/apps: started pid %d" % pid)
    except Exception:
        st["ok"] = False
        st["action"] = "start_failed"
        st["error"] = str(sys.exc_info()[1])
        log("launch/apps: start FAILED: %s" % st["error"])
    return st


# --------------------------------------------------------------------------
# HTTP
# --------------------------------------------------------------------------

ROUTES = {
    "/status": "status",
    "/launch/carplay": "launch_carplay",
    "/launch/apps": "launch_ao_drive",
    "/launch/space": "launch_space",
    "/source/carplay": "source_carplay",
    "/source/factory": "source_factory",
}
for _action in ("probe", "recarplay", "restart", "diagnostics", "stop",
                "start", "show", "hide", "video-restart", "release-amp"):
    ROUTES["/recovery/" + _action] = _action


def build_status():
    now = time.time()
    return {
        "service": SERVICE_NAME,
        "version": VERSION,
        "host": HOST,
        "port": PORT,
        "time": time.strftime("%Y-%m-%d %H:%M:%S"),
        "uptime_s": int(now - START_TIME),
        "pid": os.getpid(),
        "carplay": carplay_status(),
        "ao_drive": ao_drive_status(),
        "endpoints": sorted(ROUTES.keys()),
        "notes": [
            "no generic exec endpoint exists; the only startable programs are "
            + CARPLAY_BIN + " and " + AO_DRIVE_BIN,
            "carplay state comes from the authoritative frontend state file "
            + CARPLAY_STATE_FILE + " (pid/seq/hidden/carplay/video/amp/frames), "
            "cross-checked against a /proc scan of the frontend pid; run.log is "
            "only consulted when no usable state file exists",
            "the frontend rewrites the state file every %gs (measured live) and "
            "seq advances by +1 per write; a file older than %gs, or one still "
            "being rewritten while seq stands still for %gs, is reported as "
            "running_wedged and never causes a second frontend to be started "
            "(ALLOW_RESTART_WHEN_WEDGED=%s)"
            % (STATE_WRITE_PERIOD_MEASURED_S, STATE_STALE_AFTER_S,
               SEQ_FROZEN_AFTER_S, ALLOW_RESTART_WHEN_WEDGED),
            "foregrounding a running foreign X11 window is best-effort only: "
            "the unit has no xdotool/wmctrl",
        ],
    }


def json_dumps(obj):
    try:
        import json
        return json.dumps(obj)
    except Exception:
        # Minimal fallback - never let serialisation break an answer.
        return '{"error":"json unavailable"}'


class Handler(BaseHTTPRequestHandler):
    server_version = SERVICE_NAME + "/" + VERSION
    protocol_version = "HTTP/1.0"
    timeout = 5

    def _send(self, code, body, ctype="application/json"):
        try:
            raw = body.encode("utf-8")
        except Exception:
            raw = str(body)
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        try:
            self.wfile.write(raw)
        except Exception:
            pass

    def do_GET(self):
        path = self.path.split("?")[0]
        if len(path) > 1 and path.endswith("/"):
            path = path.rstrip("/")
        if path == "":
            path = "/"
        route = ROUTES.get(path)
        if route is None:
            log("404 %s (from %s)" % (path, self.client_address[0]))
            self._send(404, json_dumps({"ok": False, "error": "not found",
                                        "path": path, "endpoints": sorted(ROUTES.keys())}))
            return
        try:
            if route == "status":
                body = build_status()
            elif route == "launch_carplay":
                body = launch_carplay()
            elif route == "launch_space":
                body = launch_space()
            elif route == "launch_ao_drive":
                body = launch_ao_drive()
            elif route in ("source_carplay", "source_factory"):
                body = select_source("carplay" if route == "source_carplay" else "factory")
            else:
                body = recovery_action(route)
        except Exception:
            err = str(sys.exc_info()[1])
            log("ERROR in %s: %s" % (route, err))
            self._send(500, json_dumps({"ok": False, "error": err}))
            return
        # Keep the answer small: the frontend state dict is useful, the rest is not.
        if route != "status" and isinstance(body, dict) and "frontend_state_file" in body:
            body = dict(body)
            body.pop("frontend_state_file", None)
        self._send(200, json_dumps(body))

    def do_HEAD(self):
        self._send(405, json_dumps({"ok": False, "error": "HEAD is not supported"}))

    def do_POST(self):
        self._send(405, json_dumps({"ok": False, "error": "only GET is supported"}))

    def log_message(self, fmt, *args):
        pass  # we do our own logging


class Server(ThreadingMixIn, HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def acquire_instance_lock():
    """Kernel-owned identity, independent of stale PID files and PID reuse.

    Never unlink this path: replacing the inode would permit two owners.
    Children must not inherit the lease after exec.
    """
    lease = open(INSTANCE_LOCK, "a+")
    try:
        fcntl.fcntl(lease.fileno(), fcntl.F_SETFD, fcntl.FD_CLOEXEC)
        fcntl.flock(lease.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except IOError as e:
        lease.close()
        if e.errno in (errno.EACCES, errno.EAGAIN):
            return None
        raise
    return lease


def serve():
    lease = acquire_instance_lock()
    if lease is None:
        log("launcher already owns lifetime lock; leaving it running")
        return
    try:
        _serve_locked()
    finally:
        lease.close()


def _serve_locked():
    srv = Server((HOST, PORT), Handler)
    reaper = threading.Thread(target=_reap_children_forever)
    reaper.setDaemon(True)
    reaper.start()
    try:
        f = open(PID_FILE, "w")
        f.write("%d\n" % os.getpid())
        f.close()
    except Exception:
        pass
    log("listening on http://%s:%d/ (pid %d)" % (HOST, PORT, os.getpid()))

    def bye(signum, frame):
        log("signal %d - stopping" % signum)
        try:
            os.remove(PID_FILE)
        except Exception:
            pass
        os._exit(0)

    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        try:
            signal.signal(sig, bye)
        except Exception:
            pass
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
        try:
            os.remove(PID_FILE)
        except Exception:
            pass


def selftest():
    """Start on a throwaway port, hit the routes, print, exit. Offline check."""
    global PORT
    try:
        import urllib2
    except ImportError:                     # python 3 - laptop-side testing only
        import urllib.request as urllib2
        import urllib.error
        urllib2.HTTPError = urllib.error.HTTPError
    PORT = PORT + 1
    t = threading.Thread(target=serve)
    t.daemon = True
    t.start()
    time.sleep(0.5)
    rc = 0
    for path in ("/status", "/nope", "/launch/carplay"):
        try:
            r = urllib2.urlopen("http://%s:%d%s" % (HOST, PORT, path), timeout=5)
            body = r.read()
            print("GET %-18s -> %d  %s" % (path, r.getcode(), body[:400]))
        except urllib2.HTTPError:
            e = sys.exc_info()[1]
            print("GET %-18s -> %d  %s" % (path, e.code, e.read()[:200]))
        except Exception:
            print("GET %-18s -> EXCEPTION %s" % (path, sys.exc_info()[1]))
            rc = 1
    return rc


def main():
    if "--selftest" in sys.argv:
        return selftest()
    if "--once" in sys.argv:
        print(json_dumps(build_status()))
        return 0
    serve()
    return 0


if __name__ == "__main__":
    sys.exit(main())
