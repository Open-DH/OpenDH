# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Shared test fixtures: fake roots, profiles, bundle forging. Python 2.6 and 3."""
import atexit
import hashlib
import json
import os
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
INSTALLER = os.path.dirname(HERE)
sys.path.insert(0, INSTALLER)

from gdh import cli, ed25519, txn  # noqa: E402
from gdh import bundle as B  # noqa: E402
from gdh.util import dumps, to_bytes  # noqa: E402

try:
    from StringIO import StringIO
except ImportError:
    from io import StringIO

# The key every test signs with. It is public on purpose: the installer and the boot verifier
# know its id and refuse it on a real unit (FIXTURE_KEY_ID). Never trust it anywhere.
SEED = ed25519.unhexlify(
    "82726ac473e161eb09821801beb0cb50f6e8b265cda177996b3596e6897a2879")
PUB = ed25519.public_key(SEED)
KEYS = tempfile.mkdtemp(prefix="gdhkeys")
atexit.register(shutil.rmtree, KEYS, True)
KID = ed25519.key_id(PUB)
KERNEL = "2.6.37-fake.1"
STOCK_QML = b"Item {\n  id: home\n  Text { text: \"stock\" }\n}\n"
OVERLAY_RESULT = b"Item {\n  id: home\n  Text { text: \"carplay\" }\n}\n"
_OVL_STOCK_LINE = STOCK_QML.split(b"\n")[2]
OVERLAY_GEN = {
    "format": "gdh-overlay/1",
    "target": "/app/share/AppHomeMenu/qml/Main.qml",
    "stock_sha256": hashlib.sha256(STOCK_QML).hexdigest(),
    "result_sha256": hashlib.sha256(OVERLAY_RESULT).hexdigest(),
    "ops": [{"op": "replace_substring",
             "at": [{"line": 3, "col": 16,
                     "line_sha256": hashlib.sha256(_OVL_STOCK_LINE).hexdigest()}],
             "old": "stock", "new": "carplay"}],
}
QML = "/app/share/AppHomeMenu/qml/Main.qml"
BASE_FILES = {
    "/etc/version.txt": b"DH.FAKE.SOP.1\n",
    "/etc/meego-release": b"MeeGo fake\n",
    "/etc/rc.local": b"#!/bin/sh\nexit 0\n",
    QML: STOCK_QML,
}


class T(unittest.TestCase):
    """unittest.TestCase with the 2.7 helpers Python 2.6 lacks."""
    if not hasattr(unittest.TestCase, "assertIn"):
        def assertIn(self, a, b, msg=None):
            self.assertTrue(a in b, msg or "%r not in %r" % (a, b))

        def assertNotIn(self, a, b, msg=None):
            self.assertTrue(a not in b, msg or "%r unexpectedly in %r" % (a, b))

        def assertIsNone(self, a, msg=None):
            self.assertTrue(a is None, msg or "%r is not None" % (a,))

        def assertIsNotNone(self, a, msg=None):
            self.assertTrue(a is not None, msg)

        def assertGreaterEqual(self, a, b, msg=None):
            self.assertTrue(a >= b, msg or "%r < %r" % (a, b))

    def raises(self, exc, fn, *a, **kw):
        try:
            fn(*a, **kw)
        except exc as e:
            return e
        self.fail("%s not raised" % exc.__name__)


def rfile(path):
    f = open(path, "rb")
    try:
        return f.read()
    finally:
        f.close()


def wfile(path, data):
    f = open(path, "wb")
    try:
        f.write(data)
    finally:
        f.close()


for _name, _raw in (("key", SEED), ("pub", PUB)):
    wfile(os.path.join(KEYS, "dev_UNSAFE_ed25519." + _name), to_bytes(ed25519.hexlify(_raw) + "\n"))


def sha(data):
    return hashlib.sha256(data).hexdigest()


def write(root, abspath, data, mode=None):
    p = root + abspath
    d = os.path.dirname(p)
    if not os.path.isdir(d):
        os.makedirs(d)
    wfile(p, data)
    if mode:
        os.chmod(p, mode)


def make_root(tmp=None):
    root = tempfile.mkdtemp(prefix="gdhroot", dir=tmp)
    for p, d in BASE_FILES.items():
        write(root, p, d)
    write(root, "/proc/sys/kernel/osrelease", (KERNEL + "\n").encode())
    os.makedirs(root + "/home/meego")
    return root


def profile(pid="fake_us", proven=True, kernel=KERNEL, extra=None):
    fp = dict((p, sha(d)) for p, d in BASE_FILES.items())
    if extra:
        fp.update(extra)
    return {"id": pid, "label": "fake", "region": "XX", "kernel_release": kernel,
            "fingerprints": fp, "vehicle_proven": proven}


