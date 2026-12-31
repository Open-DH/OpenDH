# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Version policy, dependencies, space, health, boot and the consumer update flow."""
import os
import re
import unittest

from common import INSTALLER, QML, RootCase, build, gdh, make_spec, profile, tree, wfile, write
from gdh import lifecycle, messages, update
from gdh.errors import FaultInjected
from gdh.util import dumps, loads

GDH = "/home/meego/.gdh"
PROBE = "/home/meego/alpha/bin/health.sh"
FILES = [("/home/meego/alpha/bin/alpha", "alpha.bin", "0755"), (PROBE, "health.sh", "0755")]


def read(path):
    f = open(path, "rb")
    try:
        return f.read()
    finally:
        f.close()


class Case(RootCase):
    def pkg(self, version="0.1.0", health=None, probe="exit 0", edit=None, **kw):
        """A bundle with optional lifecycle fields."""
        kw.setdefault("overlay", False)
        spec = make_spec(self.tmp, version=version, files=FILES, content_tag=version, **kw)
        wfile(spec + "/payload/health.sh", ("#!/bin/sh\n%s\n" % probe).encode("ascii"))
        doc = loads(read(spec + "/bundle.in.json"))
        comp = doc["components"][0]
        if health:
            comp["health"] = [{"id": "h-" + w, "when": w, "exec": PROBE, "timeout_s": 5} for w in health]
        if edit:
            edit(comp)
        wfile(spec + "/bundle.in.json", dumps(doc))
        return build(self.tmp, spec)

    def ok(self, *argv):
        rc, out = gdh(self.root, *argv)
        self.assertEqual(rc, 0, out)
        return out

    def fails(self, code, text, *argv):
        rc, out = gdh(self.root, *argv)
        self.assertEqual(rc, code, out)
        self.assertIn(text, out)
        return out

    def status(self):
        rc, out = gdh(self.root, "status", "--json")
        return loads(out)

    def version(self):
        c = self.status()["components"].get("alpha")
        return c and c["version"]

    def mount_overlay(self, on=True):
        write(self.root, "/proc/mounts", ("x %s none ro 0 0\n" % QML).encode("ascii") if on else b"")


class TestMessages(unittest.TestCase):
    def test_every_reason_has_user_text(self):
        used = set()
        for name in os.listdir(os.path.join(INSTALLER, "gdh")):
            if name.endswith(".py") and name != "messages.py":
                src = read(os.path.join(INSTALLER, "gdh", name)).decode("utf-8")
                used.update(re.findall(r'"([a-z]+(?:-[a-z]+)+|busy|refused|incompatible|internal|interrupted|downgrade)"\)', src))
        slugs = set(s for s in used if messages.explain(s))
        for s in slugs:
            info = messages.explain(s)
            self.assertEqual(sorted(info), ["action", "message", "reason", "title"])
        for s in ("insufficient-storage", "not-writable", "downgrade", "media-removed", "health-failed"):
            self.assertNotEqual(messages.explain(s), messages.explain("internal"))


class TestVersions(Case):
    def test_downgrade_needs_request_and_floor(self):
        self.ok("install", self.pkg("0.1.0"), "--yes")
        floor = lambda c: c.update({"min_downgrade": "0.2.0"})
        self.ok("install", self.pkg("0.2.0"), "--yes")
        self.fails(2, "older than", "install", self.pkg("0.1.0"), "--yes")
        self.ok("install", self.pkg("0.1.0"), "--yes", "--allow-downgrade")
        self.assertEqual(self.version(), "0.1.0")
        self.ok("install", self.pkg("0.3.0", edit=floor), "--yes")
        self.fails(2, "cannot go back", "install", self.pkg("0.1.0"), "--yes", "--allow-downgrade")

    def test_missing_dependency(self):
        def need(c):
            c["requires"] = [{"component": "base", "min_version": "1.0.0"}]
        before = tree(self.root, skip=())
        self.fails(2, "base", "install", self.pkg(edit=need), "--yes")
        self.assertEqual(tree(self.root, skip=()), before)

    def test_unwritable_destination_writes_nothing(self):
        if os.geteuid() == 0:
            return
        os.makedirs(self.root + "/home/meego/alpha")
        os.chmod(self.root + "/home/meego/alpha", 0o555)
        try:
            self.fails(2, "not writable", "install", self.pkg(), "--yes")
            self.assertFalse(os.path.exists(self.root + GDH + "/state.json"))
        finally:
            os.chmod(self.root + "/home/meego/alpha", 0o755)


