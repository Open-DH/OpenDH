# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Mutating commands must refuse while another process holds the state lock."""
import os
import sys
import types
import unittest

from common import RootCase, gdh, tree
from gdh import state as gdh_state
from gdh.errors import Refused
from gdh.state import Store


class LockTests(RootCase):
    def test_install_refuses_while_lock_held(self):
        bundle = self.bundle()
        before = tree(self.root)
        lock = Store(self.root).lock()
        lock.__enter__()
        try:
            rc, out = gdh(self.root, "install", bundle, "--yes")
            self.assertEqual(rc, 2, out)
            self.assertIn("in progress", out)
            self.assertEqual(tree(self.root), before)
        finally:
            lock.__exit__(None, None, None)
        rc, out = gdh(self.root, "install", bundle, "--yes")
        self.assertEqual(rc, 0, out)
        self.assertEqual(gdh(self.root, "status")[0], 0)

    def test_lock_is_released_after_command(self):
        store = Store(self.root)
        with store.lock():
            pass
        with store.lock():
            pass

    def test_uninstall_all_keeps_the_lock_file(self):
        bundle = self.bundle()
        self.assertEqual(gdh(self.root, "install", bundle, "--yes")[0], 0)
        self.assertEqual(gdh(self.root, "uninstall", "--all", "--yes")[0], 0)
        self.assertTrue(os.path.isfile(self.root + "/home/meego/.gdh/lock"))
        self.assertEqual(gdh(self.root, "status")[1].strip(), "not installed")


class PortableLockPathTests(RootCase):
    """Exercise the msvcrt fallback's control flow on this (non-Windows) host.

    Real msvcrt is Windows-only, so this suite runs with a fake one: it
    proves the fallback branch added for a module without fcntl takes the
    same enter/exclude/exit path as the fcntl branch, using a fake msvcrt
    that tracks exclusion by the lock file's inode (stable across separate
    open() calls, the way two real processes would contend for the same
    file). Separately confirmed by hand against the real msvcrt on a native
    Windows 11 Python 3.13 host: import, lock-acquire, a second lock refused,
    and release all behave the same way there. Full install, update and
    uninstall have not been run on Windows.
    """

    def _fake_msvcrt(self):
        held = set()
        LK_NBLCK, LK_UNLCK = 1, 0

        def locking(fd, mode, nbytes):
            ino = os.fstat(fd).st_ino
            if mode == LK_NBLCK:
                if ino in held:
                    raise OSError("already locked")
                held.add(ino)
            elif mode == LK_UNLCK:
                held.discard(ino)

        mod = types.ModuleType("msvcrt")
        mod.LK_NBLCK = LK_NBLCK
        mod.LK_UNLCK = LK_UNLCK
        mod.locking = locking
        return mod

    def setUp(self):
        super(PortableLockPathTests, self).setUp()
        self._real_fcntl = gdh_state.fcntl
        self._real_have = gdh_state._HAVE_FCNTL
        self._fake = self._fake_msvcrt()
        sys.modules["msvcrt"] = self._fake
        gdh_state.msvcrt = self._fake
        gdh_state.fcntl = None
        gdh_state._HAVE_FCNTL = False

    def tearDown(self):
        gdh_state.fcntl = self._real_fcntl
        gdh_state._HAVE_FCNTL = self._real_have
        del gdh_state.msvcrt
        del sys.modules["msvcrt"]
        super(PortableLockPathTests, self).tearDown()

    def test_lock_excludes_a_second_holder_and_releases(self):
        store = Store(self.root)
        lock = store.lock()
        lock.__enter__()
        try:
            self.assertRaises(Refused, store.lock().__enter__)
        finally:
            lock.__exit__(None, None, None)
        with store.lock():
            pass

    def test_install_refuses_while_lock_held_fallback_path(self):
        bundle = self.bundle()
        before = tree(self.root)
        lock = Store(self.root).lock()
        lock.__enter__()
        try:
            rc, out = gdh(self.root, "install", bundle, "--yes")
            self.assertEqual(rc, 2, out)
            self.assertIn("in progress", out)
            self.assertEqual(tree(self.root), before)
        finally:
            lock.__exit__(None, None, None)
        rc, out = gdh(self.root, "install", bundle, "--yes")
        self.assertEqual(rc, 0, out)
