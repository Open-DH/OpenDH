# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Real owners, groups and modes: gdh runs as one account over directories and
files that belong to others. Needs real uids, so it runs in a throwaway, offline
container (the host's /usr mounted read only):

    GDH_METADATA_DOCKER=1 python3 installer/tests/test_metadata.py
"""
import hashlib
import json
import os
import stat
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
INSTALLER = os.path.dirname(HERE)
IMAGE = os.environ.get("GDH_METADATA_IMAGE", "ubuntu:24.04")
MEEGO, OTHER = 1000, 2000


class Metadata(unittest.TestCase):
    def test_shared_directories_and_files_of_other_accounts(self):
        if os.environ.get("GDH_METADATA_DOCKER") != "1":
            self.skipTest("set GDH_METADATA_DOCKER=1 to run with real uids in docker")
        mounts = []
        for path in ("/usr", "/lib", "/lib64"):
            mounts += ["-v", "%s:%s:ro" % (path, path)]
        subprocess.check_call(["docker", "run", "--rm", "--network", "none"] + mounts +
                              ["-v", INSTALLER + ":/installer:ro", IMAGE,
                               "python3", "-B", "/installer/tests/test_metadata.py", "--inside"])


def inside():
    """Runs as root in the container; every gdh command runs as `meego`."""
    import shutil
    sys.path.insert(0, "/installer/tests")
    import common
    from gdh.util import dumps

    os.umask(0o022)
    work = "/tmp/metadata"
    os.makedirs(work)
    os.chmod(work, 0o755)
    root = common.make_root(work)
    os.chmod(root, 0o755)

    def mk(path, uid, gid, mode, data=None):
        host = root + path
        if data is None:
            if not os.path.isdir(host):
                os.makedirs(host)
        else:
            common.write(root, path, data)
        os.chown(host, uid, gid)
        os.chmod(host, mode)

    mk("/home", 0, 0, 0o755)
    mk("/home/meego", MEEGO, MEEGO, 0o711)
    mk("/app", 0, 0, 0o755)
    # group-writable, root-owned, setgid: meego may add files, not own the folder
    mk("/app/data", 0, MEEGO, 0o2775)
    mk("/app/data/vendor.db", OTHER, OTHER, 0o640, b"vendor")
    mk("/home/meego/shared", 0, MEEGO, 0o1771)
    mk("/home/meego/shared/factory.cfg", 0, 0, 0o600, b"root only")
    mk("/home/meego/shared/neighbour", OTHER, OTHER, 0o444, b"neighbour")
    mk("/home/meego/mine", MEEGO, MEEGO, 0o700)
    mk("/home/meego/mine/notes", MEEGO, MEEGO, 0o600, b"notes")
    mk("/home/meego/locked", 0, 0, 0o755)

    def metadata():
        out = {}
        for base, dirs, files in os.walk(root):
            if base.endswith("/home/meego/.gdh"):
                del dirs[:]
                continue
            for name in dirs + files:
                path = os.path.join(base, name)
                if path.endswith("/home/meego/.gdh"):
                    continue
                m = os.lstat(path)
                content = ""
                if stat.S_ISREG(m.st_mode):
                    content = hashlib.sha256(common.rfile(path)).hexdigest()
                out[path[len(root):]] = (content, stat.S_IMODE(m.st_mode), m.st_uid, m.st_gid)
        return out

    def package(files, expect=None, legacy=None, version="0.1.0"):
        spec = work + "/spec%d" % len(os.listdir(work))
        os.makedirs(spec + "/payload")
        items = []
        for n, dst in enumerate(files):
            common.wfile(spec + "/payload/%d" % n, ("new %s\n" % dst).encode())
            items.append({"src": "payload/%d" % n, "dst": dst, "mode": "0755",
                          "expect_old": expect or ["absent"]})
        comp = {"id": "alpha", "version": version, "deps": {"exact": [common.QML]}, "files": items}
        if legacy:
            comp["legacy"] = [{"dst": files[0], "sha256": legacy}]
        common.wfile(spec + "/bundle.in.json", dumps(
            {"id": "b", "version": version, "profiles": [common.profile()], "components": [comp]}))
        out = common.build(work, spec)
        os.chmod(out, 0o644)
        return out

    def as_meego(args, fault=None):
        read, write = os.pipe()
        child = os.fork()
        if child == 0:
            os.close(read)
            os.setgroups([])
            os.setgid(MEEGO)
            os.setuid(MEEGO)
            os.umask(0o022)
            if fault:
                os.environ["GDH_FAULT"] = fault
            try:
                rc, text = common.gdh(root, *args)
            except Exception as error:
                rc, text = 99, "fault: %s" % error
            os.write(write, ("%d\n%s" % (rc, text))[:60000].encode("utf-8", "replace"))
            os._exit(0)
        os.close(write)
        data = b""
        while True:
            chunk = os.read(read, 65536)
            if not chunk:
                break
            data += chunk
        os.waitpid(child, 0)
        rc, text = data.decode("utf-8").split("\n", 1)
        return int(rc), text

    def expect(rc, args, **kw):
        got, text = as_meego(args, **kw)
        assert got == rc, "%r: %s %s" % (args, got, text)
        return text

    def same(before, label):
        after = metadata()
        diff = sorted(set(before.items()) ^ set(after.items()))
        assert not diff, "%s changed %r" % (label, diff)
        print("PASS " + label)

    start = metadata()
    good = ["/app/data/alpha/a", "/home/meego/shared/alpha-tool", "/home/meego/mine/alpha-tool"]
    pkg = package(good)
    for step in ("apply-file", "verify", "state-commit"):
        expect(99, ["install", pkg, "--yes"], fault=step)
        expect(5, ["recover"])
        same(start, "interrupted at %s, then recovered" % step)
    # A folder meego cannot write: refused before anything moves.
    text = expect(2, ["install", package(good + ["/home/meego/locked/x"]), "--yes"])
    same(start, "unwritable folder refused (%s)" % text.strip().split("\n")[-1][:60])
    expect(0, ["install", pkg, "--yes"])
    for path, value in start.items():
        assert metadata()[path] == value, (path, value, metadata()[path])
    print("PASS install leaves every existing owner, group, mode and file")
    expect(0, ["uninstall", "--all", "--yes"])
    same(start, "uninstall")

    # Files of other accounts in the way: replacing them could not be undone.
    for label, dst, uid, gid in (("root-owned", "/home/meego/shared/tool", 0, 0),
                                 ("foreign group", "/home/meego/mine/tool", MEEGO, OTHER)):
        mk(dst, uid, gid, 0o755, b"earlier build")
        before = metadata()
        old = hashlib.sha256(b"earlier build").hexdigest()
        pkg = package([dst], legacy=[old])
        text = expect(2, ["compat", pkg])
        assert "other-account" in text and "approve" not in text, text
        expect(2, ["install", pkg, "--yes"])
        expect(2, ["install", package([dst], expect=["absent", old]), "--yes"])
        same(before, "%s existing file refused" % label)
        os.remove(root + dst)

    # A reviewed file meego does own: approved, then given back as it was.
    dst = "/home/meego/shared/owned-tool"
    mk(dst, MEEGO, MEEGO, 0o700, b"earlier build")
    before = metadata()
    pkg = package([dst], legacy=[hashlib.sha256(b"earlier build").hexdigest()])
    token = [l.split("--adopt ")[1] for l in expect(0, ["compat", pkg]).split("\n")
             if l.startswith("approve")][0]
    expect(0, ["install", pkg, "--yes", "--adopt", token])
    expect(0, ["uninstall", "--all", "--yes"])
    same(before, "approved takeover and removal")
    shutil.rmtree(work)


if __name__ == "__main__":
    if sys.argv[1:] == ["--inside"]:
        inside()
    else:
        unittest.main()