class TestHealth(Case):
    def test_install_probe_failure_rolls_back(self):
        self.ok("install", self.pkg("0.1.0"), "--yes")
        self.fails(3, "health", "install", self.pkg("0.2.0", health=["install"], probe="exit 7"), "--yes")
        self.assertEqual(self.version(), "0.1.0")

    def test_pending_confirmed_by_health(self):
        self.ok("install", self.pkg(health=["boot"]), "--yes")
        self.assertTrue(self.status()["pending"])
        self.fails(2, "not been confirmed", "install", self.pkg("0.2.0"), "--yes")
        self.ok("boot")
        self.ok("health")
        self.assertFalse(self.status()["pending"])

    def test_unconfirmed_update_rolled_back_on_second_start(self):
        self.ok("install", self.pkg("0.1.0"), "--yes")
        self.ok("install", self.pkg("0.2.0", health=["boot"]), "--yes")
        self.ok("boot")
        self.fails(5, "rolling back", "boot")
        self.assertEqual(self.version(), "0.1.0")

    def test_failed_boot_probe_with_overlay_mounted(self):
        self.ok("install", self.pkg("0.1.0"), "--yes")
        self.ok("install", self.pkg("0.2.0", health=["boot"], probe="exit 1"), "--yes")
        self.ok("boot")
        self.mount_overlay()
        self.ok("boot", "--start-hooks")
        self.fails(3, "next start", "health")
        self.assertEqual(self.version(), "0.2.0")
        self.mount_overlay(False)
        self.assertEqual(gdh(self.root, "boot")[0], 5)
        self.assertEqual(self.version(), "0.1.0")

    def test_health_allowed_with_overlay_mounted_but_writes_are_not(self):
        self.ok("install", self.pkg(health=["boot"]), "--yes")
        self.ok("boot")
        self.mount_overlay()
        self.ok("boot", "--start-hooks")
        self.ok("health")
        self.fails(2, "overlay is mounted", "boot")
        self.fails(2, "overlay is mounted", "recover")

    def test_manual_startup_holds_back_autostart_hooks_only(self):
        from gdh import cli
        ran = "/home/meego/ran"

        def hooks(comp):
            comp["hooks"] = [{"kind": k, "src": "payload/%s.sh" % k,
                              "dst": "/home/meego/opendh/%s.sh" % k} for k in ("boot", "autostart")]
        spec = make_spec(self.tmp, version="0.1.0", files=FILES, content_tag="s", overlay=False)
        for k in ("boot", "autostart"):
            wfile(spec + "/payload/%s.sh" % k,
                  ("#!/bin/sh\necho %s >>%s%s\n" % (k, self.root, ran)).encode("ascii"))
        doc = loads(read(spec + "/bundle.in.json"))
        hooks(doc["components"][0])
        wfile(spec + "/bundle.in.json", dumps(doc))
        self.ok("install", build(self.tmp, spec), "--yes")
        pref = self.root + cli.STARTUP_PREF
        os.makedirs(os.path.dirname(pref))
        for text, started, mode in ((None, True, "standard"), (b"mode manual\n", False, "manual"),
                                    (b"mode standard\n", True, "standard"),
                                    (b"mode sd-card\n", True, "standard")):
            if text is not None:
                wfile(pref, text)
            out = self.ok("boot", "--start-hooks")
            self.assertIn("started hook /home/meego/opendh/boot.sh", out)
            self.assertEqual("started hook /home/meego/opendh/autostart.sh" in out, started, out)
            self.assertEqual(read(self.root + cli.STARTUP_APPLIED).split(b"\n")[0],
                             ("mode %s" % mode).encode("ascii"))

    def test_untouched_unit_stays_untouched(self):
        before = tree(self.root, skip=())
        for cmd in ("boot", "health", "confirm"):
            self.ok(cmd)
        self.assertEqual(tree(self.root, skip=()), before)


