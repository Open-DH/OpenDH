# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""gdh-bundle/1: strict ustar reader/writer, manifest schema, signature checks.

The reader is deliberately minimal: only regular-file members with plain ustar
headers are accepted (no links, devices, directories, pax/GNU extensions,
duplicate names or unsafe names).  See BUNDLE_FORMAT.md.
"""
import glob
import os
import re
import stat
import time

from . import FORMAT, VERSION
from . import ed25519, policy
from .errors import Refused, VerifyFailure
from .sha import is_hex, sha256_bytes, sha256_stream
from .util import dumps, loads, to_bytes, to_text, version_tuple

BLOCK = 512
MAX_MEMBER = 512 * 1024 * 1024
MAX_MANIFEST = 4 * 1024 * 1024
MAX_MEMBERS = 4096
M_MANIFEST = "bundle.json"
M_SUMS = "SHA256SUMS"
M_SIG = "SHA256SUMS.sig"
M_ROTATE = "keys/rotate.json"
OVERLAY_DIR = "/home/meego/.gdh/overlays"
_SUM_LINE = re.compile(r"^([0-9a-f]{64})  (.+)$")


# ---------------------------------------------------------------- ustar I/O

def _oct(field, what):
    s = bytes(field).split(b"\x00")[0].strip()
    if not s:
        return 0
    try:
        return int(s.decode("ascii"), 8)
    except ValueError:
        raise VerifyFailure("bad octal %s in tar header" % what)


def _cstr(field):
    return bytes(field).split(b"\x00")[0].decode("utf-8")


def _open_archive(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    stream = os.fdopen(fd, "rb")
    if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
        stream.close()
        raise VerifyFailure("bundle must be a regular file")
    return stream


def read_members(path):
    """Return [(name, size, data_offset)] after strict structural checks."""
    members = []
    seen = set()
    f = _open_archive(path)
    try:
        f.seek(0, 2)
        total = f.tell()
        f.seek(0)
        zero = 0
        while True:
            hdr = f.read(BLOCK)
            if len(hdr) == 0 and zero:
                break
            if len(hdr) != BLOCK:
                raise VerifyFailure("truncated tar")
            if hdr == b"\x00" * BLOCK:
                zero += 1
                if zero == 2:
                    break
                continue
            if zero:
                raise VerifyFailure("data after tar end marker")
            chk = _oct(hdr[148:156], "checksum")
            calc = sum(bytearray(hdr[:148])) + 32 * 8 + sum(bytearray(hdr[156:]))
            if chk != calc:
                raise VerifyFailure("tar header checksum mismatch")
            if bytes(hdr[257:263]) != b"ustar\x00" or bytes(hdr[263:265]) != b"00":
                raise VerifyFailure("not a plain ustar member")
            typ = bytes(hdr[156:157])
            if typ not in (b"0", b"\x00"):
                raise VerifyFailure("non-regular tar member (type %r): links, devices and "
                                    "directories are not allowed" % (typ,))
            name = _cstr(hdr[0:100])
            prefix = _cstr(hdr[345:500])
            if prefix:
                name = prefix + "/" + name
            err = policy.check_member_name(name)
            if err:
                raise VerifyFailure(err)
            if name in seen:
                raise VerifyFailure("duplicate member %s" % name)
            seen.add(name)
            size = _oct(hdr[124:136], "size")
            if size > MAX_MEMBER:
                raise VerifyFailure("member too large: %s" % name)
            off = f.tell()
            padded = (size + BLOCK - 1) // BLOCK * BLOCK
            if off + padded > total:
                raise VerifyFailure("truncated tar member %s" % name)
            members.append((name, size, off))
            if len(members) > MAX_MEMBERS:
                raise VerifyFailure("too many members")
            f.seek(off + padded)
        while True:
            rest = f.read(65536)
            if not rest:
                break
            if rest.strip(b"\x00"):
                raise VerifyFailure("trailing garbage after tar end marker")
    finally:
        f.close()
    return members


def _header(name, size, mtime):
    nm = to_bytes(name)
    prefix = b""
    if len(nm) > 100:
        cut = nm.rfind(b"/", 0, 156)
        while cut > 0 and len(nm) - cut - 1 > 100:
            cut = nm.rfind(b"/", 0, cut)
        if cut <= 0 or len(nm) - cut - 1 > 100:
            raise Refused("member name too long for ustar: %s" % name)
        prefix, nm = nm[:cut], nm[cut + 1:]
    h = bytearray(BLOCK)

    def put(off, data):
        data = bytearray(data)
        h[off:off + len(data)] = data
    put(0, nm)
    put(100, b"0000644\x00")
    put(108, b"0000000\x00")
    put(116, b"0000000\x00")
    put(124, to_bytes("%011o" % size) + b"\x00")
    put(136, to_bytes("%011o" % mtime) + b"\x00")
    put(148, b"        ")
    put(156, b"0")
    put(257, b"ustar\x00")
    put(263, b"00")
    put(329, b"0000000\x00")
    put(337, b"0000000\x00")
    put(345, prefix)
    put(148, to_bytes("%06o" % sum(h)) + b"\x00 ")
    return bytes(h)


def write_tar(path, items, mtime=0):
    """items: [(name, bytes)] in the order given."""
    tmp = path + ".tmp"
    f = open(tmp, "wb")
    try:
        for name, data in items:
            f.write(_header(name, len(data), mtime))
            f.write(data)
            pad = (-len(data)) % BLOCK
            if pad:
                f.write(b"\x00" * pad)
        f.write(b"\x00" * (2 * BLOCK))
        f.flush()
        os.fsync(f.fileno())
    finally:
        f.close()
    os.rename(tmp, path)


# ----------------------------------------------------------------- trust

def load_trusted(dirs):
    """{key_id: pub32} from every *.pub (hex) in the given directories."""
    keys = {}
    for d in dirs:
        for p in sorted(glob.glob(os.path.join(d, "*.pub"))):
            try:
                f = open(p, "r")
                try:
                    txt = f.read().strip().split()
                finally:
                    f.close()
                hexs = txt[0].lower() if txt else ""
                if not is_hex(hexs, 64):
                    continue
                pub = ed25519.unhexlify(hexs)
            except (IOError, OSError, ValueError):
                continue
            keys[ed25519.key_id(pub)] = pub
    return keys


# ----------------------------------------------------------------- reading

class Bundle(object):
    def __init__(self, path):
        self.path = path
        self.members = read_members(path)
        self.index = {}
        for name, size, off in self.members:
            self.index[name] = (size, off)
        self.manifest = None
        self.sums = None
        self.key_id = None
        self.rotate = None

    def names(self):
        return [m[0] for m in self.members]

    def size_of(self, name):
        return self.index[name][0]

    def chunks(self, name, bufsize=1 << 20):
        size, off = self.index[name]
        f = _open_archive(self.path)
        try:
            f.seek(off)
            left = size
            while left > 0:
                data = f.read(min(bufsize, left))
                if not data:
                    raise VerifyFailure("truncated member %s" % name)
                left -= len(data)
                yield data
        finally:
            f.close()

    def read(self, name, limit=MAX_MEMBER):
        if self.index[name][0] > limit:
            raise VerifyFailure("member %s too large to read" % name)
        return b"".join(self.chunks(name))

    def read_verified(self, name, limit=MAX_MEMBER):
        """Check the actual bytes consumed, even if removable media changed after verify."""
        data = self.read(name, limit)
        if sha256_bytes(data) != self.sums.get(name):
            raise VerifyFailure("hash mismatch for %s" % name)
        return data

    def hash_member(self, name):
        import hashlib
        h = hashlib.sha256()
        for c in self.chunks(name):
            h.update(c)
        return h.hexdigest()

    # --- the verification entry point
    def verify(self, trusted):
        for req in (M_MANIFEST, M_SUMS, M_SIG):
            if req not in self.index:
                raise VerifyFailure("missing member %s" % req)
        sums = self.read(M_SUMS, MAX_MANIFEST)
        try:
            sig = loads(self.read(M_SIG, 65536))
            alg, kid, sg = sig["alg"], sig["key_id"], sig["sig"]
            if alg != "ed25519" or not is_hex(kid, 16) or not is_hex(sg, 128):
                raise ValueError("bad signature fields")
        except (ValueError, KeyError, TypeError):
            raise VerifyFailure("malformed SHA256SUMS.sig")
        if kid not in trusted:
            raise VerifyFailure("signature key %s is not a trusted key" % kid)
        if not ed25519.verify(trusted[kid], sums, ed25519.unhexlify(sg)):
            raise VerifyFailure("signature does not verify (key %s)" % kid)
        self.key_id = kid
        self.signed_digest = sha256_bytes(sums)
        self.key = trusted[kid]
        # SHA256SUMS content
        try:
            text = sums.decode("utf-8")
        except UnicodeDecodeError:
            raise VerifyFailure("SHA256SUMS is not UTF-8")
        if text and not text.endswith("\n"):
            raise VerifyFailure("SHA256SUMS must end with LF")
        listed = {}
        order = []
        for line in text.split("\n")[:-1]:
            m = _SUM_LINE.match(line)
            if not m:
                raise VerifyFailure("bad SHA256SUMS line %r" % line)
            if m.group(2) in listed:
                raise VerifyFailure("duplicate SHA256SUMS entry %s" % m.group(2))
            listed[m.group(2)] = m.group(1)
            order.append(m.group(2))
        if order != sorted(order):
            raise VerifyFailure("SHA256SUMS is not sorted")
        have = set(self.index) - set([M_SUMS, M_SIG])
        for n in sorted(have - set(listed)):
            raise VerifyFailure("unlisted member %s" % n)
        for n in sorted(set(listed) - have):
            raise VerifyFailure("listed member missing from archive: %s" % n)
        for n in order:
            if self.hash_member(n) != listed[n]:
                raise VerifyFailure("hash mismatch for %s" % n)
        self.sums = listed
        for n in self.index:
            if n in (M_MANIFEST, M_SUMS, M_SIG, M_ROTATE) or n.startswith("payload/"):
                continue
            raise Refused("unexpected member %s" % n)
        try:
            self.manifest = loads(self.read_verified(M_MANIFEST, MAX_MANIFEST))
        except ValueError:
            raise VerifyFailure("bundle.json is not valid JSON")
        validate_manifest(self.manifest, self.sums, self.index)
        if M_ROTATE in self.index:
            try:
                self.rotate = loads(self.read_verified(M_ROTATE, 65536))
            except ValueError:
                raise Refused("keys/rotate.json is not valid JSON")
            validate_rotate(self.rotate)
        return self


def open_bundle(path):
    try:
        return Bundle(path)
    except (IOError, OSError) as e:
        raise Refused("cannot read bundle: %s" % e)


def validate_rotate(r):
    if not isinstance(r, dict):
        raise Refused("rotate.json must be an object")
    for k in r.get("add", []):
        if not is_hex(str(k), 64):
            raise Refused("rotate.json add: bad public key")
    for k in r.get("revoke", []):
        if not is_hex(str(k), 16):
            raise Refused("rotate.json revoke: bad key_id")


# ------------------------------------------------------------ manifest schema

def _need(cond, msg):
    if not cond:
        raise Refused(msg)


def _is_str(x):
    return isinstance(x, (str, type(u"")))


def validate_profile(p):
    _need(isinstance(p, dict), "profile must be an object")
    _need(_is_str(p.get("id")) and policy.check_id(p["id"]) is None, "profile id invalid")
    _need(_is_str(p.get("kernel_release")) and p["kernel_release"], "profile %s: kernel_release" % p["id"])
    _need(isinstance(p.get("vehicle_proven"), bool), "profile %s: vehicle_proven must be boolean" % p["id"])
    fp = p.get("fingerprints")
    _need(isinstance(fp, dict) and fp, "profile %s: fingerprints" % p["id"])
    for k, v in fp.items():
        _need(policy.norm_abs(k) is None and policy.is_hex64(v), "profile %s: bad fingerprint %r" % (p["id"], k))


def deps_exact(c):
    """Normalise deps.exact to {path: sha256 or None}."""
    ex = c.get("deps", {}).get("exact", [])
    if isinstance(ex, dict):
        return dict(ex)
    r = {}
    for p in ex:
        r[p] = None
    return r


def validate_manifest(m, sums, index):
    _need(isinstance(m, dict), "bundle.json must be an object")
    _need(m.get("format") == FORMAT, "unsupported format %r" % (m.get("format"),))
    _need(_is_str(m.get("id")) and policy.check_id(m["id"]) is None, "bundle id invalid")
    for k in ("version", "created", "min_installer"):
        _need(_is_str(m.get(k)) and m[k], "bundle.json: %s required" % k)
    _need(version_tuple(m["min_installer"]) <= version_tuple(VERSION),
          "bundle needs installer >= %s (this is %s)" % (m["min_installer"], VERSION))
    profs = m.get("profiles")
    _need(isinstance(profs, list), "profiles must be a list")
    ids = set()
    for p in profs:
        validate_profile(p)
        _need(p["id"] not in ids, "duplicate profile id %s" % p["id"])
        ids.add(p["id"])
    comps = m.get("components")
    _need(isinstance(comps, list) and comps, "components must be a non-empty list")
    cids = set()
    dsts = set()
    ov_targets = set()
    for c in comps:
        _need(isinstance(c, dict), "component must be an object")
        _need(_is_str(c.get("id")) and policy.check_id(c["id"]) is None, "component id invalid")
        _need(c["id"] not in cids, "duplicate component %s" % c["id"])
        cids.add(c["id"])
        _need(_is_str(c.get("version")) and c["version"], "component %s: version" % c["id"])
        deps = c.get("deps", {})
        _need(isinstance(deps, dict), "component %s: deps" % c["id"])
        ex = deps.get("exact", [])
        _need(isinstance(ex, (list, dict)), "component %s: deps.exact" % c["id"])
        for p in (ex if isinstance(ex, list) else ex.keys()):
            _need(policy.norm_abs(p) is None, "component %s: bad dep path %r" % (c["id"], p))
        if isinstance(ex, dict):
            for v in ex.values():
                _need(policy.is_hex64(v), "component %s: deps.exact hash" % c["id"])
        for p in deps.get("behaviour", []):
            _need(policy.norm_abs(p) is None, "component %s: bad dep path %r" % (c["id"], p))
        for p in deps.get("present", []):
            _need(policy.norm_abs(p) is None, "component %s: bad dep path %r" % (c["id"], p))
        validate_lifecycle(c)
        bad = policy.check_flags(c.get("flags", []))
        _need(not bad, "component %s: %s" % (c["id"], "; ".join(bad)))

        def member(src, sha, size=None):
            _need(_is_str(src) and src.startswith("payload/") and src in index,
                  "component %s: src %r is not a payload member" % (c["id"], src))
            _need(policy.is_hex64(sha) and sums.get(src) == sha,
                  "component %s: sha256 for %s does not match SHA256SUMS" % (c["id"], src))
            if size is not None:
                _need(size == index[src][0], "component %s: size for %s" % (c["id"], src))
        for fl in c.get("files", []):
            _need(isinstance(fl, dict), "file entry must be an object")
            err = policy.check_dst(fl.get("dst"))
            _need(not err, "component %s: %s" % (c["id"], err))
            _need(not policy.check_mode(fl.get("mode")), "component %s: %s" % (
                c["id"], policy.check_mode(fl.get("mode"))))
            member(fl.get("src"), fl.get("sha256"), fl.get("size"))
            eo = fl.get("expect_old")
            _need(isinstance(eo, list) and eo, "component %s: expect_old for %s" % (c["id"], fl["dst"]))
            for e in eo:
                _need(e == "absent" or policy.is_hex64(e), "component %s: bad expect_old %r" % (c["id"], e))
            _need(fl["dst"] not in dsts, "duplicate dst %s" % fl["dst"])
            dsts.add(fl["dst"])
        for hk in c.get("hooks", []):
            _need(isinstance(hk, dict) and hk.get("kind") in policy.HOOK_KINDS,
                  "component %s: hook kind must be one of %s" % (c["id"], ", ".join(policy.HOOK_KINDS)))
            err = policy.check_dst(hk.get("dst"))
            _need(not err, "component %s: %s" % (c["id"], err))
            if "mode" in hk:
                _need(not policy.check_mode(hk["mode"]), "hook mode")
            eo = hk.get("expect_old", ["absent"])
            _need(isinstance(eo, list) and eo, "hook expect_old")
            for e in eo:
                _need(e == "absent" or policy.is_hex64(e), "bad hook expect_old %r" % (e,))
            member(hk.get("src"), hk.get("sha256"))
            _need(hk["dst"] not in dsts, "duplicate dst %s" % hk["dst"])
            dsts.add(hk["dst"])
        for ov in c.get("overlays", []):
            _need(isinstance(ov, dict), "overlay entry must be an object")
            err = policy.check_target(ov.get("target"))
            _need(not err, "component %s: %s" % (c["id"], err))
            _need(ov["target"] not in ov_targets, "duplicate overlay target %s" % ov["target"])
            ov_targets.add(ov["target"])
            _need(policy.is_hex64(ov.get("stock_sha256")) and policy.is_hex64(ov.get("result_sha256")),
                  "component %s: overlay hashes" % c["id"])
            gen = ov.get("generator")
            _need(_is_str(gen) and gen in index, "component %s: overlay generator %r" % (c["id"], gen))
            if "generator_sha256" in ov:
                _need(sums.get(gen) == ov["generator_sha256"], "overlay generator_sha256")
    acts = m.get("activation", [])
    _need(isinstance(acts, list), "activation must be a list")
    act_ids = set()
    for act in acts:
        _need(isinstance(act, dict), "activation entry must be an object")
        cid = act.get("component")
        _need(cid in cids, "activation for unknown component %r" % (cid,))
        _need(cid not in act_ids, "duplicate activation for %s" % cid)
        act_ids.add(cid)
        _need(_is_str(act.get("json")) and act["json"] in index, "activation json")
        _need(_is_str(act.get("sig")) and act["sig"] in index, "activation sig")
        _need(is_hex(act.get("key_id"), 16), "activation key_id")
    for c in comps:
        if c.get("overlays"):
            _need(c["id"] in act_ids, "component %s has overlays but no activation" % c["id"])


#: Optional, for on-screen listings only; never affects what is written.
DISPLAY_KEYS = {"name": 48, "summary": 80, "description": 600, "notes": 600,
                "icon": 24, "category": 32}


def validate_display(c):
    """Optional display{} and conflicts[] (installer >= 0.3)."""
    cid = c["id"]
    shown = c.get("display", {})
    _need(isinstance(shown, dict), "component %s: display must be an object" % cid)
    for key, value in shown.items():
        _need(key in DISPLAY_KEYS, "component %s: unknown display key %r" % (cid, key))
        _need(_is_str(value) and len(value) <= DISPLAY_KEYS[key],
              "component %s: display.%s is not a short string" % (cid, key))
    others = c.get("conflicts", [])
    _need(isinstance(others, list), "component %s: conflicts must be a list" % cid)
    for other in others:
        _need(_is_str(other) and policy.check_id(other) is None and other != cid,
              "component %s: conflicts entry" % cid)


def validate_lifecycle(c):
    """Optional requires[], health[] and min_downgrade (installer >= 0.2)."""
    cid = c["id"]
    validate_display(c)
    validate_legacy(c)
    floor = c.get("min_downgrade")
    _need(floor is None or (_is_str(floor) and floor), "component %s: min_downgrade" % cid)
    reqs = c.get("requires", [])
    _need(isinstance(reqs, list), "component %s: requires must be a list" % cid)
    for r in reqs:
        _need(isinstance(r, dict) and _is_str(r.get("component"))
              and policy.check_id(r["component"]) is None and r["component"] != cid,
              "component %s: bad requires entry" % cid)
        _need(r.get("min_version") is None or _is_str(r["min_version"]),
              "component %s: requires min_version" % cid)
    probes = c.get("health", [])
    _need(isinstance(probes, list), "component %s: health must be a list" % cid)
    shipped = [f.get("dst") for f in c.get("files", []) + c.get("hooks", []) if isinstance(f, dict)]
    ids = set()
    for p in probes:
        _need(isinstance(p, dict) and _is_str(p.get("id")) and policy.check_id(p["id"]) is None
              and p["id"] not in ids, "component %s: bad health id" % cid)
        ids.add(p["id"])
        _need(p.get("when", "boot") in ("install", "boot"), "component %s: health when" % cid)
        _need(p.get("exec") in shipped,
              "component %s: health exec must be a file this component installs" % cid)
        t = p.get("timeout_s", 20)
        _need(isinstance(t, int) and 0 < t <= 120, "component %s: health timeout_s" % cid)
        args = p.get("args", [])
        _need(isinstance(args, list) and [a for a in args if not _is_str(a)] == [],
              "component %s: health args" % cid)


# ------------------------------------------------------------------ building

def validate_legacy(c):
    """Optional legacy[]: earlier builds of this component's own files that an
    owner may approve taking over (installer >= 0.3.7)."""
    cid = c["id"]
    entries = c.get("legacy", [])
    _need(isinstance(entries, list), "component %s: legacy must be a list" % cid)
    shipped = [f.get("dst") for f in c.get("files", []) + c.get("hooks", []) if isinstance(f, dict)]
    seen = set()
    for e in entries:
        _need(isinstance(e, dict) and e.get("dst") in shipped and e["dst"] not in seen,
              "component %s: legacy dst must be a file this component installs" % cid)
        seen.add(e["dst"])
        hashes = e.get("sha256")
        _need(isinstance(hashes, list) and hashes
              and not [h for h in hashes if not policy.is_hex64(h)],
              "component %s: legacy sha256" % cid)


def _min_installer(comps):
    """Older installers ignore unknown keys, so bundles that need them say so.
    `display` is safe to ignore; `conflicts` is not. `legacy` is safe to ignore
    (an older installer refuses the existing file)."""
    if [c for c in comps if c.get("conflicts")]:
        return "0.3.0"
    for c in comps:
        if c.get("requires") or c.get("health") or c.get("min_downgrade") \
                or c.get("deps", {}).get("present"):
            return "0.2.0"
    return "0.1.0"


PROFILE_KEEP = ("id", "label", "region", "software", "kernel_release", "fingerprints", "vehicle_proven")


def _load_profiles(entries, spec_dir):
    out = []
    for e in entries:
        e = dict(e)
        if "from_file" in e:
            ref = e.pop("from_file")
            p = os.path.join(spec_dir, ref)
            f = open(p, "rb")
            try:
                base = loads(f.read())
            finally:
                f.close()
            base.update(e)
            e = base
        e.setdefault("vehicle_proven", False)
        out.append(dict((k, e[k]) for k in PROFILE_KEEP if k in e))
    return out


def build_bundle(spec_dir, signer, out_path, created=None):
    """Build and sign a bundle.  `signer(msg_bytes) -> (key_id, sig64)`."""
    f = open(os.path.join(spec_dir, "bundle.in.json"), "rb")
    try:
        spec = loads(f.read())
    finally:
        f.close()
    if created is None:
        sde = os.environ.get("SOURCE_DATE_EPOCH")
        created = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(int(sde))) if sde else \
            time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    payload = {}

    def take(src):
        if not (_is_str(src) and src.startswith("payload/")):
            raise Refused("src must start with payload/: %r" % (src,))
        policy.require(policy.check_member_name(src))
        if src not in payload:
            p = os.path.join(spec_dir, src)
            if os.path.islink(p) or not os.path.isfile(p):
                raise Refused("payload file missing or not a regular file: %s" % src)
            fh = open(p, "rb")
            try:
                payload[src] = fh.read()
            finally:
                fh.close()
        return payload[src]
    comps = []
    for c in spec["components"]:
        c = dict(c)
        c.setdefault("deps", {"exact": [], "behaviour": []})
        c.setdefault("flags", [])
        files = []
        for fl in c.get("files", []):
            fl = dict(fl)
            data = take(fl["src"])
            fl.setdefault("mode", "0644")
            fl.setdefault("expect_old", ["absent"])
            fl["sha256"], fl["size"] = sha256_bytes(data), len(data)
            files.append(fl)
        hooks = []
        for hk in c.get("hooks", []):
            hk = dict(hk)
            hk["sha256"] = sha256_bytes(take(hk["src"]))
            hk.setdefault("mode", "0755")
            hk.setdefault("expect_old", ["absent"])
            hooks.append(hk)
        overlays = []
        for ov in c.get("overlays", []):
            ov = dict(ov)
            ov["generator_sha256"] = sha256_bytes(take(ov["generator"]))
            overlays.append(ov)
        c["files"], c["hooks"], c["overlays"] = files, hooks, overlays
        comps.append(c)
    activation_members = {}
    activations = []
    for c in comps:
        pins = []
        for ov in c.get("overlays", []):
            pins.append({"target": ov["target"],
                         "stock_sha256": ov["stock_sha256"],
                         "result_sha256": ov["result_sha256"],
                         "overlay": OVERLAY_DIR + "/" + ov["target"].replace("/", "%2F")})
        if not pins:
            continue
        pins.sort(key=lambda p: p["target"])
        activation = {"schema": "gdh-activation/1", "bundle_id": spec["id"],
                      "bundle_version": spec["version"], "component": c["id"],
                      "pins": pins}
        abytes = dumps(activation)
        akid, asig = signer(abytes)
        jname = "payload/activations/%s.json" % c["id"]
        sname = "payload/activations/%s.sig" % c["id"]
        activation_members[jname] = abytes
        activation_members[sname] = dumps({"alg": "ed25519", "key_id": akid,
                                           "sig": ed25519.hexlify(asig)})
        activations.append({"component": c["id"], "json": jname, "sig": sname,
                            "key_id": akid})
    manifest = {
        "format": FORMAT, "id": spec["id"], "version": spec["version"], "created": created,
        "min_installer": spec.get("min_installer", _min_installer(comps)),
        "profiles": _load_profiles(spec.get("profiles", []), spec_dir),
        "components": comps,
    }
    if activations:
        manifest["activation"] = activations
    mbytes = dumps(manifest)
    members = {M_MANIFEST: mbytes}
    for k, v in payload.items():
        members[k] = v
    for name, data in activation_members.items():
        members[name] = data
    rot = os.path.join(spec_dir, "keys", "rotate.json")
    if os.path.isfile(rot):
        fh = open(rot, "rb")
        try:
            members[M_ROTATE] = fh.read()
        finally:
            fh.close()
    sums = dict((n, sha256_bytes(d)) for n, d in members.items())
    sums_bytes = to_bytes("".join("%s  %s\n" % (sums[n], n) for n in sorted(sums)))
    kid, sig = signer(sums_bytes)
    sigdoc = dumps({"alg": "ed25519", "key_id": kid, "sig": ed25519.hexlify(sig)})
    items = [(M_MANIFEST, mbytes), (M_SUMS, sums_bytes), (M_SIG, sigdoc)]
    for n in sorted(members):
        if n != M_MANIFEST:
            items.append((n, members[n]))
    # self-check with the installer's own validator (trust assumed)
    idx = {}
    for n, d in items:
        idx[n] = (len(d), 0)
    validate_manifest(loads(mbytes), sums, idx)
    mt = int(os.environ.get("SOURCE_DATE_EPOCH", "0") or 0)
    write_tar(out_path, items, mt)
    return manifest
