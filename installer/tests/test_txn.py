# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
import json
import os
import shutil
import unittest

from common import (KEYS, PUB, QML, STOCK_QML, RootCase, build, forge, gdh, gdh_dir_names, make_spec, profile, run, sha,
                    tree, write)
from gdh import bundle as B, txn
from gdh import ed25519
from gdh.errors import FaultInjected, Refused, VerifyFailure
from gdh.state import Store
from gdh.util import loads

GDH = "/home/meego/.gdh"
ALPHA = "/home/meego/alpha/bin/alpha"
CONF = "/app/data/alpha.conf"
HOOK = "/home/meego/alpha_hooks/boot.sh"


def rd(path):
    f = open(path, "rb")
    try:
        return f.read()
    finally:
        f.close()


class TestInstall(RootCase):
    def install(self, bundle=None, root=None, *extra):
        return gdh(root or self.root, "install", bundle or self.bundle(), "--yes", *extra)

    def assert_clean(self, root=None):
        """.gdh holds at most logs/."""
        names = gdh_dir_names(root or self.root)
        self.assertTrue(set(names) <= set(["logs", "lock"]), names)

    def test_install_status_uninstall_leaves_tree_byte_identical(self):
        before = tree(self.root)
        self.assertNotIn("app/data", before)             # absent dirs are part of the comparison
        rc, out = self.install()
        self.assertEqual(rc, 0, out)
        self.assertEqual(rd(self.root + ALPHA), b"payload alpha.bin a\n")
        self.assertEqual(os.stat(self.root + ALPHA).st_mode & 0o777, 0o755)
        self.assertTrue(os.path.isfile(self.root + HOOK))
        self.assertNotEqual(tree(self.root), before)
        self.assertEqual(rd(self.root + QML), STOCK_QML)              # factory file itself untouched
        rc, out = gdh(self.root, "status")
        self.assertEqual(rc, 0, out)
        self.assertIn("alpha 0.1.0", out)
        self.assertIn("integrity: OK", out)
        rc, out = gdh(self.root, "uninstall", "--all", "--yes")
        self.assertEqual(rc, 0, out)
        self.assertEqual(tree(self.root), before)
        self.assert_clean()
        self.assertEqual(gdh(self.root, "status")[1].strip(), "not installed")

    def test_pins_and_overlay_file(self):
        self.install()
        pins = rd(self.root + GDH + "/pins.env").decode().strip().split("\n")
        self.assertEqual(len(pins), 2)
        target, stock, result, ov = pins[1].split()
        self.assertEqual((target, stock), (QML, sha(STOCK_QML)))
        self.assertEqual(sha(rd(self.root + ov)), result)
        self.assertIn(b"carplay", rd(self.root + ov))

    def test_status_detects_modification(self):
        self.install()
        write(self.root, ALPHA, b"tampered")
        rc, out = gdh(self.root, "status")
        self.assertEqual(rc, 3)
        self.assertIn("INTEGRITY", out)
        rc, out = self.install(self.bundle(version="0.2.0", content_tag="b"))
        self.assertEqual(rc, 2)                          # existing install must match state.json
        self.assertIn("uninstall", out)

    def test_reinstall_same_bundle_is_noop(self):
        b = self.bundle()
        self.install(b)
        snap = tree(self.root, skip=())
        rc, out = self.install(b)
        self.assertEqual(rc, 0)
        self.assertIn("already installed", out)
        self.assertEqual(sorted(tree(self.root, skip=())), sorted(snap))

    def test_expect_old_mismatch_refuses_before_any_write(self):
        write(self.root, ALPHA, b"someone else's file")
        before = tree(self.root, skip=())
        rc, out = self.install()
        self.assertEqual(rc, 2, out)
        self.assertIn("expect_old mismatch", out)
        self.assertEqual(tree(self.root, skip=()), before)       # not even .gdh/logs was created
        self.assertFalse(os.path.exists(self.root + GDH))

    def test_expect_old_accepts_listed_hash(self):
        write(self.root, ALPHA, b"legacy")
        spec = make_spec(self.tmp, hooks=False, overlay=False)
        import json
        j = loads(rd(spec + "/bundle.in.json"))
        j["components"][0]["files"][0]["expect_old"] = ["absent", sha(b"legacy")]
        from gdh.util import dumps
        write("", spec + "/bundle.in.json", dumps(j))
        before = tree(self.root)
        self.assertEqual(self.install(build(self.tmp, spec))[0], 0)
        self.assertEqual(gdh(self.root, "uninstall", "--all", "--yes")[0], 0)
        self.assertEqual(tree(self.root), before)
        self.assertEqual(rd(self.root + ALPHA), b"legacy")

    def test_gate_refusal_exit_4_and_no_writes(self):
        write(self.root, "/etc/rc.local", b"different")
        before = tree(self.root, skip=())
        rc, out = self.install()
        self.assertEqual(rc, 4, out)
        self.assertIn("unsupported", out)
        self.assertEqual(tree(self.root, skip=()), before)

    def test_unproven_needs_override(self):
        b = build(self.tmp, make_spec(self.tmp, profiles=[profile(proven=False)]))
        self.assertEqual(self.install(b)[0], 4)
        self.assertEqual(self.install(b, None, "--allow-unproven")[0], 0)

    def test_overlay_target_outside_ui_is_refused(self):
        spec = make_spec(self.tmp, hooks=False, overlay=True)
        with open(os.path.join(spec, "bundle.in.json")) as stream:
            data = json.load(stream)
        data["components"][0]["overlays"][0]["target"] = "/etc/sudoers"
        with open(os.path.join(spec, "bundle.in.json"), "w") as stream:
            json.dump(data, stream)
        self.assertRaises(Refused, build, self.tmp, spec)

    def test_symlinked_parent_dst_is_refused(self):
        os.symlink("../../etc", self.root + "/home/meego/link")
        before = tree(self.root)
        spec = make_spec(self.tmp, hooks=False, overlay=False,
                         files=[("/home/meego/link/evil", "evil.bin", "0644")])
        b = build(self.tmp, spec)
        rc, out = self.install(b)
        self.assertEqual(rc, 2, out)
        self.assertIn("symlinked path component", out)
        self.assertFalse(os.path.exists(self.root + "/etc/evil"))
        self.assertEqual(tree(self.root), before)

    def test_overlay_stock_mismatch_is_incompatible(self):
        # profile does not pin the QML (fingerprint dropped) but the bundle's stock hash must still hold
        p = profile()
        del p["fingerprints"][QML]
        write(self.root, QML, b"Item { other }\n")
        b = build(self.tmp, make_spec(self.tmp, profiles=[p], deps={"exact": [], "behaviour": []}))
        rc, out = self.install(b)
        self.assertEqual(rc, 4, out)
        self.assertIn("overlay target", out)

    def test_upgrade_creates_slot_and_rollback_restores(self):
        self.install(self.bundle(version="0.1.0", content_tag="a"))
        v1 = tree(self.root, skip=("home/meego/.gdh",))
        st1 = rd(self.root + GDH + "/state.json")
        self.assertEqual(gdh(self.root, "status")[0], 0)
        files2 = [("/home/meego/alpha/bin/alpha", "alpha.bin", "0755")]        # alpha.conf dropped
        rc, out = self.install(self.bundle(version="0.2.0", content_tag="b", files=files2))
        self.assertEqual(rc, 0, out)
        self.assertEqual(rd(self.root + ALPHA), b"payload alpha.bin b\n")
        self.assertFalse(os.path.exists(self.root + CONF))                     # no longer shipped
        s = Store(self.root)
        self.assertEqual(s.slot_numbers(), [1, 2])
        self.assertEqual(loads(rd(self.root + GDH + "/state.json"))["components"]["alpha"]["version"], "0.2.0")
        rc, out = gdh(self.root, "rollback", "--yes")
        self.assertEqual(rc, 0, out)
        self.assertEqual(tree(self.root), v1)
        self.assertEqual(rd(self.root + GDH + "/state.json"), st1)
        self.assertEqual(Store(self.root).slot_numbers(), [1])
        self.assertEqual(gdh(self.root, "status")[0], 0)
        # rolling back slot 1 is the install itself: back to factory
        before = tree(self.root)
        rc, out = gdh(self.root, "rollback", "--yes")
        self.assertEqual(rc, 0, out)
        self.assertFalse(os.path.exists(self.root + ALPHA))
        self.assertEqual(gdh(self.root, "rollback", "--yes")[0], 2)            # nothing left

    def test_partial_uninstall_keeps_a_rollback_slot(self):
        spec = make_spec(self.tmp, hooks=False, overlay=False,
                         files=[("/home/meego/alpha/bin/alpha", "alpha.bin", "0755")])
        with open(os.path.join(spec, "bundle.in.json")) as stream:
            data = json.load(stream)
        beta = json.loads(json.dumps(data["components"][0]))
        beta["id"] = "beta"
        beta["files"] = [{"src": "payload/alpha.bin", "dst": "/home/meego/beta/bin/beta",
                          "mode": "0755", "expect_old": ["absent"]}]
        data["components"].append(beta)
        with open(os.path.join(spec, "bundle.in.json"), "w") as stream:
            json.dump(data, stream)
        b = build(self.tmp, spec)
        self.assertEqual(self.install(b)[0], 0)
        self.assertEqual(Store(self.root).slot_numbers(), [1])
        rc, out = gdh(self.root, "uninstall", "alpha", "--yes")
        self.assertEqual(rc, 0, out)
        self.assertEqual(Store(self.root).slot_numbers(), [1, 2])
        rc, out = gdh(self.root, "rollback", "--yes")
        self.assertEqual(rc, 0, out)
        self.assertEqual(gdh(self.root, "status")[0], 0)
        self.assertTrue(os.path.isfile(self.root + ALPHA))

    def test_rollback_after_partial_uninstall_restores_disjoint_component(self):
        self.assertEqual(self.install(self.bundle(hooks=False, overlay=False))[0], 0)
        spec = make_spec(self.tmp, hooks=False, overlay=False,
                         files=[("/home/meego/beta/bin/beta", "alpha.bin", "0755")])
        path = os.path.join(spec, "bundle.in.json")
        manifest = loads(rd(path))
        manifest["components"][0]["id"] = "beta"
        from gdh.util import dumps
        write("", path, dumps(manifest))
        self.assertEqual(self.install(build(self.tmp, spec))[0], 0)
        before = tree(self.root)
        self.assertEqual(gdh(self.root, "uninstall", "alpha", "--yes")[0], 0)
        self.assertEqual(gdh(self.root, "rollback", "--yes")[0], 0)
        self.assertEqual(tree(self.root), before)
        self.assertEqual(gdh(self.root, "status")[0], 0)

    def test_upgrade_dropping_overlay_removes_activation_and_overlay(self):
        self.assertEqual(self.install()[0], 0)
        actdir = self.root + GDH + "/activations"
        self.assertEqual(len(os.listdir(actdir)), 2)
        overlay = os.path.join(self.root + GDH, "overlays", QML.replace("/", "%2F"))
        self.assertTrue(os.path.exists(overlay))
        rc, out = self.install(self.bundle(version="0.2.0", overlay=False))
        self.assertEqual(rc, 0, out)
        self.assertEqual(os.listdir(actdir), [])
        self.assertFalse(os.path.exists(overlay))
        self.assertEqual(gdh(self.root, "status")[0], 0)

    def test_bad_activation_signature_is_refused(self):
        path = self.bundle()
        b = B.open_bundle(path)
        members = dict((n, b.read(n)) for n in b.index
                       if n not in (B.M_SUMS, B.M_SIG))
        manifest = loads(members["bundle.json"])
        sig_name = manifest["activation"][0]["sig"]
        members[sig_name] = json.dumps(
            {"alg": "ed25519", "key_id": ed25519.key_id(PUB),
             "sig": "0" * 128}).encode()
        forged = os.path.join(self.tmp, "bad-activation.gdhb")
        forge(forged, members)
        rc, out = gdh(self.root, "install", forged, "--yes")
        self.assertEqual(rc, 2, out)
        self.assertIn("bad signature", out)

    def test_factory_snapshot_immutable_across_upgrades(self):
        self.install(self.bundle(version="0.1.0", content_tag="a"))
        fdir = self.root + GDH + "/factory"
        idx1 = rd(fdir + "/index.json")
        files1 = dict((n, rd(fdir + "/" + n)) for n in os.listdir(fdir) if n != "index.json")
        self.assertIn(sha(STOCK_QML), idx1.decode())
        self.assertEqual(self.install(self.bundle(version="0.2.0", content_tag="b"))[0], 0)
        self.assertEqual(rd(fdir + "/index.json"), idx1)                     # nothing new was touched
        for n, data in files1.items():
            self.assertEqual(rd(fdir + "/" + n), data)
        # now an upgrade that touches a NEW path: old records stay byte-identical, one is appended
        extra = [("/home/meego/alpha/bin/alpha", "alpha.bin", "0755"), ("/app/data/alpha.conf", "alpha.conf", "0644"),
                 ("/home/meego/alpha/extra", "extra.bin", "0644")]
        self.assertEqual(self.install(self.bundle(version="0.3.0", files=extra))[0], 0)
        old, new = loads(idx1), loads(rd(fdir + "/index.json"))
        for p, rec in old["paths"].items():
            self.assertEqual(new["paths"][p], rec)
        self.assertIn("/home/meego/alpha/extra", new["paths"])
        self.assertIsNone(new["paths"]["/home/meego/alpha/extra"]["hash"])
        for n, data in files1.items():
            self.assertEqual(rd(fdir + "/" + n), data)

    def test_uninstall_all_after_upgrades_returns_to_factory(self):
        before = tree(self.root)
        self.install(self.bundle(version="0.1.0", content_tag="a"))
        self.install(self.bundle(version="0.2.0", content_tag="b"))
        self.install(self.bundle(version="0.3.0", content_tag="c"))
        rc, out = gdh(self.root, "uninstall", "--all", "--yes")
        self.assertEqual(rc, 0, out)
        self.assertEqual(tree(self.root), before)
        self.assert_clean()

    def test_two_components_partial_uninstall(self):
        before = tree(self.root)
        self.install(self.bundle(content_tag="a"))
        spec = make_spec(self.tmp, comp_id="beta", hooks=False, overlay=False,
                         files=[("/home/meego/beta/run", "beta.bin", "0755")])
        self.assertEqual(self.install(build(self.tmp, spec))[0], 0)       # NB: same bundle id: replaces? no, per-component
        st = loads(rd(self.root + GDH + "/state.json"))
        self.assertEqual(sorted(st["components"]), ["alpha", "beta"])
        rc, out = gdh(self.root, "uninstall", "beta", "--yes")
        self.assertEqual(rc, 0, out)
        self.assertFalse(os.path.exists(self.root + "/home/meego/beta"))
        self.assertTrue(os.path.exists(self.root + ALPHA))
        self.assertEqual(sorted(loads(rd(self.root + GDH + "/state.json"))["components"]), ["alpha"])
        self.assertEqual(gdh(self.root, "status")[0], 0)
        self.assertEqual(gdh(self.root, "uninstall", "nosuch", "--yes")[0], 2)
        self.assertEqual(gdh(self.root, "uninstall", "alpha", "--yes")[0], 0)   # last one: full clean
        self.assertEqual(tree(self.root), before)

    def test_dst_owned_by_other_component_refused(self):
        self.install(self.bundle())
        spec = make_spec(self.tmp, comp_id="beta", hooks=False, overlay=False)   # same dsts as alpha
        rc, out = self.install(build(self.tmp, spec))
        self.assertEqual(rc, 2)
        self.assertIn("owned by installed component alpha", out)

    def test_hooks_are_enabled_last_and_removed_first(self):
        # at the moment of the verify fault the hook must not exist yet; at hook-enable all files exist
        os.environ["GDH_FAULT"] = "verify"
        b = self.bundle()
        self.raises(FaultInjected, gdh, self.root, "install", b, "--yes")
        self.assertTrue(os.path.exists(self.root + ALPHA))
        self.assertFalse(os.path.exists(self.root + HOOK))
        self.assertEqual(gdh(self.root, "recover")[0], 5)
        os.environ.pop("GDH_FAULT")
        self.assertEqual(gdh(self.root, "install", b, "--yes")[0], 0)
        os.environ["GDH_FAULT"] = "uninstall-hooks"
        self.raises(FaultInjected, gdh, self.root, "uninstall", "--all", "--yes")
        self.assertFalse(os.path.exists(self.root + HOOK))               # hook already gone,
        self.assertTrue(os.path.exists(self.root + ALPHA))               # files still present
        os.environ.pop("GDH_FAULT")
        self.assertEqual(gdh(self.root, "recover")[0], 5)

    def test_runtime_failure_rolls_back_automatically(self):
        before = tree(self.root)
        orig = txn._verify_entries

        def boom(store, entries):
            if any(e["kind"] == "hook" for e in entries):
                raise VerifyFailure("simulated post-install verification failure")
            return orig(store, entries)
        txn._verify_entries = boom
        try:
            rc, out = self.install()
        finally:
            txn._verify_entries = orig
        self.assertEqual(rc, 3, out)
        self.assertEqual(tree(self.root), before)
        self.assert_clean()

    def test_install_refuses_while_journal_present_and_status_flags_it(self):
        os.environ["GDH_FAULT"] = "stage"
        b = self.bundle()
        self.raises(FaultInjected, gdh, self.root, "install", b, "--yes")
        os.environ.pop("GDH_FAULT")
        rc, out = gdh(self.root, "install", b, "--yes")
        self.assertEqual(rc, 2)
        self.assertIn("recover", out)
        self.assertEqual(gdh(self.root, "status")[0], 2)
        self.assertEqual(gdh(self.root, "recover")[0], 5)
        self.assertEqual(gdh(self.root, "recover")[0], 0)                # second time: nothing to do
        self.assertEqual(gdh(self.root, "install", b, "--yes")[0], 0)

    def test_confirmation_required_without_yes(self):
        rc, out = gdh(self.root, "install", self.bundle())
        self.assertEqual(rc, 2)
        self.assertIn("--yes", out)
        self.assertFalse(os.path.exists(self.root + GDH))

    def test_key_rotation_in_bundle(self):
        from gdh import ed25519
        newpub = ed25519.public_key(b"\x21" * 32)
        spec = make_spec(self.tmp, hooks=False, overlay=False)
        os.makedirs(spec + "/keys")
        from gdh.util import dumps
        write("", spec + "/keys/rotate.json", dumps({"add": [ed25519.hexlify(newpub)], "revoke": []}))
        self.assertEqual(self.install(build(self.tmp, spec))[0], 0)
        kid = ed25519.key_id(newpub)
        self.assertTrue(os.path.exists(self.root + GDH + "/trusted_keys/%s.pub" % kid))
        self.assertEqual(gdh(self.root, "uninstall", "--all", "--yes")[0], 0)
        self.assertFalse(os.path.exists(self.root + GDH + "/trusted_keys"))


