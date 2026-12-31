# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""The boot guard's `home` step and the files of the home-native component, on a fake root."""
import json
import os
import shutil
import subprocess
import sys
import unittest

from common import (INSTALLER, KID, PUB, SEED, rfile, sha, write)
from gdh import ed25519
import test_boot_guard

SOURCES = os.path.join(INSTALLER, "..", "homescreen", "native")
DIR = "/home/meego/opendh/apps/home_native"
QML = "/app/share/AppHomeMenu/qml/DHAVN_AppHomeScreen_Main.qml"
MENU = "/app/bin/AppHomeMenu"
FACTORY_MENU = b"factory HOME program\n"
SCREEN = b"known home screen\n"
RUN = "/tmp/opendh-boot"
S = "/home/meego/.gdh"
FACTORY_CRASH = "UIStateManagerD[812]: segfault at 0 ip 0817e7a5 sp bf9 error 4 in UIStateManagerDaemon"


# Its fake root, not its tests: importing the module, not the class, keeps them out.
class TestHomeWheel(test_boot_guard.TestBootGuard):
    def setUp(self):
        test_boot_guard.TestBootGuard.setUp(self)
        write(self.root, MENU, FACTORY_MENU, 0o755)
        write(self.root, QML, SCREEN)
        write(self.root, "/tmp/.keep", b"")
        write(self.root, "/rehearse.sh", b"#!/bin/sh\nexit ${REHEARSAL:-42}\n", 0o755)
        self.files = {"odh_homeicons.so": b"not really a library\n"}
        for name in ("car", "androidauto", "apps", "repair", "manager"):    # as many files as a release has
            for size in (180, 196, 226, 246):
                for state in "nfp":
                    self.files["art/%s_%d_%s.png" % (name, size, state)] = b"png"
        for name in ("AppHomeMenu.wrapper", "slots.sh", "odh_open.py", "show_home.py"):
            self.files[name] = rfile(os.path.join(SOURCES, name))
        self.publish()

    def publish(self, home=FACTORY_MENU, screens=(SCREEN,)):
        for name, data in self.files.items():
            write(self.root, DIR + "/" + name, data)
        data = json.dumps(dict(schema="opendh-home-native/1", home_sha256=sha(home),
                               screens=[sha(s) for s in screens],
                               files=dict((n, sha(d)) for n, d in self.files.items()))).encode()
        write(self.root, DIR + "/home.manifest", data)
        write(self.root, DIR + "/home.manifest.sig",
              json.dumps(dict(alg="ed25519", key_id=KID,
                              sig=ed25519.hexlify(ed25519.sign(SEED, data, PUB)))).encode())
        return sha(data)

    def home(self, **env):
        env.setdefault("GDH_REHEARSE", self.root + "/rehearse.sh")
        rc, out = self.guard("home", extra=env)
        self.assertEqual(rc, 0, out)
        return out

    def said(self):
        p = self.root + RUN + "/log"
        return rfile(p).decode() if os.path.exists(p) else ""

    def mounted(self):
        return rfile(self.root + MENU) != FACTORY_MENU

    def refused(self, why, **env):
        self.home(**env)
        self.assertFalse(self.mounted())
        self.assertIn("HOME is factory: " + why, self.said())

    def test_mounts_root_copies_of_the_signed_files(self):
        self.home()
        self.assertIn("mounted after rehearsal", self.said())
        self.assertEqual(rfile(self.root + MENU), self.files["AppHomeMenu.wrapper"])
        for name, data in self.files.items():
            self.assertEqual(rfile(self.root + RUN + "/" + name), data, name)
        self.assertEqual(rfile(self.root + RUN + "/stock/AppHomeMenu"), FACTORY_MENU)

    def test_not_installed_does_nothing(self):
        shutil.rmtree(self.root + DIR)
        self.home()
        self.assertFalse(self.mounted())
        self.assertFalse(os.path.exists(self.root + RUN))
        self.assertEqual(self.calls(), [])

    def test_a_changed_file_is_refused(self):
        write(self.root, DIR + "/slots.sh", b"echo changed\n")
        self.refused("a file is missing or not the signed one")

    def test_a_missing_file_is_refused(self):
        os.remove(self.root + DIR + "/art/car_246_n.png")
        self.refused("a file is missing or not the signed one")

    def test_a_changed_list_is_refused(self):
        p = self.root + DIR + "/home.manifest"
        write(self.root, DIR + "/home.manifest", rfile(p) + b" ")
        self.refused("a file is missing or not the signed one")

    def test_an_unknown_home_program_is_refused(self):
        self.publish(home=b"another build\n")
        self.refused("unknown HOME build")

    def test_an_unknown_home_screen_is_refused(self):
        write(self.root, QML, b"another screen\n")
        self.refused("unknown Home screen")

    def test_a_failed_rehearsal_is_refused(self):
        self.refused("rehearsal ended with status 1, not 42", REHEARSAL="1")

    def test_nothing_in_safe_mode_or_hold(self):
        for name in ("safe_mode", "hold"):
            write(self.boot, "/" + name, b"test\n")
            self.home()
            self.assertFalse(self.mounted())
            os.remove(self.boot + "/" + name)

    def test_a_disabled_release_stays_off_and_an_update_starts_fresh(self):
        release = self.publish()
        write(self.boot, "/home_native/disabled", (release + "\n").encode())
        self.refused("disabled after failures")
        self.files["odh_homeicons.so"] = b"a newer library\n"
        self.publish()
        write(self.root, MENU, FACTORY_MENU, 0o755)
        self.home()
        self.assertTrue(self.mounted())
        self.assertFalse(os.path.exists(self.boot + "/home_native/disabled"))

    def test_the_owner_can_ask_for_disabled_icons_again(self):
        release = self.publish()
        write(self.boot, "/home_native/disabled", (release + "\n").encode())
        write(self.boot, "/home_native/strikes", b"2\n")
        write(self.root, S + "/home_icons_request", b"")
        self.home()
        self.assertTrue(self.mounted())
        for name in (self.boot + "/home_native/disabled", self.boot + "/home_native/strikes",
                     self.root + S + "/home_icons_request"):
            self.assertFalse(os.path.exists(name), name)

    # the watcher ----------------------------------------------------------------
    def watch(self, crash=False):
        """One boot in which HOME never comes up while other factory apps run."""
        stubs = self.root + "/stubs"
        for name, body in (
                ("pidof", '[ "$1" = UIStateManagerDaemon ] && echo 999999; exit 0'),
                ("ps", "echo /app/bin/AppSettings"),
                ("sleep", "exit 0"),
                ("su", "exit 0"),
                ("umount", 'echo "umount $@" >> %s' % self.log),
                ("dmesg", "echo '%s'" % (FACTORY_CRASH if crash else "nothing of note"))):
            write(stubs, "/" + name, ("#!/bin/sh\n%s\n" % body).encode(), 0o755)
        write(self.root, RUN + "/release", b"abc\n")
        write(self.boot, "/home_native/.keep", b"")
        rc, out = self.guard("keeper", extra={"PATH": stubs + ":" + os.environ["PATH"]})
        self.assertEqual(rc, 0, out)
        self.assertIn("HOME is not running: removing the mount", self.said())
        self.assertIn("umount -l /app/bin/AppHomeMenu", self.calls()[-1])

    def read_state(self, name):
        p = self.boot + "/home_native/" + name
        return rfile(p).decode().strip() if os.path.exists(p) else None

    def test_three_boots_without_home_disable_the_release(self):
        for n in (1, 2):
            self.watch()
            self.assertEqual(self.read_state("strikes"), str(n))
            self.assertEqual(self.read_state("disabled"), None)
        self.watch()
        self.assertEqual(self.read_state("disabled"), "abc")
        self.assertEqual(self.read_state("strikes"), None)

    def test_the_known_factory_crash_is_not_counted(self):
        for n in range(3):
            self.watch(crash=True)
        self.assertIn("the known factory crash", self.said())
        self.assertEqual((self.read_state("strikes"), self.read_state("disabled")), (None, None))

    # leaving Apps at once ----------------------------------------------------------
    def apps_tap(self, seen, asked=None):
        """What apps() does when the Apps process is seen on the polls in `seen`."""
        sys.path.insert(0, SOURCES)
        try:
            import odh_open
        finally:
            sys.path.remove(SOURCES)
        polls = iter(seen)
        saved = dict((n, getattr(odh_open, n)) for n in ("intact", "ask", "running", "repair", "log"))
        opened = []

        def ask(url):
            if asked:
                raise asked
        odh_open.intact = lambda component: True
        odh_open.ask = ask
        odh_open.running = lambda needle: next(polls, False)
        odh_open.repair = lambda: opened.append(1) or "repair"
        odh_open.log = lambda text: None
        try:
            return odh_open.apps(seconds=1), len(opened)
        finally:
            for name, value in saved.items():
                setattr(odh_open, name, value)

    def test_apps_closed_at_once_never_brings_up_the_installer(self):
        # seen on one poll, then gone: HOME, Media, the camera or a call closed it
        self.assertEqual(self.apps_tap([True]), ("apps", 0))
        self.assertEqual(self.apps_tap([False, False, True]), ("apps", 0))

    def test_apps_that_never_appears_opens_repair(self):
        self.assertEqual(self.apps_tap([]), ("repair", 1))

    def test_a_hung_launcher_does_not_hang_apps(self):
        self.assertEqual(self.apps_tap([], asked=IOError("timed out")), ("repair", 1))
        self.assertEqual(self.apps_tap([True], asked=IOError("timed out")), ("apps", 0))

    # which two entries ----------------------------------------------------------
    def slots(self, *installed):
        root = self.root + "/slots"
        shutil.rmtree(root, ignore_errors=True)
        for app in installed:
            write(root, "/home/meego/opendh/apps/%s/%s" % (app, app), b"", 0o755)
        env = dict(os.environ, ODH_ROOT=root, ODH_BOOT=self.root + "/run")
        p = subprocess.Popen(["sh", os.path.join(SOURCES, "slots.sh")], env=env,
                             stdout=subprocess.PIPE)
        out = p.communicate()[0].decode()
        return [line.split("|")[0] for line in out.splitlines()]

    def test_entries_follow_what_is_installed(self):
        self.assertEqual(self.slots("projection", "carplay"), ["Repair", "CarPlay", "Apps"])
        self.assertEqual(self.slots("projection", "carplay", "android-auto"),
                         ["Android Auto", "CarPlay", "Apps"])
        self.assertEqual(self.slots("projection", "android-auto"),
                         ["Repair", "Android Auto", "Apps"])
        self.assertEqual(self.slots(), ["Repair", "Apps"])
        self.assertEqual(self.slots("carplay"), ["Repair", "Apps"])      # no runtime: no tile
        self.assertEqual(self.slots("manager"), ["Repair", "Manager", "Apps"])

    # art ------------------------------------------------------------------------
    def test_every_entry_has_art_in_every_size_a_place_can_ask_for(self):
        sys.path.insert(0, SOURCES)
        try:
            import art
        finally:
            sys.path.remove(SOURCES)
        self.assertEqual(art.SIZES, (180, 196, 226, 246))
        labels = set()
        for apps in (("projection", "carplay"), ("projection", "carplay", "android-auto"),
                     ("projection", "android-auto"), ("manager",)):
            labels.update(self.slots(*apps))
        names = {"CarPlay": "car", "Android Auto": "androidauto", "Apps": "apps",
                 "Repair": "repair", "Manager": "manager"}
        for label in labels:
            self.assertIn(names[label], art.NAMES)
        for name in art.NAMES:
            for state in "nfp":
                self.assertTrue(os.path.exists(os.path.join(SOURCES, "art_src",
                                                            "%s_%s.png" % (name, state))), name)
        try:
            import PIL  # noqa: F401
        except ImportError:
            return
        made = set(p.name for p in art.draw(self.root + "/art-out"))
        for name in art.NAMES:
            for size in art.SIZES:
                for state in "nfp":
                    self.assertIn("%s_%d_%s.png" % (name, size, state), made)

    # triple tap on Apps ---------------------------------------------------------
    def test_three_taps_on_apps_within_thirty_seconds(self):
        sys.path.insert(0, SOURCES)
        try:
            import odh_open
        finally:
            sys.path.remove(SOURCES)
        taps = self.root + "/taps"
        self.assertEqual([odh_open.insisted(taps, t) for t in (100.0, 110.0, 129.0)],
                         [False, False, True])
        # the count starts again after opening Repair
        self.assertEqual([odh_open.insisted(taps, t) for t in (130.0, 131.0)], [False, False])
        # too slow, and a stale file from before a restart, never add up
        self.assertEqual([odh_open.insisted(taps, t) for t in (200.0, 231.0, 262.0)],
                         [False, False, False])
        self.assertEqual([odh_open.insisted(taps, t) for t in (5.0, 6.0)], [False, False])


# Inherited guard tests run in their own module only.
for name in dir(test_boot_guard.TestBootGuard):
    if name.startswith("test_"):
        setattr(TestHomeWheel, name, None)

if __name__ == "__main__":
    unittest.main()