def tree(root, skip=("home/meego/.gdh",)):
    """{relpath: ('d',) | ('f', sha, mode)} for the whole tree minus `skip` subtrees."""
    out = {}
    for dp, dns, fns in os.walk(root):
        rel = os.path.relpath(dp, root)
        rel = "" if rel == "." else rel
        if rel in skip:
            dns[:] = []
            continue
        if rel:
            out[rel] = ("d",)
        for fn in fns:
            p = os.path.join(dp, fn)
            r = os.path.join(rel, fn) if rel else fn
            out[r] = ("f", hashlib.sha256(rfile(p)).hexdigest(),
                      "%04o" % (os.stat(p).st_mode & 0o7777))
    return out


def gdh_dir_names(root):
    d = root + "/home/meego/.gdh"
    return sorted(os.listdir(d)) if os.path.isdir(d) else []


def make_spec(tmp, version="0.1.0", files=None, hooks=True, overlay=True, profiles=None,
              flags=None, dst_override=None, comp_id="alpha", content_tag="a", deps=None):
    """Write a bundle spec dir; `files` = [(dst, payload_name, mode)]."""
    spec = tempfile.mkdtemp(prefix="gdhspec", dir=tmp)
    os.makedirs(spec + "/payload/hooks")
    os.makedirs(spec + "/payload/overlays")
    files = files if files is not None else [
        ("/home/meego/alpha/bin/alpha", "alpha.bin", "0755"),
        ("/app/data/alpha.conf", "alpha.conf", "0644"),
    ]
    for _dst, name, _m in files:
        wfile(spec + "/payload/" + name, ("payload %s %s\n" % (name, content_tag)).encode())
    wfile(spec + "/payload/hooks/boot.sh", b"#!/bin/sh\necho gdh boot hook\n")
    wfile(spec + "/payload/overlays/main.json", dumps(OVERLAY_GEN))
    comp = {"id": comp_id, "version": version,
            "deps": deps or {"exact": [QML], "behaviour": ["/etc/version.txt"]},
            "files": [{"src": "payload/" + n, "dst": dst_override or d, "mode": m, "expect_old": ["absent"]}
                      for d, n, m in files],
            "flags": flags or []}
    if hooks:
        comp["hooks"] = [{"kind": "boot", "dst": "/home/meego/alpha_hooks/boot.sh", "src": "payload/hooks/boot.sh"}]
    if overlay:
        comp["overlays"] = [{"target": QML, "stock_sha256": sha(STOCK_QML),
                             "result_sha256": sha(OVERLAY_RESULT),
                             "generator": "payload/overlays/main.json"}]
    spec_json = {"id": "alpha-bundle", "version": version,
                 "profiles": profiles if profiles is not None else [profile()],
                 "components": [comp]}
    wfile(spec + "/bundle.in.json", dumps(spec_json))
    return spec


def signer(seed=SEED):
    pub = ed25519.public_key(seed)
    kid = ed25519.key_id(pub)
    return lambda msg: (kid, ed25519.sign(seed, msg, pub))


def build(tmp, spec, name="b.gdhb"):
    out = os.path.join(tmp, name + "-%d" % len(os.listdir(tmp)))
    B.build_bundle(spec, signer(), out, created="2020-01-01T00:00:00Z")
    return out


def forge(path, items, sums=None, seed=SEED, sign_sums=True):
    """Write a bundle from raw {name: bytes}, bypassing every builder check."""
    members = dict(items)
    if sums is None:
        sums = dict((n, sha(d)) for n, d in members.items()
                    if n not in ("SHA256SUMS", "SHA256SUMS.sig"))
    sb = to_bytes("".join("%s  %s\n" % (sums[n], n) for n in sorted(sums)))
    pub = ed25519.public_key(seed)
    sig = ed25519.sign(seed, sb, pub)
    sigdoc = dumps({"alg": "ed25519", "key_id": ed25519.key_id(pub), "sig": ed25519.hexlify(sig)})
    ordered = [("SHA256SUMS", sb), ("SHA256SUMS.sig", sigdoc)] + [(n, members[n]) for n in sorted(members)]
    B.write_tar(path, ordered, 0)
    return path


def run(*argv):
    """Run gdh in-process; returns (exit code, combined output)."""
    o, e = sys.stdout, sys.stderr
    sys.stdout = sys.stderr = buf = StringIO()
    try:
        rc = cli.main(list(argv))
    finally:
        sys.stdout, sys.stderr = o, e
    return rc, buf.getvalue()


def gdh(root, *argv):
    return run("--root", root, "--keys", KEYS, *argv)


class RootCase(T):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="gdhtest")
        self.root = make_root(self.tmp)
        os.environ.pop("GDH_FAULT", None)

    def tearDown(self):
        os.environ.pop("GDH_FAULT", None)
        shutil.rmtree(self.tmp, ignore_errors=True)

    def bundle(self, **kw):
        return build(self.tmp, make_spec(self.tmp, **kw))

    def clone_root(self):
        dst = os.path.join(self.tmp, "clone%d" % len(os.listdir(self.tmp)))
        shutil.copytree(self.root, dst, symlinks=True)
        return dst
