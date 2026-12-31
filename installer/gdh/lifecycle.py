# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Installer lifecycle policy: preflight, health probes, history (2.6/3 compatible).

Nothing here knows how a bundle reached the unit; transports hand `txn` a local
file (see update.py).
"""
import errno
import os
import signal
import subprocess
import time

from .errors import Refused, VerifyFailure
from .util import dumps, host_path, loads, utcnow, version_tuple

#: Free space kept untouched on every filesystem an install writes to.
SPACE_MARGIN = 2 * 1024 * 1024
INODE_MARGIN = 64
#: Unconfirmed boots allowed before a pending update is rolled back.
DEFAULT_MAX_BOOTS = 1
#: Rollback slots kept (the factory snapshot is separate and never pruned).
SLOTS_KEPT = 3
HISTORY = "history.jsonl"
HISTORY_TAIL = 20


# ----------------------------------------------------------------- history

def history(store, event, **fields):
    """Append one durable line to logs/history.jsonl; never fails a transaction."""
    rec = {"time": utcnow(), "event": event}
    rec.update(fields)
    try:
        d = store.p("logs")
        if not os.path.isdir(d):
            os.makedirs(d)
        f = open(os.path.join(d, HISTORY), "ab")
        try:
            f.write(dumps(rec, indent=None).replace(b"\n", b"") + b"\n")
            f.flush()
            os.fsync(f.fileno())
        finally:
            f.close()
    except (IOError, OSError) as e:
        store.log.log("could not append history: %s" % e)


def read_history(store, tail=HISTORY_TAIL):
    p = store.p("logs", HISTORY)
    out = []
    if not os.path.isfile(p):
        return out
    f = open(p, "rb")
    try:
        lines = f.read().split(b"\n")
    finally:
        f.close()
    for line in lines[-(tail + 1):]:
        if not line.strip():
            continue
        try:
            out.append(loads(line))
        except ValueError:
            continue        # a line cut by power loss
    return out[-tail:]


# -------------------------------------------------------- versions and deps

def check_versions(state, comps, allow_downgrade):
    """Refuse unsupported downgrades; returns the list of allowed downgrades."""
    downs = []
    for comp in comps:
        old = state["components"].get(comp["id"])
        if not old:
            continue
        new_v, old_v = version_tuple(comp["version"]), version_tuple(old["version"])
        if new_v >= old_v:
            continue
        floor = old.get("min_downgrade")
        if floor and new_v < version_tuple(floor):
            raise Refused("component %s %s cannot go back to %s: the installed version only "
                          "supports downgrades to %s or newer (uninstall it first)"
                          % (comp["id"], old["version"], comp["version"], floor),
                          "downgrade-unsupported")
        if not allow_downgrade:
            raise Refused("component %s %s is older than the installed %s; a downgrade must be "
                          "requested explicitly (--allow-downgrade)"
                          % (comp["id"], comp["version"], old["version"]), "downgrade")
        downs.append(comp["id"])
    return downs


def check_requires(store, merged, comps):
    """Component requirements and files that must already exist on the unit."""
    for comp in comps:
        deps = comp.get("deps", {})
        for path in deps.get("present", []):
            if not os.path.exists(store.h(path)):
                raise Refused("component %s needs %s, which is not on this unit"
                              % (comp["id"], path), "missing-dependency")
    check_component_graph(merged)


def check_component_graph(components):
    """Every installed record's `requires` must be satisfied by the set itself,
    and no record's `conflicts` may name another member of it."""
    for cid in sorted(components):
        for other_id in components[cid].get("conflicts", []):
            if other_id in components:
                raise Refused("component %s cannot be installed together with %s"
                              % (cid, other_id), "conflict")
        for req in components[cid].get("requires", []):
            other = components.get(req["component"])
            if other is None:
                raise Refused("component %s requires component %s, which would not be installed"
                              % (cid, req["component"]), "missing-dependency")
            want = req.get("min_version")
            if want and version_tuple(other["version"]) < version_tuple(want):
                raise Refused("component %s requires %s %s or newer (%s is %s)"
                              % (cid, req["component"], want, req["component"], other["version"]),
                              "missing-dependency")


# ------------------------------------------------------------------- space

def _existing_parent(path):
    while path and not os.path.exists(path):
        parent = os.path.dirname(path)
        if parent == path:
            break
        path = parent
    return path


def _size(store, abspath):
    try:
        return os.path.getsize(store.h(abspath))
    except OSError:
        return 0