FAULTS_INSTALL = ["journal-open", "factory-snapshot", "stage", "backup", "dirs", "apply-file", "apply-file:1",
                  "remove-old", "overlay-write", "pins-write", "verify", "hook-enable", "health", "state-commit", "journal-close"]


class TestCrashRecovery(RootCase):
    def test_corrupt_slot_backup_resets_to_factory_and_clears_journal(self):
        before = tree(self.root)
        v1 = self.bundle(version="0.1.0", content_tag="a")
        v2 = self.bundle(version="0.2.0", content_tag="b")
        self.assertEqual(gdh(self.root, "install", v1, "--yes")[0], 0)
        os.environ["GDH_FAULT"] = "apply-file"
        try:
            self.raises(FaultInjected, gdh, self.root, "install", v2, "--yes")
        finally:
            os.environ.pop("GDH_FAULT", None)
        s = Store(self.root)
        slot = s.slot_numbers()[-1]
        sdir = s.slot_dir(slot)
        victim = "%2Fhome%2Fmeego%2Falpha%2Fbin%2Falpha"
        self.assertTrue(os.path.isfile(os.path.join(sdir, victim)))
        os.remove(os.path.join(sdir, victim))
        rc, out = gdh(self.root, "recover")
        self.assertEqual(rc, 5, out)
        self.assertFalse(os.path.exists(self.root + GDH + "/journal.json"))
        self.assertEqual(gdh(self.root, "status")[1].strip(), "not installed")
        self.assertEqual(tree(self.root), before)

    def test_factory_snapshot_corruption_needs_force_recover(self):
        self.assertEqual(gdh(self.root, "install", self.bundle(version="0.1.0"), "--yes")[0], 0)
        os.environ["GDH_FAULT"] = "apply-file"
        try:
            self.raises(FaultInjected, gdh, self.root, "install",
                        self.bundle(version="0.2.0", content_tag="b"), "--yes")
        finally:
            os.environ.pop("GDH_FAULT", None)
        s = Store(self.root)
        slot = s.slot_numbers()[-1]
        os.remove(os.path.join(s.slot_dir(slot), "%2Fhome%2Fmeego%2Falpha%2Fbin%2Falpha"))
        qml = "%2Fapp%2Fshare%2FAppHomeMenu%2Fqml%2FMain.qml"
        write(self.root, GDH + "/factory/" + qml, b"corrupt factory copy\n")
        write(self.root, QML, b"changed since the factory snapshot\n")
        self.assertEqual(gdh(self.root, "recover")[0], 3)
        self.assertTrue(os.path.exists(self.root + GDH + "/journal.json"))
        rc, out = gdh(self.root, "recover", "--force")
        self.assertEqual(rc, 3, out)
        self.assertIn("manual restoration required", out)
        self.assertFalse(os.path.exists(self.root + GDH + "/journal.json"))

    def test_lost_published_slot_recovers_using_factory_inventory(self):
        before = tree(self.root)
        gdh(self.root, "install", self.bundle(), "--yes")
        os.environ["GDH_FAULT"] = "apply-file"
        try:
            self.raises(FaultInjected, gdh, self.root, "install",
                        self.bundle(version="0.2.0", content_tag="b"), "--yes")
        finally:
            os.environ.pop("GDH_FAULT", None)
        os.remove(os.path.join(Store(self.root).slot_dir(2), "index.json"))
        self.assertEqual(gdh(self.root, "recover")[0], 5)
        self.assertEqual(tree(self.root), before)

    def test_missing_factory_inventory_cannot_report_uninstall_success(self):
        self.assertEqual(gdh(self.root, "install", self.bundle(), "--yes")[0], 0)
        p = self.root + GDH + "/factory/index.json"
        os.remove(p)
        rc, out = gdh(self.root, "uninstall", "--all", "--yes")
        self.assertEqual(rc, 3, out)
        self.assertIn("factory record missing", out)
        self.assertEqual(gdh(self.root, "recover")[0], 3)
        self.assertTrue(os.path.exists(self.root + GDH + "/journal.json"))

    def test_mounted_factory_overlay_blocks_mutators(self):
        b = self.bundle()
        self.assertEqual(gdh(self.root, "install", b, "--yes")[0], 0)
        write(self.root, "/proc/mounts", ("fixture %s ext4 rw 0 0\n" % QML).encode("ascii"))
        before = tree(self.root, skip=())
        for args in (("install", b, "--yes"), ("rollback", "--yes"),
                     ("uninstall", "--all", "--yes"), ("recover",)):
            rc, out = gdh(self.root, *args)
            self.assertEqual(rc, 2, out)
            self.assertIn("maintenance mode", out)
        self.assertEqual(tree(self.root, skip=()), before)

    def test_every_named_step_is_covered(self):
        self.assertEqual(sorted(set(f.split(":")[0] for f in FAULTS_INSTALL)), sorted(txn.STEPS))

    def test_first_install_crash_at_every_step_recovers_to_pre_install_tree(self):
        bundle = self.bundle()
        for step in FAULTS_INSTALL:
            root = self.clone_root()
            before = tree(root)
            os.environ["GDH_FAULT"] = step
            self.raises(FaultInjected, gdh, root, "install", bundle, "--yes")
            os.environ.pop("GDH_FAULT")
            self.assertTrue(os.path.exists(root + GDH + "/journal.json"), step)
            rc, out = gdh(root, "recover")
            self.assertEqual(rc, 5, "%s: %s" % (step, out))
            self.assertEqual(tree(root), before, step)
            self.assertTrue(set(gdh_dir_names(root)) <= set(["logs", "lock"]), (step, gdh_dir_names(root)))
            self.assertEqual(gdh(root, "status")[1].strip(), "not installed", step)
            # and the unit is installable again afterwards
            self.assertEqual(gdh(root, "install", bundle, "--yes")[0], 0, step)
            shutil.rmtree(root)

    def test_upgrade_crash_at_every_step_recovers_to_previous_install(self):
        v1, v2 = self.bundle(version="0.1.0", content_tag="a"), self.bundle(
            version="0.2.0", content_tag="b", files=[("/home/meego/alpha/bin/alpha", "alpha.bin", "0755")])
        self.assertEqual(gdh(self.root, "install", v1, "--yes")[0], 0)
        for step in [f for f in FAULTS_INSTALL if f != "apply-file:1"]:
            root = self.clone_root()
            before = tree(root)
            state = rd(root + GDH + "/state.json")
            os.environ["GDH_FAULT"] = step
            self.raises(FaultInjected, gdh, root, "install", v2, "--yes")
            os.environ.pop("GDH_FAULT")
            rc, out = gdh(root, "recover")
            self.assertEqual(rc, 5, "%s: %s" % (step, out))
            self.assertEqual(tree(root), before, step)
            self.assertEqual(rd(root + GDH + "/state.json"), state, step)
            self.assertEqual(Store(root).slot_numbers(), [1], step)
            self.assertEqual(gdh(root, "status")[0], 0, step)
            shutil.rmtree(root)

    def test_uninstall_crash_recovers_forward_to_factory(self):
        bundle = self.bundle()
        before = tree(self.root)
        self.assertEqual(gdh(self.root, "install", bundle, "--yes")[0], 0)
        installed = self.clone_root()
        for step in txn.UNINSTALL_STEPS:
            root = self.clone_dir(installed)
            os.environ["GDH_FAULT"] = step
            self.raises(FaultInjected, gdh, root, "uninstall", "--all", "--yes")
            os.environ.pop("GDH_FAULT")
            rc, out = gdh(root, "recover")
            self.assertEqual(rc, 5, "%s: %s" % (step, out))
            self.assertEqual(tree(root), before, step)
            self.assertTrue(set(gdh_dir_names(root)) <= set(["logs", "lock"]), (step, gdh_dir_names(root)))
            shutil.rmtree(root)

    def test_rollback_crash_recovers_forward(self):
        v1, v2 = self.bundle(version="0.1.0", content_tag="a"), self.bundle(version="0.2.0", content_tag="b")
        gdh(self.root, "install", v1, "--yes")
        want = tree(self.root)
        gdh(self.root, "install", v2, "--yes")
        installed = self.clone_root()
        for step in txn.ROLLBACK_STEPS:
            root = self.clone_dir(installed)
            os.environ["GDH_FAULT"] = step
            self.raises(FaultInjected, gdh, root, "rollback", "--yes")
            os.environ.pop("GDH_FAULT")
            rc, out = gdh(root, "recover")
            self.assertEqual(rc, 5, "%s: %s" % (step, out))
            self.assertEqual(tree(root), want, step)
            self.assertEqual(gdh(root, "status")[0], 0, step)
            shutil.rmtree(root)

    def clone_dir(self, src):
        dst = os.path.join(self.tmp, "c%d" % len(os.listdir(self.tmp)))
        shutil.copytree(src, dst, symlinks=True)
        return dst


if __name__ == "__main__":
    unittest.main()
