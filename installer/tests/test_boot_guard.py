# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

from common import (INSTALLER, KID, PUB, SEED, T, rfile, sha, tree, write)
from gdh import ed25519
from gdh.util import dumps

GUARD = os.path.join(INSTALLER, "target", "boot_guard.sh")
VERIFY = os.path.join(INSTALLER, "target", "verify_pins.py")
TARGET = "/app/share/AppHomeMenu/qml/Main.qml"
STOCK = b"stock qml\n"
RESULT = b"overlay qml\n"
OVERLAY = "/home/meego/.gdh/overlays/ov1"
S = "/home/meego/.gdh"


class TestBootGuard(T):
    def setUp(self):
        self.root = tempfile.mkdtemp(prefix="guard")
        write(self.root, TARGET, STOCK)
        write(self.root, OVERLAY, RESULT)
        self.trust = self.root + "/trust.pub"
        write(self.root, "/trust.pub", ed25519.hexlify(PUB).encode())
        self.boot = self.root + "/var/lib/gdh"
        os.makedirs(self.boot, 0o700)
        self.log = self.root + "/mount.log"
        self.mount = self.root + "/fake_mount.sh"
        # fake bind mount: copy the overlay over the target and record the arguments
        write(self.root, "/fake_mount.sh", ("#!/bin/sh\necho \"$@\" >> %s\n[ \"$1\" = --bind ] && cp \"$2\" \"$3\"\n"
                                            "exit 0\n" % self.log).encode(), 0o755)
        write(self.root, "/fake_umount.sh", ("#!/bin/sh\necho \"umount $@\" >> %s\nexit 0\n" % self.log).encode(), 0o755)
        write(self.root, "/noop_mount.sh", ("#!/bin/sh\necho \"$@\" >> %s\nexit 0\n" % self.log).encode(), 0o755)
        # Under the HU Python 2.6 loader, sys.executable needs the loader again;
        # use a wrapper so the guard can invoke the verifier in both interpreters.
        self.python = self.root + "/python-wrapper.sh"
        exe = sys.executable
        if "/root/usr/bin/" in exe:
            r = exe.split("/usr/bin/")[0]
            body = ('#!/bin/sh\nenv LC_ALL=C LANG=C PYTHONHOME=%s/usr %s/lib/ld-2.15.so '
                    '--library-path %s/lib:%s/usr/lib %s/usr/bin/python2.6 "$@"\n'
                    % (r, r, r, r, r))
        else:
            body = '#!/bin/sh\nexec %s "$@"\n' % exe
        write(self.root, "/python-wrapper.sh", body.encode(), 0o755)
        self.pins((TARGET, sha(STOCK), sha(RESULT), OVERLAY))

    def tearDown(self):
        shutil.rmtree(self.root, ignore_errors=True)

    def pins(self, *pins):
        items = [{"target": p[0], "stock_sha256": p[1], "result_sha256": p[2],
                  "overlay": p[3]} for p in pins]
        act = {"schema": "gdh-activation/1", "bundle_id": "test",
               "bundle_version": "0.1", "component": "alpha", "pins": items}
        data = dumps(act)
        write(self.root, S + "/activations/a.json", data)
        sig = ed25519.sign(SEED, data, PUB)
        write(self.root, S + "/activations/a.json.sig",
              dumps({"alg": "ed25519", "key_id": KID,
                     "sig": ed25519.hexlify(sig)}))

    def unsigned_pins(self, *line):
        write(self.root, S + "/pins.env", ("# unsigned legacy pins\n" + " ".join(line) + "\n").encode())

    def guard(self, arg="mount", mount=None, extra=None):
        env = dict(os.environ)
        env.update({"GDH_ROOT": self.root, "GDH_MOUNT": mount or self.root + "/fake_mount.sh",
                    "GDH_UMOUNT": self.root + "/fake_umount.sh",
                    "GDH_VERIFY": VERIFY, "GDH_TRUSTED_PUB": self.trust,
                    "GDH_PYTHON": self.python, "GDH_BOOT_STATE": self.boot})
        env.update(extra or {})
        p = subprocess.Popen(["sh", GUARD, arg], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = p.communicate()[0].decode()
        return p.returncode, out

    def calls(self):
        return rfile(self.log).decode().strip().split("\n") if os.path.exists(self.log) else []

    def counter(self):
        p = self.boot + "/boot_pending"
        return rfile(p).decode().strip() if os.path.exists(p) else None

    def test_good_pin_mounts_with_bind_args(self):
        rc, out = self.guard()
        self.assertEqual(rc, 0, out)
        snapshot = self.boot + "/overlay-" + sha(RESULT)
        self.assertEqual(self.calls(), ["--bind %s %s%s" % (snapshot, self.root, TARGET)])
        self.assertEqual(os.stat(snapshot).st_mode & 0o777, 0o444)
        self.assertEqual(rfile(self.root + TARGET), RESULT)
        self.assertEqual(self.counter(), "1")
        self.assertFalse(os.path.exists(self.boot + "/safe_mode"))

    def test_unsigned_pins_are_ignored(self):
        shutil.rmtree(self.root + S + "/activations")
        self.unsigned_pins(TARGET, sha(STOCK), sha(RESULT), OVERLAY)
        rc, out = self.guard()
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.calls(), [])

    def test_tampered_activation_signature_is_skipped(self):
        write(self.root, S + "/activations/a.json.sig",
              dumps({"alg": "ed25519", "key_id": KID, "sig": "0" * 128}))
        rc, out = self.guard()
        self.assertEqual(rc, 0, out)
        self.assertIn("signature, activation schema or overlay file hash mismatch", out)
        self.assertEqual(self.calls(), [])

    def test_non_ui_target_is_skipped_not_mounted(self):
        self.pins(("/etc/sudoers", "0" * 64, "1" * 64, OVERLAY))
        rc, out = self.guard()
        self.assertEqual(rc, 0, out)
        self.assertIn("signature, activation schema or overlay file hash mismatch", out)
        self.assertEqual(self.calls(), [])

    def reboot(self):
        """A new boot: the mounts of the last one are gone."""
        write(self.root, TARGET, STOCK)
        if os.path.exists(self.log):
            os.remove(self.log)
        return self.guard()[1]

    def reason(self):
        p = self.boot + "/safe_mode"
        return rfile(p).decode().strip() if os.path.exists(p) else None

    def latch_by_two_misses(self):
        for _ in range(3):
            out = self.reboot()
        return out

    def test_one_missed_home_changes_nothing(self):
        self.reboot()                                        # no healthy: missed
        out = self.reboot()
        self.assertNotIn("SAFE MODE", out)
        self.assertEqual(len(self.calls()), 1)
        self.assertEqual(self.counter(), "2")
        self.assertIsNone(self.reason())

    def test_two_missed_in_a_row_latch_and_stay(self):
        out = self.latch_by_two_misses()
        self.assertIn("SAFE MODE", out)
        self.assertEqual(self.calls(), [])
        why = self.reason()
        self.assertTrue(why.startswith("boot_pending=3"), why)
        self.assertEqual(self.guard("healthy")[0], 0)        # a good stock boot
        for _ in range(3):
            self.assertIn("latched", self.reboot())
            self.assertEqual(self.calls(), [])
        self.assertEqual(self.reason(), why)

    def test_good_boot_after_a_miss_resets_the_count(self):
        self.reboot()
        self.reboot()
        self.assertEqual(self.guard("healthy")[0], 0)
        self.assertIsNone(self.counter())
        self.reboot()                                        # missed again
        self.assertNotIn("SAFE MODE", self.reboot())

    def test_power_cut_while_the_count_is_written(self):
        # The count is replaced by rename: a cut leaves the old value and a
        # temporary file, or the new value. Neither one may latch after one miss.
        self.reboot()
        write(self.root, "/var/lib/gdh/.gdh-cut", b"")
        self.assertNotIn("SAFE MODE", self.reboot())
        self.assertEqual(self.counter(), "2")
        self.assertIn("SAFE MODE", self.reboot())

    def test_owner_request_lifts_the_missed_boot_latch_once(self):
        self.latch_by_two_misses()
        write(self.root, S + "/resume_request", b"")
        out = self.reboot()
        self.assertIn("resumed at the owner's request", out)
        self.assertEqual(len(self.calls()), 1)
        self.assertEqual(self.counter(), "1")
        self.assertFalse(os.path.exists(self.root + S + "/resume_request"))
        self.assertTrue(os.path.exists(self.root + S + "/activations/a.json"))
        self.latch_by_two_misses()                           # still protected
        self.assertIn("latched", self.reboot())

    def test_owner_request_never_lifts_other_latches(self):
        self.assertEqual(self.guard("hold")[0], 0)
        write(self.root, S + "/resume_request", b"")
        self.assertIn("maintenance hold", self.reboot())
        self.assertEqual(self.calls(), [])
        self.assertFalse(os.path.exists(self.root + S + "/resume_request"))
        self.assertEqual(self.guard("resume")[0], 0)
        write(self.root, S + "/journal.json", b"{}")
        self.reboot()
        os.remove(self.root + S + "/journal.json")
        write(self.root, S + "/resume_request", b"")
        self.assertIn("latched", self.reboot())
        self.assertIn("interrupted transaction", self.reason())

    def test_owner_request_symlink_is_removed_not_followed(self):
        self.latch_by_two_misses()
        write(self.root, "/decoy", b"keep")
        os.symlink(self.root + "/decoy", self.root + S + "/resume_request")
        self.reboot()
        self.assertFalse(os.path.lexists(self.root + S + "/resume_request"))
        self.assertEqual(rfile(self.root + "/decoy"), b"keep")

    def test_reason_that_cannot_be_recorded_is_told_apart(self):
        self.reboot()
        self.reboot()
        os.mkdir(self.boot + "/safe_mode.new")               # the write fails
        write(self.root, TARGET, STOCK)
        rc, out = self.guard()
        self.assertEqual(rc, 3, out)
        self.assertIn("could not record safe mode", out)
        self.assertIsNone(self.reason())

    def test_resume_forgets_the_notice_launches(self):
        for how in ("root", "owner"):
            self.latch_by_two_misses()
            write(self.root, "/var/lib/gdh/notice_tries", b"3\n")
            if how == "root":
                self.assertEqual(self.guard("resume")[0], 0)
            else:
                write(self.root, S + "/resume_request", b"")
                self.reboot()
            self.assertFalse(os.path.exists(self.boot + "/notice_tries"), how)
            self.guard("resume")

    def test_counter_two_or_more_is_safe_mode(self):
        for start, want in (("2", "3"), ("3", "4"), ("7", "8")):
            self.guard("resume")
            write(self.root, "/var/lib/gdh/boot_pending", (start + "\n").encode())
            before = tree(self.root, skip=("home/meego/.gdh", "var/lib/gdh"))
            rc, out = self.guard()
            self.assertEqual(rc, 0, out)                          # never blocks boot
            self.assertIn("SAFE MODE", out)
            self.assertEqual(self.calls(), [])
            self.assertEqual(self.counter(), want)
            self.assertTrue(os.path.exists(self.boot + "/safe_mode"))
            self.assertEqual(tree(self.root, skip=("home/meego/.gdh", "var/lib/gdh")), before)

    def test_garbage_counter_is_safe_mode(self):
        write(self.root, "/var/lib/gdh/boot_pending", b"banana\n")
        rc, out = self.guard()
        self.assertIn("SAFE MODE", out)
        self.assertEqual(self.calls(), [])

    def test_boot_state_symlink_is_refused(self):
        shutil.rmtree(self.boot)
        if not os.path.isdir(self.root + "/etc"):
            os.makedirs(self.root + "/etc")
        os.symlink(self.root + "/etc", self.boot)
        rc, out = self.guard()
        self.assertEqual(rc, 0, out)
        self.assertIn("boot-state dir is a symlink", out)
        self.assertEqual(self.calls(), [])

    def test_journal_present_is_safe_mode(self):
        write(self.root, S + "/journal.json", b"{}")
        rc, out = self.guard()
        self.assertEqual(rc, 0)
        self.assertIn("interrupted transaction", out)
        self.assertEqual(self.calls(), [])
        self.assertEqual(rfile(self.root + TARGET), STOCK)

    def test_healthy_clears_counter_and_next_boot_mounts(self):
        self.guard()
        self.assertEqual(self.counter(), "1")
        rc, _ = self.guard("healthy")
        self.assertEqual(rc, 0)
        self.assertIsNone(self.counter())
        os.remove(self.root + TARGET)
        write(self.root, TARGET, STOCK)
        os.remove(self.log)
        self.guard()
        self.assertEqual(len(self.calls()), 1)

    def test_pin_stock_mismatch_skips_mount(self):
        write(self.root, TARGET, b"somebody else's qml\n")
        rc, out = self.guard()
        self.assertEqual(rc, 0)
        self.assertIn("stock hash mismatch", out)
        self.assertEqual(self.calls(), [])

    def test_overlay_file_mismatch_skips_mount(self):
        write(self.root, OVERLAY, b"corrupted overlay\n")
        rc, out = self.guard()
        self.assertIn("overlay file hash mismatch", out)
        self.assertEqual(self.calls(), [])

    def test_one_bad_pin_does_not_block_the_good_one(self):
        write(self.root, "/app/share/AppHomeMenu/qml/Other.qml", b"other\n")
        self.pins(("/app/share/AppHomeMenu/qml/Other.qml", "0" * 64, sha(RESULT), OVERLAY),
                  (TARGET, sha(STOCK), sha(RESULT), OVERLAY))
        self.guard()
        self.assertEqual(len(self.calls()), 1)
        self.assertEqual(rfile(self.root + TARGET), RESULT)

    def test_no_effect_mount_is_detected(self):
        rc, out = self.guard(mount=self.root + "/noop_mount.sh")
        self.assertIn("post-mount hash mismatch", out)
        self.assertEqual(len(self.calls()), 1)
        self.assertEqual(rfile(self.root + TARGET), STOCK)

    def test_timed_out_mount_with_side_effect_is_reconciled(self):
        write(self.root, "/late_mount.sh", b'#!/bin/sh\ncp "$2" "$3"\nsleep 5\n', 0o755)
        contents = b'#!/bin/sh\nprintf "stock qml\\n" > "$1"\n'
        write(self.root, "/restore_umount.sh", contents, 0o755)
        rc, out = self.guard(mount=self.root + "/late_mount.sh",
                             extra={"GDH_TIMEOUT": "1", "GDH_UMOUNT": self.root + "/restore_umount.sh"})
        self.assertEqual(rc, 0, out)
        self.assertIn("restored stock", out)
        self.assertEqual(rfile(self.root + TARGET), STOCK)

    def test_already_mounted_is_not_mounted_again(self):
        write(self.root, TARGET, RESULT)
        write(self.root, "/proc/mounts", ("overlay %s ext4 ro 0 0\n" % TARGET).encode())
        rc, out = self.guard()
        self.assertEqual(self.calls(), [])
        self.assertIn("already mounted", out)

    def test_mount_timeout_skips_with_standalone_watchdog(self):
        write(self.root, "/slow_mount.sh", b"#!/bin/sh\nsleep 5\n", 0o755)
        rc, out = self.guard(mount=self.root + "/slow_mount.sh", extra={"GDH_TIMEOUT": "1"})
        self.assertEqual(rc, 0)
        self.assertIn("mount failed or timed out", out)

    def test_no_activations_writes_nothing(self):
        shutil.rmtree(self.root + S + "/activations")
        before = tree(self.root, skip=())
        rc, out = self.guard()
        self.assertEqual(rc, 0)
        self.assertEqual(tree(self.root, skip=()), before)
        self.assertIsNone(self.counter())

    def test_never_writes_outside_state_dir(self):
        before = tree(self.root, skip=("home/meego/.gdh", "var/lib/gdh"))
        before.pop("app/share/AppHomeMenu/qml/Main.qml")                          # the (fake) mount legitimately changes it
        self.guard()
        after = tree(self.root, skip=("home/meego/.gdh", "var/lib/gdh"))
        after.pop("app/share/AppHomeMenu/qml/Main.qml")
        after.pop("mount.log")
        self.assertEqual(after, before)

    def test_held_safe_mode_requires_operator_resume(self):
        self.assertEqual(self.guard("hold")[0], 0)
        self.assertIn("maintenance hold", self.guard()[1])
        self.assertEqual(self.guard("healthy")[0], 0)
        self.assertTrue(os.path.exists(self.boot + "/safe_mode"))
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.guard("resume")[0], 0)
        self.assertEqual(self.guard()[0], 0)
        self.assertEqual(len(self.calls()), 1)

    def test_overlay_symlink_and_fifo_are_refused(self):
        path = self.root + OVERLAY
        for kind in ("symlink", "fifo"):
            os.remove(path)
            if kind == "symlink":
                write(self.root, "/decoy.qml", RESULT)
                os.symlink(self.root + "/decoy.qml", path)
            else:
                os.mkfifo(path)
            self.assertIn("SKIP", self.guard()[1])
            self.assertEqual(self.calls(), [])
            self.assertEqual(self.guard("resume")[0], 0)

    def test_owner_commands_still_parse_with_the_exit_the_glue_adds(self):
        # as_owner appends "; exit $?": a command ending in "&" was a syntax
        # error, so the paused screen never opened on a unit.
        with open(os.path.join(os.path.dirname(GUARD), "boot_glue.sh")) as handle:
            text = handle.read()
        lines = re.findall(r'^\s*as_owner "(.*)"\s*$', text, re.M)
        self.assertTrue(lines)
        for command in lines:
            done = subprocess.run(["bash", "-n", "-c", command + "; exit $?"],
                                  capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, "%s\n%s" % (command, done.stderr))

    def test_usage(self):
        self.assertEqual(self.guard("bogus")[0], 2)


if __name__ == "__main__":
    unittest.main()