def space_needs(store, plan, sizes):
    """{st_dev: {"path", "bytes", "files"}} peak extra usage of this install.

    `sizes` maps a plan entry's absolute path to its new size.  Peak = staged
    copy + written copy, plus backups of what is replaced (rollback slot, and
    the factory snapshot for paths not yet recorded).
    """
    needs = {}

    def add(hostpath, nbytes, nfiles):
        probe = _existing_parent(hostpath)
        dev = os.stat(probe).st_dev
        n = needs.setdefault(dev, {"path": probe, "bytes": 0, "files": 0})
        n["bytes"] += nbytes
        n["files"] += nfiles

    state_dir = store.p()
    block = 4096

    def rounded(n):
        return (n // block + 1) * block

    recorded = store.factory_index()["paths"]
    for e in plan["entries"] + plan["hooks"]:
        new = rounded(sizes.get(e["abs"], 0))
        add(state_dir, new, 1)                              # staging
        add(store.h(e["abs"]), new, 2)                      # destination + temp
    tracked = [e["abs"] for e in plan["entries"] + plan["hooks"]] \
        + plan["removals"] + plan.get("state_removals", [])
    for ap in sorted(set(tracked)):
        old = _size(store, ap)
        if old:
            add(state_dir, rounded(old), 1)                 # rollback slot
            add(store.h(ap), rounded(old), 1)               # room to restore
    for ap, copy in plan["factory"].items():
        if copy and ap not in recorded and _size(store, ap):
            add(state_dir, rounded(_size(store, ap)), 1)
    return needs


def check_writable(store, plan):
    """Refuse before the first write when a destination cannot be written.

    Files are replaced by rename, so the nearest existing directory must be
    writable and searchable; this also catches a read-only filesystem.
    """
    paths = [e["abs"] for e in plan["entries"] + plan["hooks"]] + plan["removals"]
    for ap in sorted(set(paths)):
        parent = _existing_parent(os.path.dirname(store.h(ap)))
        if not os.path.isdir(parent) or not os.access(parent, os.W_OK | os.X_OK):
            raise Refused("cannot write %s: %s is not writable by this user" % (ap, parent),
                          "not-writable")


def check_space(store, plan, sizes):
    needs = space_needs(store, plan, sizes)
    report = []
    for n in needs.values():
        vfs = os.statvfs(n["path"])
        free = vfs.f_bavail * vfs.f_frsize
        need = n["bytes"] + SPACE_MARGIN
        report.append({"path": n["path"], "need": need, "free": free})
        if need > free:
            raise Refused("not enough space near %s: need %d KiB, %d KiB free"
                          % (n["path"], need // 1024 + 1, free // 1024), "insufficient-storage")
        if vfs.f_files and vfs.f_favail < n["files"] + INODE_MARGIN:
            raise Refused("not enough free inodes near %s" % n["path"], "insufficient-storage")
    return report


def is_disk_full(exc):
    return getattr(exc, "errno", None) in (errno.ENOSPC, errno.EDQUOT)


# ------------------------------------------------------------------- health

def run_probe(store, probe, logpath=None):
    """Run one signed health executable; returns (ok, message)."""
    path = store.h(probe["exec"])
    timeout = probe.get("timeout_s", 20)
    out = open(logpath or os.devnull, "ab")
    try:
        try:
            proc = subprocess.Popen([path] + [str(a) for a in probe.get("args", [])],
                                    cwd=os.path.dirname(path), stdin=open(os.devnull, "rb"),
                                    stdout=out, stderr=subprocess.STDOUT, preexec_fn=os.setsid,
                                    close_fds=True)
        except (OSError, ValueError) as e:
            return False, "could not start: %s" % e
        end = time.time() + timeout
        while proc.poll() is None:
            if time.time() > end:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except OSError:
                    pass
                proc.wait()
                return False, "timed out after %s s" % timeout
            time.sleep(0.05)
        if proc.returncode != 0:
            return False, "exit status %d" % proc.returncode
        return True, "ok"
    finally:
        out.close()


def run_health(store, components, when):
    """Run every probe of `when`; returns [(component, probe id, message)] failures."""
    failures = []
    logdir = store.p("logs")
    if not os.path.isdir(logdir):
        os.makedirs(logdir)
    for cid in sorted(components):
        for probe in components[cid].get("health", []):
            if probe.get("when", "boot") != when:
                continue
            want = components[cid]["files"].get(probe["exec"]) \
                or components[cid]["hooks"].get(probe["exec"])
            if not want or store.file_hash(probe["exec"]) != want["sha256"]:
                failures.append((cid, probe["id"], "probe is missing or was modified"))
                continue
            ok, msg = run_probe(store, probe, os.path.join(logdir, "health-%s.log" % cid))
            store.log.log("health %s/%s (%s): %s" % (cid, probe["id"], when, msg))
            if not ok:
                failures.append((cid, probe["id"], msg))
    return failures


def has_boot_probe(components):
    for c in components.values():
        for probe in c.get("health", []):
            if probe.get("when", "boot") == "boot":
                return True
    return False


def describe_failures(failures):
    return "; ".join("%s/%s: %s" % f for f in failures)


def mounted_overlay(store, prefixes):
    """True when a factory UI overlay is currently bind-mounted."""
    try:
        f = open(store.h("/proc/mounts"))
    except IOError:
        return False
    try:
        for entry in f:
            fields = entry.split()
            if len(fields) > 1 and fields[1].startswith(prefixes):
                return True
    finally:
        f.close()
    return False


def raise_health(failures):
    raise VerifyFailure("health check failed (%s)" % describe_failures(failures), "health-failed")
