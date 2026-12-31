# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""The consumer update flow, independent of how the file arrived.

A transport supplies candidate files (USB and SD: a directory; laptop or OTA: a
path).  Each candidate is copied to internal storage, verified there, and only
the internal copy is installed, so the drive can be removed as soon as the copy
is verified.  Nothing on the media is executed and the media is never written.
"""
import glob
import os

from . import lifecycle
from .errors import GdhError, Refused, VerifyFailure
from .messages import explain
from .state import atomic_write, durable_makedirs, fsync_dir, remove_stale_temps
from .util import dumps, host_path, loads, utcnow, version_tuple

MEDIA_SUBDIRS = ("", "OpenDH", "gdh")
# The factory automounter mounts a stick one level below its socket's folder.
DEFAULT_MEDIA = ("/media/front_usb/*", "/media/rear_usb/*", "/media/*")
STATUS_NAME = "update-status.json"
STAGED_NAME = "staged.json"
COPY_CHUNK = 1 << 18


def find_candidates(root, patterns):
    """Every *.gdhb directly on a media root or in its OpenDH/ or gdh/ folder."""
    found = []
    for pat in patterns:
        for d in sorted(glob.glob(host_path(root, pat))):
            for sub in MEDIA_SUBDIRS:
                for p in sorted(glob.glob(os.path.join(d, sub, "*.gdhb"))):
                    if os.path.isfile(p) and p not in found:
                        found.append(p)
    return found


class Status(object):
    """update-status.json: what an on-screen UI (or a test) polls."""

    def __init__(self, store, path=None, echo=None):
        self.store = store
        self.path = path
        self.echo = echo
        self.data = {"schema": 1, "started": utcnow(), "phase": "starting", "percent": 0,
                     "safe_to_remove": False, "done": False, "ok": None}

    def set(self, phase, percent=None, **more):
        self.data["phase"] = phase
        if percent is not None:
            self.data["percent"] = percent
        self.data.update(more)
        self.data["updated"] = utcnow()
        if self.path:
            d = os.path.dirname(self.path)
            if not os.path.isdir(d):
                os.makedirs(d)
            tmp = self.path + ".tmp"
            f = open(tmp, "wb")
            try:
                f.write(dumps(self.data))
            finally:
                f.close()
            os.rename(tmp, self.path)
        if self.echo:
            self.echo("[%3d%%] %s%s" % (self.data["percent"], phase,
                                       "  (you can remove the drive)"
                                       if more.get("safe_to_remove") else ""))

    def fail(self, reason, detail, safe_to_remove=True):
        info = explain(reason)
        self.set("failed", done=True, ok=False, safe_to_remove=safe_to_remove, detail=detail, **info)
        return info


def unfinished(store, path):
    """The last status when it promises a result that can no longer arrive."""
    try:
        f = open(path, "rb")
    except IOError:
        return None
    try:
        try:
            data = loads(f.read().decode("utf-8", "replace"))
        except ValueError:
            return None
    finally:
        f.close()
    if not isinstance(data, dict):
        return None
    lost = data.get("phase") == "restart-to-install" and read_staged(store) is None
    return data if lost or not data.get("done") else None


def selection(bundle):
    return dict((c["id"], c["version"]) for c in bundle.manifest["components"])


def close_interrupted(store, path, echo=None):
    """Give an update cut off by a restart its result.  Run at start-up, after
    recovery: what is installed now decides, not the phase that was reached."""
    data = unfinished(store, path)
    if data is None:
        return
    status = Status(store, path, echo)
    status.data.update(data)
    state = store.read_state() or {"components": {}}
    want = (data.get("bundle"), data.get("version"))
    required = data.get("selected_versions")
    have = state["components"]

    def matches(cid, version):
        c = have.get(cid, {})
        return (c.get("bundle_id"), c.get("bundle_version")) == want and c.get("version") == version

    verified = False
    if (None not in want and isinstance(required, dict) and required and
            all(matches(cid, version) for cid, version in required.items())):
        # Same-version repair does not change the records. Verify the actual
        # destinations after a cut, including overwritten or missing modes.
        from . import txn
        selected = {"components": dict((cid, have[cid]) for cid in required)}
        try:
            verified = not txn.installed_integrity(store, selected, modes=True)
        except (GdhError, ValueError, OSError, IOError, KeyError, TypeError):
            verified = False
    if verified:
        status.set("installed", 100, done=True, ok=True, safe_to_remove=True,
                   pending=bool(state.get("pending")))
    else:
        status.fail("update-interrupted", "interrupted while %s" % data.get("phase"))


def copy_to_inbox(store, source, index, status, base, span):
    """Copy one candidate to internal storage; returns the local path."""
    inbox = store.p("inbox")
    durable_makedirs(inbox)
    dest = os.path.join(inbox, "%d.gdhb" % index)
    try:
        size = os.path.getsize(source)
    except OSError as e:
        raise Refused("cannot read %s: %s" % (source, e), "media-removed")
    vfs = os.statvfs(inbox)
    free = vfs.f_bavail * vfs.f_frsize
    if size + lifecycle.SPACE_MARGIN > free:
        raise Refused("not enough space to copy the update: need %d KiB, %d KiB free"
                      % (size // 1024 + 1, free // 1024), "insufficient-storage")
    done = 0
    try:
        src = open(source, "rb")
        try:
            out = open(dest, "wb")
            try:
                while True:
                    chunk = src.read(COPY_CHUNK)
                    if not chunk:
                        break
                    out.write(chunk)
                    done += len(chunk)
                    status.set("copying", base + span * done // max(size, 1))
                out.flush()
                os.fsync(out.fileno())
            finally:
                out.close()
        finally:
            src.close()
    except (IOError, OSError) as e:
        if lifecycle.is_disk_full(e):
            raise Refused("ran out of space while copying the update", "insufficient-storage")
        raise Refused("reading the update failed: %s" % e, "media-removed")
    fsync_dir(inbox)        # a queued update must still find its file after a power cut
    if done != size:
        raise Refused("the update file changed or the drive was removed while copying",
                      "media-removed")
    return dest


def clear_inbox(store):
    clear_staged(store)
    store.remove_tree(store.p("inbox"))


# A change that cannot be made while a factory UI overlay is mounted is recorded
# here and carried out by `gdh boot`, before the guard mounts anything.
def stage(store, action, **more):
    existing = read_staged(store)
    if existing is not None:
        previous = dict(existing)
        previous.pop("time", None)
        if previous == dict(more, action=action):
            return
        raise Refused("another change is waiting for restart")
    doc = dict(more, action=action, time=utcnow())
    # Durable before the user is told to restart: the ignition may go off at once.
    atomic_write(store.p(STAGED_NAME), dumps(doc))


def read_staged(store):
    try:
        f = open(store.p(STAGED_NAME), "rb")
    except IOError:
        return None
    try:
        try:
            return loads(f.read().decode("utf-8", "replace"))
        except ValueError:
            return None
    finally:
        f.close()


def clear_staged(store):
    remove_stale_temps(store.p(STAGED_NAME))
    if os.path.exists(store.p(STAGED_NAME)):
        os.unlink(store.p(STAGED_NAME))
        fsync_dir(store.p())


def select(store, candidates, opener, gate_check, status):
    """Copy and verify every candidate; return the newest usable local bundle.

    `opener(path)` verifies and returns a Bundle; `gate_check(bundle)` raises
    Incompatible for another unit's package.  A drive with one damaged and one
    good file still installs the good one.
    """
    good, errors = [], []
    span = 40 // max(len(candidates), 1)
    for i, source in enumerate(candidates):
        try:
            local = copy_to_inbox(store, source, i, status, i * span, span)
            status.set("verifying", (i + 1) * span)
            bundle = opener(local)
            gate_check(bundle)
            good.append((version_tuple(bundle.manifest["version"]), bundle.manifest["created"],
                         i, bundle, os.path.basename(source)))
        except GdhError as e:
            store.log.log("update candidate %s rejected: %s" % (source, e))
            errors.append(e)
    if not good:
        if errors:
            raise errors[0]
        raise Refused("no update files found", "no-update-found")
    ids = sorted(set(b.manifest["id"] for _v, _c, _i, b, _n in good))
    if len(ids) > 1:
        raise Refused("the drive holds updates for different packages: %s" % ", ".join(ids),
                      "ambiguous-media")
    good.sort(key=lambda g: g[:3])
    return good[-1][3], good[-1][4]
