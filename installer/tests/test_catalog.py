# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""`gdh catalog`, per-component selection, conflicts and display metadata."""
import os
import tempfile
import unittest

from common import (B, KID, RootCase, build, dumps, gdh, profile, signer, tree,
                    wfile, write, QML)

from gdh.util import loads


def comp(spec, cid, version="1.0.0", **extra):
    name = "%s-%s.bin" % (cid, version)
    wfile(spec + "/payload/" + name, ("payload %s %s\n" % (cid, version)).encode())
    doc = {"id": cid, "version": version, "deps": {"exact": [], "behaviour": []}, "flags": [],
           "files": [{"src": "payload/" + name, "dst": "/home/meego/%s/app.bin" % cid,
                      "mode": "0755", "expect_old": ["absent"]}]}
    doc.update(extra)
    return doc


class Case(RootCase):
    def package(self, comps, version="1.0.0", profiles=None, name="suite"):
        spec = tempfile.mkdtemp(prefix="gdhspec", dir=self.tmp)
        os.mkdir(spec + "/payload")
        built = [comp(spec, *c[:2], **(c[2] if len(c) > 2 else {})) for c in comps]
        wfile(spec + "/bundle.in.json", dumps(
            {"id": "opendh-suite", "version": version,
             "profiles": profiles or [profile()], "components": built}))
        media = self.root + "/media/front_usb/STICK"
        if not os.path.isdir(media):
            os.makedirs(media)
        out = "%s/%s-%s.gdhb" % (media, name, version)
        B.build_bundle(spec, signer(), out, created="2000-01-01T00:00:00Z")
        return out

    def catalog(self):
        rc, text = gdh(self.root, "catalog")
        self.assertEqual(rc, 0, text)
        out = {}
        for line in text.split("\n"):
            fields = line.split("\t")
            rec = dict(f.split("=", 1) for f in fields[1:])
            out.setdefault(fields[0], []).append(rec)
        self.assertIn("end", out)
        out["apps"] = dict((a["id"], a) for a in out.get("app", []))
        return out

    def mount(self):
        write(self.root, "/proc/mounts",
              ("x %s none rw 0 0\n" % QML).encode())


SUITE = [("carplay", "1.0.0", {"display": {"name": "CarPlay", "icon": "carplay",
                                           "summary": "Your iPhone"}}),
         ("media", "1.0.0", {"display": {"name": "Media"}}),
         ("dashboard", "1.0.0", {"requires": [{"component": "carplay"}]})]


class TestCatalog(Case):
    def test_empty_unit_lists_the_drive_and_writes_nothing(self):
        self.package(SUITE)
        before = tree(self.root, skip=())
        cat = self.catalog()
        self.assertEqual(before, tree(self.root, skip=()))
        self.assertEqual(sorted(cat["apps"]), ["carplay", "dashboard", "media"])
        self.assertEqual(cat["apps"]["carplay"]["name"], "CarPlay")
        self.assertEqual(cat["apps"]["carplay"]["status"], "available")
        self.assertEqual(cat["apps"]["carplay"]["compatible"], "yes")
        self.assertEqual(cat["apps"]["dashboard"]["requires"], "carplay:")
        self.assertEqual(cat["package"][0]["status"], "ok")
        self.assertEqual(cat["package"][0]["key"], KID)
        self.assertEqual(cat["state"][0]["installed"], "no")

    def test_no_drive(self):
        cat = self.catalog()
        self.assertEqual(cat["unit"][0]["drive"], "no")
        self.assertEqual(cat["apps"], {})

    def test_an_empty_drive_is_seen_at_the_factory_mount_path(self):
        write(self.root, "/proc/mounts",
              b"/dev/sdb1 /rw_data/media/front_usb/STICK vfat rw 0 0\n")
        self.assertEqual(self.catalog()["unit"][0]["drive"], "yes")

    def test_damaged_and_incompatible_packages_are_named(self):
        path = self.package(SUITE)
        with open(path, "r+b") as handle:
            data = handle.read()
            handle.seek(data.index(b"payload media"))
            handle.write(b"PAYLOAD")
        self.package([("other", "1.0.0")], name="other",
                     profiles=[profile(kernel="9.9.9")])
        cat = self.catalog()
        status = dict((p["file"], p["status"]) for p in cat["package"])
        self.assertEqual(status["suite-1.0.0.gdhb"], "damaged")
        self.assertEqual(status["other-1.0.0.gdhb"], "incompatible")
        self.assertEqual(cat["apps"]["other"]["compatible"], "no")

    def test_control_characters_cannot_forge_records(self):
        self.package([("evil", "1.0.0", {"display": {"name": "a\nstate\tinstalled=yes"}})])
        cat = self.catalog()
        self.assertEqual(len(cat["state"]), 1)
        self.assertEqual(cat["apps"]["evil"]["name"], "a state installed=yes")

    def test_update_is_reported_and_display_is_kept(self):
        self.package(SUITE)
        rc, text = gdh(self.root, "update", "--yes", "--bundle",
                       self.root + "/media/front_usb/STICK/suite-1.0.0.gdhb",
                       "--components", "carplay")
        self.assertEqual(rc, 0, text)
        os.remove(self.root + "/media/front_usb/STICK/suite-1.0.0.gdhb")
        cat = self.catalog()
        self.assertEqual(cat["apps"]["carplay"]["name"], "CarPlay")
        self.assertEqual(cat["apps"]["carplay"]["status"], "installed")
        self.package([("carplay", "1.1.0", {"display": {"name": "CarPlay"}})], version="1.1.0")
        cat = self.catalog()
        self.assertEqual(cat["apps"]["carplay"]["status"], "update")
        self.assertEqual(cat["apps"]["carplay"]["installed"], "1.0.0")
        self.assertEqual(cat["apps"]["carplay"]["available"], "1.1.0")