class TestRecoverAtRestart(Case):
    """Repair's --at-restart: gdh recover used to refuse
    outright whenever an overlay was mounted, even with nothing to repair --
    the normal running state of the car. Mirrors rollback/uninstall's own
    --at-restart: still refuses without the flag,
    unchanged (test_health_allowed_with_overlay_mounted_but_writes_are_not,
    above, keeps covering that)."""

    def interrupt(self):
        os.environ["GDH_FAULT"] = "verify"
        try:
            self.raises(FaultInjected, gdh, self.root, "install", self.pkg(), "--yes")
        finally:
            os.environ.pop("GDH_FAULT", None)
        self.assertTrue(os.path.exists(self.root + GDH + "/journal.json"))

    def test_nothing_interrupted_while_mounted_is_not_staged(self):
        self.mount_overlay()
        rc, out = gdh(self.root, "recover", "--at-restart")
        self.assertEqual(rc, 0, out)
        self.assertEqual(out.strip(), "nothing to recover")
        self.assertIsNone(self.status()["staged"])

    def test_interrupted_while_mounted_stages_instead_of_refusing(self):
        self.interrupt()
        self.mount_overlay()
        rc, out = gdh(self.root, "recover", "--at-restart")
        self.assertEqual(rc, 0, out)
        self.assertIn("restart the unit", out)
        self.assertEqual(self.status()["staged"]["action"], "recover")
        self.assertTrue(os.path.exists(self.root + GDH + "/journal.json"), "nothing has run yet")

    def test_pressed_twice_while_staged_is_idempotent(self):
        self.interrupt()
        self.mount_overlay()
        self.ok("recover", "--at-restart")
        rc, out = gdh(self.root, "recover", "--at-restart")
        self.assertEqual(rc, 0, out)
        self.assertIn("restart the unit", out)

    def test_staged_repair_applies_at_the_next_boot(self):
        self.interrupt()
        self.mount_overlay()
        self.ok("recover", "--at-restart")
        self.mount_overlay(False)
        # EXIT_RECOVERED (5): the staged repair gave `gdh boot` something real
        # to finish, the same code a plain unstaged recovery already returns.
        rc, out = gdh(self.root, "boot")
        self.assertEqual(rc, 5, out)
        self.assertIn("staged for Repair", out)
        self.assertIsNone(self.status()["staged"])
        self.assertFalse(os.path.exists(self.root + GDH + "/journal.json"))

    def test_without_at_restart_still_refuses_while_mounted(self):
        self.mount_overlay()
        self.fails(2, "overlay is mounted", "recover")


