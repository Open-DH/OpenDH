# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""The recovery tools stay unless OpenDH is removed completely, and the
Installer's update changes only what is already installed (--keep-selection)."""
import os
import unittest

from common import RootCase, build, dumps, gdh, profile, wfile, write
from gdh.util import loads
from test_lifecycle import read


def path(cid):
    return "/home/meego/%s/bin/%s" % (cid, cid)


class Protection(RootCase):
    def package(self, ids, version="1.0.0", content={}, newer={}):
        spec = os.path.join(self.tmp, "spec-%d" % len(os.listdir(self.tmp)))
        os.makedirs(spec + "/payload")
        comps = []
        for cid in ids:
            v = newer.get(cid, version)
            wfile(spec + "/payload/" + cid,
                  content.get(cid, ("%s %s\n" % (cid, v)).encode("ascii")))
            comps.append({"id": cid, "version": v, "files": [
                {"src": "payload/" + cid, "dst": path(cid), "mode": "0755"}]})
        wfile(spec + "/bundle.in.json", dumps({"id": "kit", "version": version,
                                              "profiles": [profile()], "components": comps}))
        return build(self.tmp, spec)

    def ok(self, *argv):
        rc, out = gdh(self.root, *argv)
        self.assertEqual(rc, 0, out)
        return out

    def refused(self, *argv):
        before = self.have()
        rc, out = gdh(self.root, *argv)
        self.assertNotEqual(rc, 0, out)
        self.assertEqual(before, self.have(), out)
        return out

    def have(self):
        name = self.root + "/home/meego/.gdh/state.json"
        if not os.path.exists(name):
            return []
        return sorted(loads(read(name))["components"])

    def provision(self):
        self.all = self.package(["installer", "dashboard", "manager", "hello", "extra"])
        self.ok("install", self.package(["home-route"]), "--yes")
        self.ok("update", "--bundle", self.all, "--components", "installer,dashboard,manager", "--yes")

    def test_recovery_tools_cannot_be_removed_one_by_one(self):
        self.provision()
        for cid in ("installer", "dashboard", "home-route"):
            self.assertIn("manages and repairs", self.refused("uninstall", cid, "--yes"))
        self.ok("uninstall", "manager", "--yes")
        self.ok("uninstall", "--all", "--yes")
        self.assertEqual([], self.have())

    def test_undo_stops_before_the_recovery_tools(self):
        self.provision()
        self.ok("update", "--bundle", self.all, "--components", "hello", "--yes")
        self.ok("rollback", "--yes")
        self.assertEqual(["dashboard", "home-route", "installer", "manager"], self.have())
        self.assertIn("manages and repairs", self.refused("rollback", "--yes"))

    def test_keep_selection_adds_only_the_manager_and_restores_it(self):
        self.provision()
        self.ok("update", "--bundle", self.all, "--components", "hello", "--yes")
        write(self.root, path("manager"), b"damaged")
        out = self.ok("check", self.all, "--keep-selection")
        self.assertIn("put back", out)
        # The Installer app accepts a check only with these two lines.
        self.assertTrue(out.startswith("bundle kit 1.0.0"), out)
        self.assertIn("check OK", out)
        self.assertEqual(b"damaged", read(self.root + path("manager")))
        self.ok("update", "--bundle", self.all, "--keep-selection", "--yes")
        self.assertEqual(b"manager 1.0.0\n", read(self.root + path("manager")))
        self.assertNotIn("extra", self.have())
        self.ok("uninstall", "manager", "--yes")
        self.ok("update", "--bundle", self.all, "--keep-selection", "--yes")
        self.assertIn("manager", self.have())
        self.assertNotIn("extra", self.have())

    def test_an_undamaged_app_with_different_bytes_does_not_block_the_update(self):
        self.provision()
        self.ok("update", "--bundle", self.all, "--components", "hello", "--yes")
        changed = self.package(["installer", "dashboard", "manager", "hello"],
                               content={"hello": b"rebuilt\n"}, newer={"manager": "1.1.0"})
        self.ok("check", changed, "--keep-selection")
        self.ok("update", "--bundle", changed, "--keep-selection", "--yes")
        self.assertEqual(b"manager 1.1.0\n", read(self.root + path("manager")))

    def test_a_damaged_app_and_another_version_says_which_drive_to_use(self):
        self.provision()
        newer = self.package(["installer", "dashboard", "manager"], newer={"manager": "1.1.0"})
        write(self.root, path("manager"), b"damaged")
        for command in (("check", newer), ("update", "--bundle", newer, "--yes")):
            out = self.refused(*(command + ("--keep-selection",)))
            self.assertIn("use the drive that installed 1.0.0", out)
        self.assertEqual(b"damaged", read(self.root + path("manager")))

    def test_a_restore_followed_by_a_refused_update_says_so(self):
        self.provision()
        newer = self.package(["installer", "dashboard", "manager", "hello"],
                             newer={"hello": "1.1.0"})
        self.ok("update", "--bundle", newer, "--components", "hello", "--yes")
        write(self.root, path("manager"), b"damaged")
        rc, out = gdh(self.root, "update", "--bundle", self.all, "--keep-selection", "--yes")
        self.assertNotEqual(rc, 0, out)                     # hello would be downgraded
        self.assertEqual(b"manager 1.0.0\n", read(self.root + path("manager")))
        status = loads(read(self.root + "/home/meego/.gdh/logs/update-status.json"))
        self.assertEqual("restored-not-updated", status["reason"], status)
        self.assertNotIn("Nothing on your car was changed", status["message"])

    def test_kept_files_survive_removing_everything(self):
        self.provision()
        write(self.root, path("manager"), b"mine")
        self.ok("restore", self.all, "--components", "manager", "--yes")
        self.ok("uninstall", "--all", "--yes")
        self.assertTrue(os.listdir(self.root + "/home/meego/.gdh/replaced"))

    def test_old_installer_review_cannot_expand_after_removal(self):
        self.provision()
        check = self.ok("check", self.all, "--keep-selection")
        tokens = dict(line.split() for line in check.splitlines() if "-sha256 " in line)
        self.ok("uninstall", "--all", "--yes")
        self.refused("update", "--bundle", self.all, "--keep-selection", "--yes",
                     "--expected-sha256", tokens["archive-sha256"],
                     "--expected-selection", tokens["selection-sha256"])
        self.assertEqual(self.have(), [])

    def test_power_loss_during_same_version_repair_rechecks_files(self):
        from gdh.errors import FaultInjected
        self.provision()
        for fault in ("restore-kept", "restore-file"):
            os.chmod(self.root + path("manager"), 0o644)
            os.remove(self.root + path("dashboard"))
            os.environ["GDH_FAULT"] = fault
            try:
                self.assertRaises(FaultInjected, gdh, self.root, "update", "--bundle",
                                  self.all, "--keep-selection", "--yes")
            finally:
                del os.environ["GDH_FAULT"]
            gdh(self.root, "boot")
            status = loads(read(self.root + "/home/meego/.gdh/logs/update-status.json"))
            self.assertEqual((status["done"], status["ok"]), (True, False))
            self.assertEqual(status["reason"], "update-interrupted")
            self.ok("update", "--bundle", self.all, "--keep-selection", "--yes")

    def test_the_catalog_reports_permission_damage_and_protection(self):
        self.provision()
        os.chmod(self.root + path("manager"), 0o644)
        out = self.ok("catalog")
        self.assertIn("wrong permissions", out)
        self.assertIn("protected=yes", [f for line in out.splitlines()
                                       if "id=installer" in line for f in line.split("\t")])


if __name__ == "__main__":
    unittest.main()
