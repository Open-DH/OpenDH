# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Pure-Python Ed25519 (RFC 8032): verify and sign.

Extended homogeneous coordinates (X, Y, Z, T), x = X/Z, y = Y/Z, xy = T/Z.
Runs on Python 2.6.4 and 3.x with only hashlib/binascii.  Not constant time:
use `sign` for host-side release signing and tests only.
"""
import binascii
import hashlib

P = 2 ** 255 - 19
Q = 2 ** 252 + 27742317777372353535851937790883648493


def _inv(x):
    return pow(x, P - 2, P)


D = (-121665 * _inv(121666)) % P
SQRT_M1 = pow(2, (P - 1) // 4, P)


def _le_int(bs):
    n = 0
    for b in reversed(bytearray(bs)):
        n = (n << 8) | b
    return n


def _int_le(n, length):
    out = bytearray()
    for _ in range(length):
        out.append(n & 0xFF)
        n >>= 8
    return bytes(out)


def _sha512(*parts):
    h = hashlib.sha512()
    for p in parts:
        h.update(bytes(p))
    return h.digest()


def _add(p1, p2):
    a = (p1[1] - p1[0]) * (p2[1] - p2[0]) % P
    b = (p1[1] + p1[0]) * (p2[1] + p2[0]) % P
    c = 2 * p1[3] * p2[3] * D % P
    d = 2 * p1[2] * p2[2] % P
    e, f, g, h = b - a, d - c, d + c, b + a
    return (e * f % P, g * h % P, f * g % P, e * h % P)


def _mul(s, pt):
    r = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            r = _add(r, pt)
        pt = _add(pt, pt)
        s >>= 1
    return r


def _equal(p1, p2):
    if (p1[0] * p2[2] - p2[0] * p1[2]) % P != 0:
        return False
    if (p1[1] * p2[2] - p2[1] * p1[2]) % P != 0:
        return False
    return True


def _recover_x(y, sign):
    if y >= P:
        return None
    x2 = (y * y - 1) * _inv(D * y * y + 1) % P
    if x2 == 0:
        if sign:
            return None
        return 0
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P != 0:
        x = x * SQRT_M1 % P
    if (x * x - x2) % P != 0:
        return None
    if (x & 1) != sign:
        x = P - x
    return x


_GY = 4 * _inv(5) % P
_GX = _recover_x(_GY, 0)
G = (_GX, _GY, 1, _GX * _GY % P)


def _compress(pt):
    zinv = _inv(pt[2])
    x = pt[0] * zinv % P
    y = pt[1] * zinv % P
    return _int_le(y | ((x & 1) << 255), 32)


def _decompress(bs):
    if len(bs) != 32:
        return None
    y = _le_int(bs)
    sign = y >> 255
    y &= (1 << 255) - 1
    x = _recover_x(y, sign)
    if x is None:
        return None
    return (x, y, 1, x * y % P)


def _expand(secret):
    h = _sha512(secret)
    a = bytearray(h[:32])
    a[0] &= 248
    a[31] &= 127
    a[31] |= 64
    return _le_int(bytes(a)), h[32:]


def public_key(secret):
    """32-byte seed -> 32-byte public key."""
    if len(secret) != 32:
        raise ValueError("secret must be 32 bytes")
    a, _ = _expand(secret)
    return _compress(_mul(a, G))


def sign(secret, msg, pub=None):
    if len(secret) != 32:
        raise ValueError("secret must be 32 bytes")
    a, prefix = _expand(secret)
    if pub is None:
        pub = _compress(_mul(a, G))
    r = _le_int(_sha512(prefix, msg)) % Q
    rs = _compress(_mul(r, G))
    h = _le_int(_sha512(rs, pub, msg)) % Q
    s = (r + h * a) % Q
    return rs + _int_le(s, 32)


def verify(pub, msg, sig):
    """True iff `sig` is a valid Ed25519 signature of `msg` under `pub`."""
    pub = bytes(pub)
    sig = bytes(sig)
    if len(pub) != 32 or len(sig) != 64:
        return False
    a = _decompress(pub)
    if a is None:
        return False
    rs = sig[:32]
    r = _decompress(rs)
    if r is None:
        return False
    s = _le_int(sig[32:])
    if s >= Q:
        return False
    h = _le_int(_sha512(rs, pub, msg)) % Q
    left = _mul(s, G)
    right = _add(r, _mul(h, a))
    return _equal(left, right)


def hexlify(b):
    r = binascii.hexlify(b)
    if not isinstance(r, str):
        r = r.decode("ascii")
    return r


def unhexlify(s):
    if not isinstance(s, str):
        s = str(s)
    return binascii.unhexlify(s.encode("ascii") if not isinstance(s, bytes) else s)


def key_id(pub):
    """First 16 hex chars of SHA-256 of the raw public key."""
    return hashlib.sha256(bytes(pub)).hexdigest()[:16]


# ---------------------------------------------------------------- boot guard CLI
# This file is installed root-owned (for example /rw_data/opendh/verify_pins.py).  It must
# not import the installer or anything under /home/meego: the boot guard runs it as
# root, so its trust path must be root-controlled.
import json
import os
import re
import signal
import stat
import subprocess
import sys
import tempfile

try:
    STRING_TYPES = (basestring,)  # noqa: F821 - Python 2
    _PY2 = True
except NameError:
    STRING_TYPES = (str,)
    _PY2 = False

UI_PREFIX = "/app/share/AppHomeMenu/qml/"
OVERLAY_PREFIX = "/home/meego/.gdh/overlays/"
FIXTURE_KEY_ID = "f1ca0fdac000b0ad"  # mirrors the installer policy
_HEX64 = re.compile(r"^[0-9a-f]{64}\Z")
_HEX128 = re.compile(r"^[0-9a-f]{128}\Z")


def _read_regular(path, limit, base=None):
    """Read bounded regular files. For writable trees, walk using directory fds."""
    dirs = []
    nofollow = os.O_NOFOLLOW | os.O_NONBLOCK
    try:
        if base is not None:
            parts = path.split("/")
            dirs.append(os.open(base, os.O_RDONLY | os.O_DIRECTORY | nofollow))
            for part in parts[:-1]:
                dirs.append(os.open("/proc/self/fd/%d/%s" % (dirs[-1], part),
                                    os.O_RDONLY | os.O_DIRECTORY | nofollow))
            path = "/proc/self/fd/%d/%s" % (dirs[-1], parts[-1])
        fd = os.open(path, os.O_RDONLY | nofollow)
        with os.fdopen(fd, "rb") as stream:
            info = os.fstat(stream.fileno())
            if not stat.S_ISREG(info.st_mode) or info.st_size > limit:
                raise ValueError("unexpected file type or size")
            data = stream.read(limit + 1)
            if len(data) > limit:
                raise ValueError("input too large")
            return data
    finally:
        for fd in reversed(dirs):
            os.close(fd)


def _publish(path, data, mode=0o600):
    """Publish a root-private copy and make it durable before use."""
    parent = os.path.dirname(path)
    fd, temporary = tempfile.mkstemp(prefix=".gdh-", dir=parent)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fchmod(stream.fileno(), mode)
            os.fsync(stream.fileno())
        os.rename(temporary, path)
        parent_fd = os.open(parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(parent_fd)
        finally:
            os.close(parent_fd)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def _pins(pub, data, signature):
    sigdoc = json.loads(signature.decode("utf-8"))
    if sigdoc.get("alg") != "ed25519" or not _HEX128.match(str(sigdoc.get("sig", ""))):
        raise ValueError("signature format")
    if sigdoc.get("key_id") != key_id(pub) or not verify(pub, data, unhexlify(sigdoc["sig"])):
        raise ValueError("signature verification")
    act = json.loads(data.decode("utf-8"))
    pins = act.get("pins")
    if act.get("schema") != "gdh-activation/1" or not isinstance(pins, list) or not 1 <= len(pins) <= 8:
        raise ValueError("activation format")
    targets = set()
    for pin in pins:
        for name, prefix, pattern in (("target", UI_PREFIX, r"[A-Za-z0-9_./-]+\Z"),
                                      ("overlay", OVERLAY_PREFIX, r"[A-Za-z0-9_.%-]+\Z")):
            path = pin.get(name)
            if not isinstance(path, STRING_TYPES) or not path.startswith(prefix):
                raise ValueError("invalid pin path")
            suffix = path[len(prefix):]
            if not re.match(pattern, suffix) or any(p in ("", ".", "..") for p in suffix.split("/")):
                raise ValueError("invalid pin path")
        if not pin["target"].endswith(".qml") or pin["target"] in targets:
            raise ValueError("invalid or duplicate target")
        targets.add(pin["target"])
        for key in ("stock_sha256", "result_sha256"):
            if not _HEX64.match(str(pin.get(key, ""))):
                raise ValueError("invalid pin digest")
    return pins


NATIVE_DIR = "meego/opendh/apps/home_native/"
_NATIVE_NAME = re.compile(r"^(art/)?[A-Za-z0-9_-][A-Za-z0-9._-]*\Z")


def _native(trust, home, state):
    """The signed HOME wheel component: check its list and every file it names, and
    put root-owned copies of exactly those bytes in `state`."""
    data = _read_regular(NATIVE_DIR + "home.manifest", 65536, home)
    sigdoc = json.loads(_read_regular(NATIVE_DIR + "home.manifest.sig", 1024, home).decode("utf-8"))
    pub = unhexlify(_read_regular(trust, 256).decode("ascii").strip())
    if home == "/rw_data/home" and key_id(pub) == FIXTURE_KEY_ID:
        raise ValueError("public test key is restricted to fake roots")
    if (sigdoc.get("alg") != "ed25519" or not _HEX128.match(str(sigdoc.get("sig", "")))
            or sigdoc.get("key_id") != key_id(pub)
            or not verify(pub, data, unhexlify(sigdoc["sig"]))):
        raise ValueError("signature verification")
    doc = json.loads(data.decode("utf-8"))
    files, screens = doc.get("files"), doc.get("screens")
    if (doc.get("schema") != "opendh-home-native/1" or not isinstance(files, dict)
            or not 1 <= len(files) <= 128 or not isinstance(screens, list) or not 1 <= len(screens) <= 8
            or not all(_HEX64.match(str(h)) for h in screens + [doc.get("home_sha256")])):
        raise ValueError("manifest format")
    for name in sorted(files):
        if not _NATIVE_NAME.match(name):
            raise ValueError("file name")
        content = _read_regular(NATIVE_DIR + name, 2 * 1024 * 1024, home)
        if hashlib.sha256(content).hexdigest() != files[name]:
            raise ValueError("file hash mismatch")
        target = os.path.join(state, str(name))
        if not os.path.isdir(os.path.dirname(target)):
            os.mkdir(os.path.dirname(target), 0o755)
        _publish(target, content, 0o755 if name.endswith((".sh", ".wrapper")) else 0o644)
    # What the guard compares: the factory program, the Home screens, and this release.
    return (["release " + hashlib.sha256(data).hexdigest(), "home " + doc["home_sha256"]]
            + ["screen " + h for h in screens])


class _Deadline(Exception):
    pass


def _deadline(signum, frame):
    raise _Deadline()


def _run_bounded(seconds, command):
    """Old MeeGo has Python but may lack a standalone timeout command."""
    child = subprocess.Popen(command, preexec_fn=os.setsid)
    signal.signal(signal.SIGALRM, _deadline)
    signal.alarm(seconds)
    try:
        return child.wait()
    except _Deadline:
        try:
            os.killpg(child.pid, signal.SIGKILL)
        except OSError:
            pass
        return 124
    finally:
        signal.alarm(0)


def main(argv):
    try:
        if len(argv) >= 3 and argv[0] == "--run":
            seconds = int(argv[1])
            if not 1 <= seconds <= 60:
                return 2
            return _run_bounded(seconds, argv[2:])
        if len(argv) == 3 and argv[0] == "--pending":
            if not re.match(r"[1-9][0-9]{0,3}\Z", argv[2]):
                return 1
            _publish(os.path.join(argv[1], "boot_pending"), (argv[2] + "\n").encode("ascii"))
            return 0
        if len(argv) == 4 and argv[0] == "--native":
            sys.stdout.write("\n".join(_native(argv[1], argv[2], argv[3])) + "\n")
            return 0
        stage = len(argv) == 5 and argv[0] == "--stage"
        if stage:
            trust, home, state, name = argv[1:]
            if not re.match(r"[A-Za-z0-9._-]+\.json\Z", name) or len(name) > 225:
                return 1
            data = _read_regular("meego/.gdh/activations/" + name, 65536, home)
            signature = _read_regular("meego/.gdh/activations/" + name + ".sig", 1024, home)
        elif len(argv) == 3:
            trust, activation, signature_path = argv
            data = _read_regular(activation, 65536)
            signature = _read_regular(signature_path, 1024)
        else:
            return 2
        pub = unhexlify(_read_regular(trust, 256).decode("ascii").strip())
        if stage and home == "/rw_data/home" and key_id(pub) == FIXTURE_KEY_ID:
            raise ValueError("public test key is restricted to fake roots")
        lines = []
        for pin in _pins(pub, data, signature):
            source = pin["overlay"]
            result = pin["result_sha256"]
            if stage:
                content = _read_regular("meego/.gdh/overlays/" + source[len(OVERLAY_PREFIX):],
                                        2 * 1024 * 1024, home)
                if hashlib.sha256(content).hexdigest() != result:
                    raise ValueError("overlay file hash mismatch")
                source = os.path.join(state, "overlay-" + result)
                _publish(source, content, 0o444)
            lines.append("%s %s %s %s" % (pin["target"], pin["stock_sha256"], result, source))
        sys.stdout.write("\n".join(lines) + "\n")
        return 0
    except Exception as error:
        sys.stderr.write("gdh verifier: %s\n" % error.__class__.__name__)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
