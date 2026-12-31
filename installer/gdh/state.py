# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""On-target state under <root>/home/meego/.gdh: state.json, factory snapshot, slots.

Every write in this module is temp-in-same-dir + fsync + rename (+ directory fsync).
Backups are keyed by the absolute path with "/" replaced by "%2F" (policy.py forbids
"%" in destination paths, so keys cannot collide).
"""
import binascii
import errno
import glob
import os
import shutil
import stat

try:
    import fcntl
    _HAVE_FCNTL = True
except ImportError:  # fcntl is POSIX-only; native Windows has no such module.
    fcntl = None
    _HAVE_FCNTL = False
    import msvcrt

from .errors import Refused, VerifyFailure
from .sha import sha256_file
from .util import dumps, host_path, loads, stamp

STATE_REL = "/home/meego/.gdh"


def pathkey(abspath):
    return abspath.replace("/", "%2F")


def unkey(key):
    return key.replace("%2F", "/")


def fsync_dir(path):
    """Publish a directory's own entries (a create, rename or unlink inside it).

    Native Windows has no portable way to do this: CreateFile needs the
    FILE_FLAG_BACKUP_SEMANTICS flag to open a directory handle at all, which
    Python's os.open() has no way to pass, so plain os.open(path, O_RDONLY)
    raises PermissionError there. NTFS journals its own metadata (renames,
    unlinks, directory entries) ahead of the write, so the directory entry
    survives a crash without an explicit fsync; only the file's own content
    needs the fsync this module already does before the rename.
    """
    if not _HAVE_FCNTL:
        return
    fd = os.open(path, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def durable_makedirs(path, mode=0o755):
    """Publish each new directory before putting journaled files inside it."""
    if os.path.isdir(path):
        return
    parent = os.path.dirname(path) or "."
    durable_makedirs(parent)
    try:
        os.mkdir(path, mode)
    except OSError as exc:
        if exc.errno != errno.EEXIST or not os.path.isdir(path):
            raise
    fsync_dir(parent)


def _open_temp(path, mode):
    """Create a random, exclusive temp file next to `path`; return (tmp, fd)."""
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0)
    for _ in range(20):
        tmp = "%s.gdh-tmp-%s" % (path, binascii.hexlify(os.urandom(6)).decode("ascii"))
        try:
            fd = os.open(tmp, flags, mode)
        except OSError as exc:
            if exc.errno == errno.EEXIST:
                continue
            raise
        return tmp, fd
    raise VerifyFailure("could not create a temporary file for %s" % path)


def remove_stale_temps(path):
    for tmp in glob.glob(path + ".gdh-tmp-*"):
        try:
            os.remove(tmp)
        except OSError:
            pass




def atomic_write(path, data, mode=None):
    """Write bytes to `path` via an exclusive random temp file in the same dir."""
    tmp, fd = _open_temp(path, mode if mode is not None else 0o644)
    try:
        f = os.fdopen(fd, "wb")
        try:
            f.write(data)
            f.flush()
            if mode is not None:
                os.fchmod(f.fileno(), mode)
            os.fsync(f.fileno())
        finally:
            f.close()
        os.rename(tmp, path)
    except Exception:
        try:
            os.remove(tmp)
        except OSError:
            pass
        raise
    fsync_dir(os.path.dirname(path) or ".")


def atomic_copy(src, dst, mode=None):
    with open(src, "rb") as source:
        tmp, fd = _open_temp(dst, mode if mode is not None else 0o644)
        try:
            with os.fdopen(fd, "wb") as dest:
                while True:
                    chunk = source.read(1 << 20)
                    if not chunk:
                        break
                    dest.write(chunk)
                dest.flush()
                if mode is not None:
                    os.fchmod(dest.fileno(), mode)
                os.fsync(dest.fileno())
            os.rename(tmp, dst)
        except Exception:
            try:
                os.remove(tmp)
            except OSError:
                pass
            raise
    fsync_dir(os.path.dirname(dst) or ".")


def mode_str(path):
    return "%04o" % (os.stat(path).st_mode & 0o7777)


def remove_if_exists(path):
    try:
        os.remove(path)
    except OSError as exc:
        if exc.errno != errno.ENOENT:
            raise
    else:
        fsync_dir(os.path.dirname(path) or ".")


class Logger(object):
    def __init__(self, store):
        self.store = store
        self.fh = None
        self.lines = []

    def open(self):
        if self.fh is None:
            d = self.store.p("logs")
            if not os.path.isdir(d):
                durable_makedirs(d)
            self.fh = open(os.path.join(d, "%s-%d.log" % (stamp(), os.getpid())), "a")
            for l in self.lines:
                self.fh.write(l + "\n")
            self.fh.flush()

    def log(self, msg):
        line = "%s %s" % (stamp(), msg)
        self.lines.append(line)
        if self.fh is not None:
            self.fh.write(line + "\n")
            self.fh.flush()

    def close(self):
        if self.fh is not None:
            self.fh.close()
            self.fh = None


class _StoreLock(object):
    """Exclusive advisory lock for mutating commands; released by the OS on crash."""

    def __init__(self, store):
        self.store = store
        self.fh = None

    def __enter__(self):
        self.store.ensure_state_dir()
        path = self.store.p("lock")
        flags = os.O_RDWR | os.O_CREAT | getattr(os, "O_NOFOLLOW", 0)
        self.fh = os.fdopen(os.open(path, flags, 0o600), "r+")
        try:
            if _HAVE_FCNTL:
                fcntl.flock(self.fh.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            else:
                # Current position is 0 right after fdopen/open above; lock a
                # fixed 1-byte region there. Windows byte-range locks are
                # mandatory but only against *other* handles, so this
                # process's own later seek/truncate/write on the same handle
                # is unaffected.
                msvcrt.locking(self.fh.fileno(), msvcrt.LK_NBLCK, 1)
        except (IOError, OSError):
            owner = ""
            try:
                self.fh.seek(0)
                held = self.fh.read().strip()
                if held:
                    owner = " (held by %s)" % held
            except (IOError, OSError):
                pass
            self.fh.close()
            self.fh = None
            raise Refused("another gdh operation is in progress%s; retry after it finishes"
                          % owner, "busy")
        if _HAVE_FCNTL:
            fcntl.fcntl(self.fh.fileno(), fcntl.F_SETFD, fcntl.FD_CLOEXEC)
        # else: Python 3 file descriptors are non-inheritable by default
        # (PEP 446) on every platform, so no FD_CLOEXEC equivalent is needed.
        self.fh.seek(0)
        self.fh.truncate()
        self.fh.write("%d %s\n" % (os.getpid(), stamp()))
        self.fh.flush()
        os.fsync(self.fh.fileno())
        return self

    def __exit__(self, exc_type, exc, tb):
        if self.fh is not None:
            try:
                if _HAVE_FCNTL:
                    fcntl.flock(self.fh.fileno(), fcntl.LOCK_UN)
                else:
                    # Writes since __enter__ moved the position; the locked
                    # region is the first byte.
                    self.fh.seek(0)
                    msvcrt.locking(self.fh.fileno(), msvcrt.LK_UNLCK, 1)
            finally:
                self.fh.close()
                self.fh = None
        return False


class Store(object):
    def __init__(self, root="/"):
        self.root = root or "/"
        self.log = Logger(self)

    # --- paths
    def open_temp(self, path, mode=0o600):
        """Create an exclusive random temp file next to `path` (returns tmp, fd)."""
        return _open_temp(path, mode)

    def h(self, abspath):
        """Host path of an absolute target path."""
        return host_path(self.root, abspath)

    def p(self, *parts):
        return os.path.join(self.h(STATE_REL), *parts)

    def abs_state(self, *parts):
        return STATE_REL + "".join("/" + x for x in parts)

    def check_host_parents(self, abspath):
        """Refuse a symlinked path component below an allowed destination root."""
        parts = abspath.split("/")[1:-1]
        cur = ""
        for part in parts:
            if not part:
                continue
            cur += "/" + part
            if cur in ("/home", "/app/data"):
                continue                      # documented factory aliases
            if os.path.islink(self.h(cur)):
                raise Refused("refusing symlinked path component: %s" % cur)

    def validate_dst(self, abspath):
        from . import policy
        err = policy.check_dst(abspath)
        if err:
            raise Refused(err)
        self.check_host_parents(abspath)

    def validate_state_path(self, abspath):
        if abspath != STATE_REL and not abspath.startswith(STATE_REL + "/"):
            raise Refused("installer state path outside %s: %s" % (STATE_REL, abspath))
        self.check_host_parents(abspath)

    def ensure_state_dir(self):
        d = self.p()
        self.check_host_parents(STATE_REL)
        if os.path.islink(d):
            raise Refused("refusing symlinked installer state dir: %s" % d)
        if not os.path.isdir(d):
            durable_makedirs(d, 0o700)
        else:
            try:
                os.chmod(d, 0o700)
            except OSError:
                pass
        return d

    def lock(self):
        """Context manager: exclusive lock for install/uninstall/rollback/recover."""
        return _StoreLock(self)

    # --- state.json
    def read_state(self):
        p = self.p("state.json")
        if not os.path.exists(p):
            return None
        f = open(p, "rb")
        try:
            return loads(f.read())
        finally:
            f.close()

    def empty_state(self):
        return {"schema": 1, "slot_counter": 0, "components": {}, "dirs": []}

    # --- journal
    def journal(self):
        p = self.p("journal.json")
        if not os.path.exists(p):
            return None
        f = open(p, "rb")
        try:
            return loads(f.read())
        finally:
            f.close()

    def write_journal(self, j):
        self.ensure_state_dir()
        atomic_write(self.p("journal.json"), dumps(j))

    def remove_journal(self):
        remove_if_exists(self.p("journal.json"))
        fsync_dir(self.p())

    # --- file facts
    def file_hash(self, abspath):
        """sha256 of a regular file, None if absent; Refused for anything else."""
        self.check_host_parents(abspath)
        hp = self.h(abspath)
        if os.path.islink(hp):
            raise Refused("refusing symlink at %s" % abspath)
        if not os.path.lexists(hp):
            return None
        if not os.path.isfile(hp):
            raise Refused("not a regular file: %s" % abspath)
        return sha256_file(hp)

    def record(self, abspath, copy=True):
        hp = self.h(abspath)
        sha = self.file_hash(abspath)
        rec = {"hash": sha, "mode": mode_str(hp) if sha else None, "copy": bool(sha and copy)}
        return rec

    def backup_into(self, dirpath, abspath, rec):
        if rec.get("copy"):
            self.check_host_parents(abspath)
            atomic_copy(self.h(abspath), os.path.join(dirpath, pathkey(abspath)))

    def restore_path(self, abspath, rec, dirpath):
        """Make `abspath` match `rec` ({"hash","mode"}); idempotent."""
        hp = self.h(abspath)
        self.check_host_parents(abspath)
        cur = self.file_hash(abspath)
        remove_stale_temps(hp)
        if rec["hash"] is None:
            if cur is not None:
                os.remove(hp)
                fsync_dir(os.path.dirname(hp))
            return
        if cur != rec["hash"]:
            src = os.path.join(dirpath, pathkey(abspath))
            if not os.path.isfile(src) or sha256_file(src) != rec["hash"]:
                raise VerifyFailure("backup for %s is missing or corrupt" % abspath)
            durable_makedirs(os.path.dirname(hp))
            atomic_copy(src, hp, int(rec["mode"], 8) if rec.get("mode") else None)
        elif rec.get("mode") and mode_str(hp) != rec["mode"]:
            with open(hp, "rb") as restored:
                os.fchmod(restored.fileno(), int(rec["mode"], 8))
                os.fsync(restored.fileno())

    # --- factory snapshot (append-only)
    def factory_index(self):
        p = self.p("factory", "index.json")
        if not os.path.exists(p):
            return {"schema": 1, "paths": {}}
        f = open(p, "rb")
        try:
            return loads(f.read())
        finally:
            f.close()

    def factory_add(self, paths_copy):
        """Record pre-state of paths not yet recorded. paths_copy: {abs: copy?}."""
        idx = self.factory_index()
        d = self.p("factory")
        if not os.path.isdir(d):
            durable_makedirs(d)
        added = []
        for ap in sorted(paths_copy):
            if ap in idx["paths"]:
                continue
            rec = self.record(ap, copy=paths_copy[ap])
            self.backup_into(d, ap, rec)
            idx["paths"][ap] = rec
            added.append(ap)
        if added:
            atomic_write(os.path.join(d, "index.json"), dumps(idx))
        return added

    # --- slots
    def slot_numbers(self):
        d = self.p("slots")
        if not os.path.isdir(d):
            return []
        nums = []
        for n in os.listdir(d):
            if n.isdigit():
                nums.append(int(n))
        return sorted(nums)

    def slot_dir(self, n):
        return self.p("slots", str(n))

    def read_slot(self, n):
        f = open(os.path.join(self.slot_dir(n), "index.json"), "rb")
        try:
            return loads(f.read())
        finally:
            f.close()

    def remove_tree(self, abspath_host):
        if os.path.isdir(abspath_host) and not os.path.islink(abspath_host):
            shutil.rmtree(abspath_host)
            fsync_dir(os.path.dirname(abspath_host))
        else:
            remove_if_exists(abspath_host)

    def cleanup_state_dir(self, keep_journal=True):
        """Remove .gdh except logs/ (and the journal while keep_journal)."""
        d = self.p()
        if not os.path.isdir(d):
            return
        for name in sorted(os.listdir(d)):
            # "replaced" holds the owner's own changed files kept by `gdh restore`.
            if name in ("logs", "lock", "replaced") or (keep_journal and name == "journal.json"):
                continue
            self.remove_tree(os.path.join(d, name))

    def restore_factory(self, journal_dirs=(), expected=None):
        """Restore factory paths without deleting the snapshots needed for retries."""
        state = self.read_state() or {}
        dirs = list(state.get("dirs", [])) + list(journal_dirs)
        idx = self.factory_index()["paths"]
        if not idx or (expected is not None and sorted(idx) != expected):
            raise VerifyFailure("factory path inventory missing or incomplete")
        failed = []
        for ap in sorted(idx):
            try:
                self.restore_path(ap, idx[ap], self.p("factory"))
            except (VerifyFailure, OSError) as error:
                failed.append("%s: %s" % (ap, error))
                self.log.log("factory reset could not restore %s: %s" % (ap, error))
        if failed:
            raise VerifyFailure("factory snapshot incomplete (%d path(s)); manual restore or "
                                "`gdh recover --force` required: %s"
                                % (len(failed), "; ".join(failed[:4])))
        self.remove_dirs(dirs)

    def remove_dirs(self, dirs):
        """Remove directories we created, deepest first, only when empty."""
        for dpath in sorted(set(dirs), key=lambda x: (-x.count("/"), x)):
            hp = self.h(dpath)
            try:
                if os.path.isdir(hp) and not os.listdir(hp):
                    os.rmdir(hp)
                    fsync_dir(os.path.dirname(hp))
            except OSError:
                pass

    def missing_dirs(self, abspath):
        """Parent directories of `abspath` that do not exist yet (outermost first)."""
        parts = abspath.split("/")[1:-1]
        cur, miss = "", []
        for p in parts:
            cur = cur + "/" + p
            if not os.path.isdir(self.h(cur)):
                miss.append(cur)
        return miss
