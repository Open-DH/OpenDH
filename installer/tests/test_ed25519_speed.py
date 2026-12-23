# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Measure Ed25519 verify time for a 64-byte message (target < 5 s on the HU's Python 2.6)."""
import sys
import time
import unittest

from common import T
from gdh import ed25519 as e

LIMIT = 5.0


class TestSpeed(T):
    def test_verify_time(self):
        seed = b"\x07" * 32
        msg = b"m" * 64
        pub = e.public_key(seed)
        sig = e.sign(seed, msg, pub)
        t0 = time.time()
        ok = e.verify(pub, msg, sig)
        dt = time.time() - t0
        sys.stdout.write("\ned25519 verify (64-byte message) on Python %s: %.3f s\n"
                         % (sys.version.split()[0], dt))
        self.assertTrue(ok)
        self.assertTrue(dt < LIMIT, "verify took %.2f s" % dt)


if __name__ == "__main__":
    unittest.main()