class TestConflictFloor(Case):
    def test_conflicts_require_the_installer_that_enforces_them(self):
        path = self.package([("a", "1.0.0", {"conflicts": ["b"]})])
        self.assertEqual(B.open_bundle(path).read("bundle.json").count(b'"min_installer": "0.3.0"'), 1)


class TestSelection(Case):
    def path(self):
        return self.root + "/media/front_usb/STICK/suite-1.0.0.gdhb"

    def installed(self):
        state = self.root + "/home/meego/.gdh/state.json"
        if not os.path.exists(state):
            return []
        with open(state, "rb") as handle:
            return sorted(loads(handle.read())["components"])

    def test_swap_between_review_and_approval(self):
        import hashlib
        path = self.package(SUITE)
        with open(path, "rb") as stream:
            digest = hashlib.sha256(stream.read()).hexdigest()
        self.assertEqual(self.catalog()["package"][0]["sha256"], digest)
        args = ("--components", "media", "--expected-sha256", digest)
        self.assertEqual(gdh(self.root, "check", path, *args)[0], 0)
        self.package([("media", "2.0.0")])
        for cmd in (("check", path), ("update", "--yes", "--bundle", path),
                    ("restore", path, "--yes")):
            rc, msg = gdh(self.root, *(cmd + args))
            self.assertNotEqual(rc, 0)
            self.assertIn("changed", msg.lower())
            self.assertEqual(self.installed(), [])

    def test_preserve_pending_update(self):
        path = self.package(SUITE)
        self.mount()
        args = ("update", "--yes", "--bundle", path, "--components", "media")
        self.assertEqual(gdh(self.root, *args)[0], 0)
        from pathlib import Path
        state = Path(self.root) / "home/meego/.gdh"
        def staged():
            return [(p.name, p.read_bytes()) for p in [state / "staged.json"] +
                    sorted((state / "inbox").glob("*.gdhb"))]
        before = staged()
        self.assertGreater(len(before), 1)
        self.package([("media", "2.0.0")])
        self.assertNotEqual(gdh(self.root, *args)[0], 0)
        self.assertEqual(before, staged())

    def test_only_the_selected_components_are_installed(self):
        self.package(SUITE)
        rc, text = gdh(self.root, "update", "--yes", "--bundle", self.path(),
                       "--components", "media")
        self.assertEqual(rc, 0, text)
        self.assertEqual(self.installed(), ["media"])
        self.assertFalse(os.path.exists(self.root + "/home/meego/carplay"))
        rc, text = gdh(self.root, "update", "--yes", "--bundle", self.path(),
                       "--components", "carplay,dashboard")
        self.assertEqual(rc, 0, text)
        self.assertEqual(self.installed(), ["carplay", "dashboard", "media"])

    def test_missing_requirement_unknown_id_and_no_bundle_are_refused(self):
        self.package(SUITE)
        for args in (["--bundle", self.path(), "--components", "dashboard"],
                     ["--bundle", self.path(), "--components", "nothing"],
                     ["--bundle", self.path(), "--components", ""],
                     ["--components", "media"]):
            rc, text = gdh(self.root, "update", "--yes", *args)
            self.assertEqual(rc, 2, text)
        self.assertEqual(self.installed(), [])

    def test_conflicts_are_refused(self):
        self.package([("a", "1.0.0", {"conflicts": ["b"]}), ("b", "1.0.0")])
        rc, text = gdh(self.root, "update", "--yes", "--bundle", self.path(),
                       "--components", "a,b")
        self.assertEqual(rc, 2, text)
        self.assertIn("cannot be installed together", text)
        self.assertEqual(gdh(self.root, "update", "--yes", "--bundle", self.path(),
                             "--components", "b")[0], 0)
        self.assertEqual(gdh(self.root, "update", "--yes", "--bundle", self.path(),
                             "--components", "a")[0], 2)
        self.assertEqual(self.installed(), ["b"])

    def test_busy_does_not_publish_drive_removal(self):
        from gdh.state import Store
        from pathlib import Path
        path = self.package(SUITE)
        state = Store(self.root)
        status = Path(state.p("logs", "update-status.json"))
        with state.lock():
            status.parent.mkdir(exist_ok=True, parents=True)
            current = b'{"phase":"copying","safe_to_remove":false}'
            status.write_bytes(current)
            self.assertNotEqual(gdh(self.root, "update", "--yes", "--bundle", path)[0], 0)
            self.assertEqual(status.read_bytes(), current)

    def test_interrupted_partial_selection_is_not_success(self):
        from gdh.state import Store
        from gdh.update import close_interrupted
        from pathlib import Path
        self.assertEqual(gdh(self.root, "update", "--yes", "--bundle", self.package(SUITE),
                             "--components", "carplay")[0], 0)
        state = Store(self.root)
        path = Path(state.p("logs", "update-status.json"))
        last = loads(path.read_bytes())
        for required in ({"carplay": "1.0.0", "media": "1.0.0"}, {"carplay": "2.0.0"}, {}):
            last.update(done=False, phase="installing", selected_versions=required)
            path.write_bytes(dumps(last))
            close_interrupted(state, str(path))
            self.assertFalse(loads(path.read_bytes())["ok"])

    def test_successful_installer_check_binds_archive(self):
        import hashlib
        from pathlib import Path
        path = self.package(SUITE)
        digest = hashlib.sha256(Path(path).read_bytes()).hexdigest()
        rc, text = gdh(self.root, "check", path, "--keep-selection")
        self.assertEqual(rc, 0, text)
        self.assertIn("archive-sha256 " + digest, text)
        self.package([("media", "2.0.0")])
        rc, text = gdh(self.root, "update", "--yes", "--bundle", path, "--keep-selection",
                       "--expected-sha256", digest)
        self.assertNotEqual(rc, 0)
        self.assertEqual(self.installed(), [])

    def test_approval_survives_stage_but_cannot_authorize_different_bytes(self):
        from pathlib import Path
        path = self.package(SUITE)
        self.assertEqual(gdh(self.root, "update", "--yes", "--bundle", path,
                             "--components", "carplay")[0], 0)
        self.mount()
        self.assertEqual(gdh(self.root, "update", "--yes", "--bundle", path,
                             "--components", "media")[0], 0)
        root = Path(self.root) / "home/meego/.gdh"
        before = (root / "staged.json").read_bytes()
        self.assertNotEqual(gdh(self.root, "uninstall", "--all", "--yes", "--at-restart")[0], 0)
        self.assertEqual(before, (root / "staged.json").read_bytes())
        other = self.package([("media", "2.0.0")])
        next((root / "inbox").glob("*.gdhb")).write_bytes(Path(other).read_bytes())
        write(self.root, "/proc/mounts", b"")
        _, text = gdh(self.root, "boot")
        self.assertIn("changed", text.lower())
        self.assertEqual(self.installed(), ["carplay"])

    def test_mounted_selection_is_staged_and_applied_at_boot(self):
        self.package(SUITE)
        # An overlay can only be mounted on a unit that already has something.
        self.assertEqual(gdh(self.root, "update", "--yes", "--bundle", self.path(),
                             "--components", "carplay")[0], 0)
        self.mount()
        rc, text = gdh(self.root, "update", "--yes", "--bundle", self.path(),
                       "--components", "media")
        self.assertEqual(rc, 0, text)
        self.assertEqual(self.installed(), ["carplay"])
        self.assertEqual(self.catalog()["state"][0]["staged_apps"], "media")
        write(self.root, "/proc/mounts", b"")
        rc, text = gdh(self.root, "boot")
        self.assertEqual(rc, 0, text)
        self.assertEqual(self.installed(), ["carplay", "media"])

    def test_conflict_declared_by_the_installed_app_blocks_too(self):
        self.package([("a", "1.0.0", {"conflicts": ["b"]}), ("b", "1.0.0")])
        for cid, want in (("a", 0), ("b", 2)):
            rc, text = gdh(self.root, "update", "--yes", "--bundle", self.path(),
                           "--components", cid)
            self.assertEqual(rc, want, text)
        self.assertEqual(self.installed(), ["a"])

    def test_mounted_removal_of_a_required_app_is_refused_before_restart(self):
        self.package(SUITE)
        self.assertEqual(gdh(self.root, "update", "--yes", "--bundle", self.path())[0], 0)
        self.mount()
        rc, text = gdh(self.root, "uninstall", "carplay", "--yes", "--at-restart")
        self.assertEqual(rc, 2, text)
        self.assertFalse(os.path.exists(self.root + "/home/meego/.gdh/staged.json"))
        rc, text = gdh(self.root, "uninstall", "media", "--yes", "--at-restart")
        self.assertEqual(rc, 0, text)
        self.assertEqual(self.catalog()["state"][0]["staged"], "uninstall")


if __name__ == "__main__":
    unittest.main()
