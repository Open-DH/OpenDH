# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
import os
import unittest

from common import T
from gdh import ed25519 as e

# RFC 8032 section 7.1, TEST 1-3
VECTORS = [
    ("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
     "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"),
    ("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
     "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
     "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"),
    ("c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
     "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
     "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"),
]
U = e.unhexlify


class TestEd25519(T):
    def test_rfc8032_vectors(self):
        for sk, pk, msg, sig in VECTORS:
            self.assertEqual(e.hexlify(e.public_key(U(sk))), pk)
            self.assertEqual(e.hexlify(e.sign(U(sk), U(msg))), sig)
            self.assertTrue(e.verify(U(pk), U(msg), U(sig)))

    def test_rejects_tampering(self):
        sk, pk, msg, sig = VECTORS[1]
        good = U(sig)
        self.assertFalse(e.verify(U(pk), U("73"), good))                    # other message
        bad = bytearray(good)
        bad[10] ^= 1
        self.assertFalse(e.verify(U(pk), U(msg), bytes(bad)))               # R damaged
        bad = bytearray(good)
        bad[40] ^= 1
        self.assertFalse(e.verify(U(pk), U(msg), bytes(bad)))               # S damaged
        self.assertFalse(e.verify(U(VECTORS[0][1]), U(msg), good))          # other key
        self.assertFalse(e.verify(U(pk), U(msg), good[:63]))                # short
        self.assertFalse(e.verify(U(pk)[:31], U(msg), good))

    def test_rejects_noncanonical_s(self):
        sk, pk, msg, sig = VECTORS[0]
        raw = bytearray(U(sig))
        s = e._le_int(bytes(raw[32:])) + e.Q               # S + L: same point, must be refused
        raw[32:] = bytearray(e._int_le(s, 32))
        self.assertFalse(e.verify(U(pk), U(msg), bytes(raw)))

    def test_rejects_invalid_point_encodings(self):
        sk, pk, msg, sig = VECTORS[0]
        self.assertFalse(e.verify(b"\xff" * 32, U(msg), U(sig)))

    def test_roundtrip_random(self):
        for i in range(3):
            seed = os.urandom(32)
            msg = os.urandom(5 + i * 40)
            pub = e.public_key(seed)
            sig = e.sign(seed, msg, pub)
            self.assertTrue(e.verify(pub, msg, sig))

    def test_cross_check_cryptography(self):
        try:
            from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
            from cryptography.hazmat.primitives import serialization
        except Exception:
            return
        for i in range(4):
            seed = os.urandom(32)
            msg = os.urandom(10 + 50 * i)
            sk = Ed25519PrivateKey.from_private_bytes(seed)
            pub = sk.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
            self.assertEqual(pub, e.public_key(seed))
            self.assertEqual(sk.sign(msg), e.sign(seed, msg))           # deterministic
            self.assertTrue(e.verify(pub, msg, sk.sign(msg)))


if __name__ == "__main__":
    unittest.main()
