# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Mutating commands must refuse while another process holds the state lock."""
import os
import unittest

from common import RootCase, gdh, tree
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
