# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Retained-set listings, approvals tied to the installed set, and taking over
existing files. Python 2.6 and 3."""
import json
import os
import stat
import sys
import unittest

import common
from common import (KEYS, PUB, RootCase, build, gdh, make_spec, rfile, sha, tree, wfile, write)
from gdh import bundle as B, ed25519, retain, state
from gdh.util import dumps

APPS = "/home/meego/opendh/apps"


def comp(spec, cid, version="0.1.0", category=None, requires=(), name=None, legacy=None):
    os.makedirs(spec + "/payload/" + cid)
    wfile(spec + "/payload/%s/bin" % cid, ("%s %s\n" % (cid, version)).encode())
    dst = "%s/%s/bin" % (APPS, cid)
    out = {"id": cid, "version": version, "deps": {"exact": [common.QML]},
           "files": [{"src": "payload/%s/bin" % cid, "dst": dst, "mode": "0755",
                      "expect_old": ["absent"]}]}
    display = {}
    if category:
        display["category"] = category
    if name:
        display["name"] = name
    if display:
        out["display"] = display
    if requires:
        out["requires"] = [{"component": r} for r in requires]
    if legacy:
        out["legacy"] = [{"dst": dst, "sha256": legacy}]
    return out


class Case(RootCase):
    def package(self, specs, version="1.0.0"):
        """specs: [(id, {comp kwargs})]"""
        spec = os.path.join(self.tmp, "spec%d" % len(os.listdir(self.tmp)))
        os.makedirs(spec + "/payload")
        comps = [comp(spec, cid, **kw) for cid, kw in specs]
        wfile(spec + "/bundle.in.json", dumps({"id": "catalog", "version": version,
                                               "profiles": [common.profile()], "components": comps}))
        return build(self.tmp, spec)

    def projection(self):
        return [("manager", dict(category="core", name="Manager")),
                ("projection-runtime", dict(category="system", name="Projection support")),
                ("carplay", dict(category="app", name="CarPlay", requires=["projection-runtime"])),
                ("android-auto", dict(category="app", name="Android Auto",
                                      requires=["projection-runtime"]))]

    def ok(self, *args, **kw):
        rc, text = gdh(self.root, *args)
        self.assertEqual(rc, kw.get("rc", 0), "%r: %s" % (args, text))
        return text

    def finals(self, text):
        return dict((f[2], f) for f in [l.split("\t") for l in text.split("\n")
                                        if l.startswith("final\t")])

    def installed_sha(self, text):
        return [l.split()[1] for l in text.split("\n") if l.startswith("installed-sha256 ")][0]


class TestRetained(Case):
    def test_every_retained_component_and_why(self):
        pkg = self.package(self.projection())
        text = self.ok("check", pkg, "--components", "carplay,projection-runtime,manager")
        rows = self.finals(text)
        self.assertEqual(rows["carplay"][1], "install")
        self.assertEqual(rows["carplay"][5], "chosen now")
        self.assertEqual(rows["projection-runtime"][5], "shared dependency; required by CarPlay")
        self.ok("install", pkg, "--yes")
        text = self.ok("preview", "uninstall", "carplay")
        rows = self.finals(text)
        self.assertEqual(rows["carplay"][1], "remove")
        self.assertEqual(rows["android-auto"][1], "keep")
        self.assertEqual(rows["android-auto"][5], "installed by you")
        self.assertEqual(rows["projection-runtime"][5],
                         "shared dependency; required by Android Auto")
        self.assertEqual(rows["manager"][5], "OpenDH core")
        # the shared part cannot leave while an app needs it
        self.ok("preview", "uninstall", "projection-runtime", rc=2)
        self.ok("uninstall", "projection-runtime", "--yes", rc=2)
        self.ok("uninstall", "carplay", "--yes")
        self.ok("uninstall", "android-auto", "--yes")
        rows = self.finals(self.ok("preview", "uninstall", "manager"))
        self.assertEqual(rows["projection-runtime"][5], "shared support, no app needs it now")
        rows = self.finals(self.ok("preview", "uninstall", "--all"))
        self.assertEqual(sorted(set(r[1] for r in rows.values())), ["remove"])

    def test_preview_writes_nothing_and_rollback_lists_the_previous_set(self):
        pkg = self.package(self.projection())
        self.ok("install", pkg, "--yes", "--components", "carplay,projection-runtime")
        self.ok("install", pkg, "--yes", "--components", "android-auto")
        before = tree(self.root, skip=())
        rows = self.finals(self.ok("preview", "rollback"))
        self.assertEqual(rows["android-auto"][1], "remove")
        self.assertEqual(rows["carplay"][1], "keep")
        self.ok("preview", "recover")
        self.ok("check", pkg, "--keep-selection")
        self.assertEqual(tree(self.root, skip=()), before)

    def test_stale_approval_is_refused_and_changes_nothing(self):
        pkg = self.package(self.projection())
        self.ok("install", pkg, "--yes", "--components", "carplay,projection-runtime")
        seen = self.installed_sha(self.ok("preview", "uninstall", "carplay"))
        self.ok("install", pkg, "--yes", "--components", "android-auto")
        before = tree(self.root, skip=())
        for args in (("uninstall", "carplay"), ("uninstall", "--all"), ("rollback",),
                     ("install", pkg), ("update", "--bundle", pkg)):
            text = self.ok(*(args + ("--yes", "--expected-installed", seen)), **{"rc": 2})
            self.assertIn("review", text)
        self.ok("restore", pkg, "--components", "carplay", "--yes", "--expected-installed", seen,
                rc=2)
        after = tree(self.root, skip=())
        self.assertEqual(dict((k, v) for k, v in after.items() if ".gdh" not in k),
                         dict((k, v) for k, v in before.items() if ".gdh" not in k))
        now = self.installed_sha(self.ok("preview", "uninstall", "carplay"))
        self.ok("uninstall", "carplay", "--yes", "--expected-installed", now)

    def test_keep_selection_approval_covers_components_outside_the_package(self):
        pkg = self.package(self.projection())
        self.ok("install", pkg, "--yes")
        other = self.package([("manager", dict(category="core", name="Manager", version="0.2.0"))],
                             "1.0.1")
        text = self.ok("check", other, "--keep-selection")
        rows = self.finals(text)
        self.assertEqual(rows["manager"][1], "update")
        self.assertEqual(sorted(rows), ["android-auto", "carplay", "manager", "projection-runtime"])
        sel = [l.split()[1] for l in text.split("\n") if l.startswith("selection-sha256 ")][0]
        self.ok("uninstall", "carplay", "--yes")          # not in `other` at all
        text = self.ok("update", "--bundle", other, "--keep-selection", "--yes",
                       "--expected-selection", sel, rc=2)
        self.assertIn("changed", text)

    def test_long_list(self):
        many = [("app%02d" % i, {}) for i in range(40)]
        pkg = self.package(many)
        rows = self.finals(self.ok("check", pkg))
        self.assertEqual(len(rows), 40)
        self.ok("install", pkg, "--yes")
        rows = self.finals(self.ok("preview", "uninstall", "app07"))
        self.assertEqual(len(rows), 40)
        self.assertEqual([r[1] for r in rows.values()].count("keep"), 39)

    def test_partial_repair_is_listed_and_exact_version_only(self):
        pkg = self.package(self.projection())
        self.ok("install", pkg, "--yes")
        dst = APPS + "/carplay/bin"
        write(self.root, dst, b"damaged")
        rows = self.finals(self.ok("check", pkg, "--keep-selection"))
        self.assertEqual(rows["carplay"][1], "repair")
        self.assertEqual(rows["android-auto"][1], "keep")
        newer = self.package([("carplay", dict(version="0.2.0", category="app"))], "2.0.0")
        self.ok("restore", newer, "--components", "carplay", "--yes", rc=2)
        self.ok("check", newer, "--keep-selection", rc=2)
        self.assertEqual(rfile(self.root + dst), b"damaged")
        os.environ["GDH_FAULT"] = "restore-kept"       # cut off before any write
        self.raises(Exception, gdh, self.root, "restore", pkg, "--components", "carplay", "--yes")
        del os.environ["GDH_FAULT"]
        self.assertEqual(self.ok("recover").strip(), "nothing to recover")   # not a transaction
        self.assertEqual(rfile(self.root + dst), b"damaged")
        self.ok("restore", pkg, "--components", "carplay", "--yes")
        self.assertEqual(rfile(self.root + dst), b"carplay 0.1.0\n")

    def test_failed_verification_of_a_package_changes_nothing(self):
        pkg = self.package(self.projection())
        self.ok("install", pkg, "--yes")
        write(self.root, APPS + "/carplay/bin", b"damaged")
        data = rfile(pkg).replace(b"carplay 0.1.0\n", b"carplay 6.6.6\n")
        wfile(pkg, data)
        before = tree(self.root, skip=())
        self.ok("restore", pkg, "--components", "carplay", "--yes", rc=3)
        self.ok("check", pkg, "--keep-selection", rc=3)
        self.assertEqual(tree(self.root, skip=()), before)


class TestCompat(Case):
    DASH = APPS + "/dashboard/bin"
    OLD = b"dashboard built and copied by hand\n"

    def pkg(self, **kw):
        kw.setdefault("legacy", [sha(self.OLD)])
        return self.package([("dashboard", kw)])

    def token(self, text):
        return [l.split("--adopt ")[1] for l in text.split("\n") if l.startswith("approve\t")][0]

    def test_report_then_approve_then_restore(self):
        write(self.root, self.DASH, self.OLD, 0o700)
        write(self.root, APPS + "/dashboard/user.conf", b"mine", 0o600)
        pkg = self.pkg()
        before = tree(self.root, skip=())
        text = self.ok("compat", pkg)
        self.assertEqual(tree(self.root, skip=()), before)
        self.assertIn("path\tdashboard\t%s\treviewed\tmode 0700" % self.DASH, text)
        self.ok("install", pkg, "--yes", rc=2)            # recognised is not approved
        token = self.token(text)
        self.ok("update", "--bundle", pkg, "--yes", "--adopt", token, rc=2)
        os.environ["GDH_FAULT"] = "apply-file"
        self.raises(Exception, gdh, self.root, "install", pkg, "--yes", "--adopt", token)
        del os.environ["GDH_FAULT"]
        self.ok("recover", rc=5)
        self.assertEqual(rfile(self.root + self.DASH), self.OLD)
        self.assertEqual(stat.S_IMODE(os.stat(self.root + self.DASH).st_mode), 0o700)
        self.ok("install", pkg, "--yes", "--adopt", token)
        self.assertEqual(rfile(self.root + self.DASH), b"dashboard 0.1.0\n")
        self.assertIn("component\tdashboard\tmanaged", self.ok("compat", pkg))
        self.ok("uninstall", "--all", "--yes")
        self.assertEqual(tree(self.root), dict((k, v) for k, v in before.items()
                                               if not k.startswith("home/meego/.gdh")))

    def test_identical_bytes_still_need_approval_and_approval_is_exact(self):
        write(self.root, self.DASH, b"dashboard 0.1.0\n", 0o644)
        pkg = self.pkg()
        text = self.ok("compat", pkg)
        self.assertIn("\tidentical\t", text)
        self.ok("install", pkg, "--yes", rc=2)
        token = self.token(text)
        os.chmod(self.root + self.DASH, 0o755)            # changed after review
        out = self.ok("install", pkg, "--yes", "--adopt", token, rc=2)
        self.assertIn("review", out.lower() + " review")
        self.ok("install", pkg, "--yes", "--adopt", "dashboard=" + "0" * 64, rc=2)
        self.ok("install", pkg, "--yes", "--adopt", "other=" + "0" * 64, rc=2)

    def test_changed_foreign_linked_and_foreign_ownership_are_blocked(self):
        pkg = self.pkg()
        write(self.root, self.DASH, b"owner's own build", 0o755)
        before = tree(self.root, skip=())
        text = self.ok("compat", pkg, rc=2)
        self.assertIn("\tunknown\t", text)
        self.assertNotIn("approve\t", text)
        self.ok("install", pkg, "--yes", "--adopt", "dashboard=" + "0" * 64, rc=2)
        self.assertEqual(tree(self.root, skip=()), before)
        os.remove(self.root + self.DASH)
        write(self.root, self.DASH, self.OLD)
        os.link(self.root + self.DASH, self.root + APPS + "/dashboard/second")
        self.assertIn("\tother-account\t", self.ok("compat", pkg, rc=2))
        self.ok("install", pkg, "--yes", rc=2)
        os.remove(self.root + APPS + "/dashboard/second")
        os.remove(self.root + self.DASH)
        os.symlink("/etc/rc.local", self.root + self.DASH)
        self.assertIn("\tunsafe\t", self.ok("compat", pkg, rc=2))

    def test_startup_script_pins_and_factory_screen(self):
        write(self.root, self.DASH, self.OLD)
        script = "/home/meego/ao_mods/recovery_boot.sh"
        write(self.root, script, ('hash_is "$D/bin" %s\n' % sha(self.OLD)).encode())
        pkg = self.pkg()
        before = tree(self.root, skip=())
        text = self.ok("compat", pkg, rc=2)
        self.assertIn("blocker\tdashboard\t%s pins the current %s" % (script, self.DASH), text)
        self.assertIn("untouched\t%s\t" % script, text)
        self.assertNotIn("approve\t", text)
        self.ok("check", pkg, rc=2)
        self.assertEqual(tree(self.root, skip=()), before)
        os.remove(self.root + self.DASH)
        write(self.root, script, ('Q=%s\n' % common.QML).encode())
        ov = build(self.tmp, make_spec(self.tmp))
        out = self.ok("install", ov, "--yes", rc=2)
        self.assertIn("already places its own copy", out)
        self.assertEqual(rfile(self.root + common.QML), common.STOCK_QML)

    def test_earlier_factory_record_is_not_overwritten(self):
        pkg = self.package([("dashboard", dict(legacy=[sha(self.OLD)])), ("hello", {})])
        self.ok("install", pkg, "--yes")
        self.ok("uninstall", "dashboard", "--yes", rc=2)     # protected
        pkg = self.package([("extra", dict(legacy=[sha(self.OLD)])), ("hello", {})], "1.0.1")
        self.ok("install", pkg, "--yes", "--components", "extra")
        self.ok("uninstall", "extra", "--yes")
        write(self.root, APPS + "/extra/bin", self.OLD)
        self.assertIn("\trecord-conflict\t", self.ok("compat", pkg, "--components", "extra", rc=2))

    def test_legacy_must_name_a_shipped_file(self):
        spec = make_spec(self.tmp)
        doc = json.loads(rfile(spec + "/bundle.in.json").decode("utf-8"))
        doc["components"][0]["legacy"] = [{"dst": "/home/meego/elsewhere/x", "sha256": ["0" * 64]}]
        wfile(spec + "/bundle.in.json", dumps(doc))
        self.raises(Exception, build, self.tmp, spec)


if __name__ == "__main__":
    unittest.main()
