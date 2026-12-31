# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Restore damaged files of an installed component from its own package."""
import os
import unittest

from common import QML, gdh, write
from gdh import txn
from gdh.errors import FaultInjected
from gdh.util import loads
from test_lifecycle import Case, read

ALPHA = "/home/meego/alpha/bin/alpha"
PROBE = "/home/meego/alpha/bin/health.sh"


class Restore(Case):
    def setUp(self):
        Case.setUp(self)
        self.source = self.pkg("0.1.0")
        self.ok("install", self.source, "--yes")
        self.good = read(self.root + ALPHA)
        write(self.root, "/home/meego/alpha/bin/user-notes.txt", b"mine")

    def status_state(self):
        return loads(read(self.root + "/home/meego/.gdh/state.json"))

    def restore(self, bundle=None):
        return gdh(self.root, "restore", bundle or self.source, "--components", "alpha", "--yes")

    def test_modified_missing_and_mode_are_put_back_and_kept(self):
        for damage in ("modified", "missing", "mode"):
            if damage == "modified":
                write(self.root, ALPHA, b"damaged")
            elif damage == "missing":
                os.remove(self.root + ALPHA)
            else:
                os.chmod(self.root + ALPHA, 0o644)
            rc, out = self.restore()
            self.assertEqual(rc, 0, out)
            self.assertEqual(self.good, read(self.root + ALPHA))
            self.assertEqual(0o755, os.stat(self.root + ALPHA).st_mode & 0o777)
            self.assertEqual(b"mine", read(self.root + "/home/meego/alpha/bin/user-notes.txt"))
        kept = os.listdir(self.root + "/home/meego/.gdh/replaced")
        self.assertTrue(kept)
        self.assertEqual(0, self.restore()[0])

    def test_works_with_the_factory_overlay_mounted(self):
        self.ok("uninstall", "--all", "--yes")
        source = self.pkg("0.1.0", overlay=True)
        self.ok("install", source, "--yes")
        # What the boot guard does: the recorded result shows at the factory path.
        record = self.status_state()["components"]["alpha"]["overlays"][QML]
        write(self.root, QML, read(self.root + record["file"]))
        self.mount_overlay()
        write(self.root, ALPHA, b"damaged")
        rc, out = self.restore(source)
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.good, read(self.root + ALPHA))

    def test_interrupted_restore_is_finished_by_running_it_again(self):
        write(self.root, ALPHA, b"damaged")
        os.remove(self.root + PROBE)
        os.environ["GDH_FAULT"] = "restore-file"
        try:
            self.raises(FaultInjected, gdh, self.root, "restore", self.source,
                        "--components", "alpha", "--yes")
        finally:
            del os.environ["GDH_FAULT"]
        txn.reset_faults()
        rc, out = self.restore()
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.good, read(self.root + ALPHA))
        self.assertTrue(os.path.isfile(self.root + PROBE))

    def test_other_version_is_not_a_source(self):
        write(self.root, ALPHA, b"damaged")
        rc, out = self.restore(self.pkg("0.2.0"))
        self.assertNotEqual(rc, 0, out)
        self.assertIn("not the source", out)
        self.assertEqual(b"damaged", read(self.root + ALPHA))

    def test_needs_confirmation_and_an_installed_component(self):
        write(self.root, ALPHA, b"damaged")
        rc, out = gdh(self.root, "restore", self.source, "--components", "alpha")
        self.assertNotEqual(rc, 0, out)
        self.assertEqual(b"damaged", read(self.root + ALPHA))
        rc, out = gdh(self.root, "restore", self.source, "--yes")
        self.assertIn("usage", out)

    def test_link_in_place_of_a_file_is_left_alone(self):
        os.remove(self.root + ALPHA)
        os.symlink("/etc/hostname", self.root + ALPHA)
        rc, out = self.restore()
        self.assertNotEqual(rc, 0, out)
        self.assertTrue(os.path.islink(self.root + ALPHA))


if __name__ == "__main__":
    unittest.main()
