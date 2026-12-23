# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0 AND BSD-3-Clause
#
# The curve arithmetic, sign and verify are adapted from the sample code in IETF RFC 8032, section
# 6 (S. Josefsson, I. Liusvaara). Please reproduce this note if possible. That code is under the
# Revised BSD License:
#
# Copyright (c) 2017 IETF Trust and the persons identified as authors of the code. All rights
# reserved.
#
# Redistribution and use in source and binary forms, with or without modification, are permitted
# provided that the following conditions are met:
#
# - Redistributions of source code must retain the above copyright notice, this list of conditions
#   and the following disclaimer.
#
# - Redistributions in binary form must reproduce the above copyright notice, this list of
#   conditions and the following disclaimer in the documentation and/or other materials provided
#   with the distribution.
#
# - Neither the name of Internet Society, IETF or IETF Trust, nor the names of specific
#   contributors, may be used to endorse or promote products derived from this software without
#   specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR
# IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND
# FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
# CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
# CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
# SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
# THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
# OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
# POSSIBILITY OF SUCH DAMAGE.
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