class TestUpdate(Case):
    def drive(self, *bundles):
        for i, b in enumerate(bundles):
            write(self.root, "/media/usb0/OpenDH/u%d.gdhb" % i, read(b))

    def update(self, *extra):
        return gdh(self.root, "update", "--yes", *extra)

    def test_installs_newest_and_leaves_media_alone(self):
        self.drive(self.pkg("0.1.0"), self.pkg("0.2.0"))
        before = tree(self.root + "/media", skip=())
        rc, out = self.update()
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.version(), "0.2.0")
        self.assertIn("you can remove the drive", out)
        self.assertEqual(tree(self.root + "/media", skip=()), before)
        self.assertFalse(os.path.exists(self.root + GDH + "/inbox"))
        self.assertEqual(self.status()["last_update"]["ok"], True)

    def test_finds_a_stick_where_the_factory_mounts_it(self):
        write(self.root, "/media/front_usb/F8DA-D116/OpenDH/u.gdhb", read(self.pkg()))
        rc, out = self.update()
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.version(), "0.1.0")

    def test_no_file(self):
        rc, out = self.update()
        self.assertEqual(rc, 2, out)
        self.assertEqual(self.status()["last_update"]["ok"], False)

    def test_damaged_file(self):
        data = bytearray(read(self.pkg()))
        data[bytes(data).index(b"payload alpha.bin")] ^= 0xFF   # tar padding is unsigned
        write(self.root, "/media/usb0/update.gdhb", bytes(data))
        rc, out = self.update()
        self.assertEqual(rc, 3, out)
        self.assertEqual(self.version(), None)

    def test_staged_while_mounted_then_installed_at_start(self):
        self.ok("install", self.pkg("0.1.0"), "--yes")
        self.drive(self.pkg("0.2.0"))
        self.mount_overlay()
        rc, out = self.update()
        self.assertEqual(rc, 0, out)
        self.assertIn("Restart", out)
        self.assertEqual(self.version(), "0.1.0")
        self.assertEqual(self.status()["staged"]["action"], "install")
        self.mount_overlay(False)
        self.ok("boot")
        self.assertEqual(self.version(), "0.2.0")
        self.assertEqual(self.status()["staged"], None)

    def test_staged_failure_is_tried_once(self):
        self.ok("install", self.pkg("0.1.0"), "--yes")
        self.drive(self.pkg("0.2.0", profiles=[profile(kernel="other")]))
        self.mount_overlay()
        self.assertEqual(self.update()[0], 0)
        self.mount_overlay(False)
        out = self.ok("boot")
        self.assertEqual(self.version(), "0.1.0")
        self.assertEqual(self.status()["last_update"]["ok"], False, out)
        self.assertEqual(self.status()["staged"], None)

    def stop_at(self, phase, *argv):
        """Run gdh and stop it dead right after it reports `phase`."""
        original = update.Status.set

        def set_(status, name, percent=None, **more):
            original(status, name, percent, **more)
            if name == phase:
                raise FaultInjected(phase)
        update.Status.set = set_
        try:
            self.raises(FaultInjected, gdh, self.root, *argv)
        finally:
            update.Status.set = original

    def last(self):
        s = self.status()["last_update"]
        return s["done"], s["ok"], s.get("reason")

    CUT = (True, False, "update-interrupted")

    def test_interrupted_update_gets_a_result_at_start(self):
        self.drive(self.pkg("0.1.0"))
        self.stop_at("copying", "update", "--yes")          # nothing installed yet
        self.assertEqual(self.last(), (False, None, None))
        self.ok("boot")
        self.assertEqual(self.last(), self.CUT)
        self.assertEqual(self.update()[0], 0)
        self.drive(self.pkg("0.2.0"))
        for phase in ("copying", "verifying", "checking"):
            self.stop_at(phase, "update", "--yes")
            self.ok("boot")
            self.assertEqual((self.version(), self.last()), ("0.1.0", self.CUT))
        self.stop_at("installing", "update", "--yes")
        self.assertEqual(gdh(self.root, "recover")[0], 5)
        self.assertEqual((self.version(), self.last()), ("0.1.0", self.CUT))
        self.stop_at("installed", "update", "--yes")        # committed: that is a success
        self.ok("boot")
        self.assertEqual((self.version(), self.last()), ("0.2.0", (True, True, None)))
        self.ok("boot")
        self.assertEqual(self.last(), (True, True, None))

    def test_interrupted_staged_update_gets_a_result_at_start(self):
        self.ok("install", self.pkg("0.1.0"), "--yes")
        self.drive(self.pkg("0.2.0"))
        path = self.root + GDH + "/logs/update-status.json"
        for lost in (False, True):
            self.mount_overlay()
            self.assertEqual(self.update()[0], 0)
            queued = read(path)
            self.mount_overlay(False)
            os.environ["GDH_FAULT"] = "verify"
            self.raises(FaultInjected, gdh, self.root, "boot")
            os.environ.pop("GDH_FAULT")
            if lost:        # power loss can drop the newer status file
                with open(path, "wb") as f:
                    f.write(queued)
            self.assertEqual(gdh(self.root, "boot")[0], 5)
            self.assertEqual((self.version(), self.last()), ("0.1.0", self.CUT))
        self.mount_overlay()
        self.assertEqual(self.update()[0], 0)
        self.mount_overlay(False)
        self.stop_at("installed", "boot")
        self.ok("boot")
        self.assertEqual((self.version(), self.last()), ("0.2.0", (True, True, None)))

    def test_queued_update_is_durable_before_the_user_is_told_to_restart(self):
        self.ok("install", self.pkg("0.1.0"), "--yes")
        self.drive(self.pkg("0.2.0"))
        self.mount_overlay()
        state, events, rename, fsync = os.path.realpath(self.root + GDH), [], os.rename, os.fsync

        def rename_(old, new):
            rename(old, new)
            events.append("renamed " + os.path.basename(new))

        def fsync_(fd):
            fsync(fd)
            events.append("synced " + os.path.relpath(os.readlink("/proc/self/fd/%d" % fd), state))
        os.rename, os.fsync = rename_, fsync_
        try:
            self.assertEqual(self.update()[0], 0)
        finally:
            os.rename, os.fsync = rename, fsync
        queued = events.index("renamed staged.json")
        self.assertIn("synced inbox/0.gdhb", events[:queued])
        self.assertIn("synced inbox", events[events.index("synced inbox/0.gdhb"):queued])
        self.assertIn("synced .", events[queued:])

    def test_uninstall_at_restart(self):
        before = tree(self.root)
        self.ok("install", self.pkg(), "--yes")
        self.mount_overlay()
        self.fails(2, "overlay is mounted", "uninstall", "--all", "--yes")
        self.ok("uninstall", "--all", "--yes", "--at-restart")
        self.mount_overlay(False)
        self.ok("boot")
        os.unlink(self.root + "/proc/mounts")
        self.assertEqual(tree(self.root), before)


if __name__ == "__main__":
    unittest.main()
