# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
import os
import re
import shutil
import subprocess
import sys
import unittest

from common import (HERE, INSTALLER, KERNEL, KEYS, OVERLAY_RESULT, QML, RootCase, STOCK_QML, build, gdh, make_spec,
                    profile, run, sha, signer, write)
from gdh import bundle as B, cli
from gdh.util import dumps, loads

PY3 = sys.version_info[0] >= 3
GDH = "/home/meego/.gdh"


def rd(p):
    f = open(p, "rb")
    try:
        return f.read()
    finally:
        f.close()


from gdh import VERSION

class TestRedaction(RootCase):
    def test_redact_patterns(self):
        r = cli.redact
        self.assertEqual(r("mac aa:bb:cc:dd:ee:ff and AA-BB-CC-DD-EE-01"), "mac <MAC> and <MAC>")
        self.assertEqual(r("ip 192.168.1.20, 10.0.0.1:8000"), "ip <IP>, <IP>:8000")
        self.assertEqual(r("v6 fe80::1ff:fe23:4567:890a and 2001:db8:0:0:0:0:0:1"), "v6 <IP> and <IP>")
        self.assertIn("<REDACTED>", r("Serial Number: ABC123XYZ"))
        self.assertNotIn("ABC123XYZ", r("serial=ABC123XYZ"))
        self.assertNotIn("hunter2", r('{"password": "hunter2"}'))
        self.assertEqual(r("VIN 1HGCM82633A004352 end"), "VIN <VIN> end")

    def test_redact_keeps_useful_data(self):
        for keep in ("2.6.37.6.10.8.DHAVN.7.65-1.1", "time 12:34:56 done", "a" * 64, "0.1.0", "slot 3"):
            self.assertEqual(cli.redact(keep), keep)

    def test_report_is_redacted_and_complete(self):
        self.assertEqual(gdh(self.root, "install", self.bundle(), "--yes")[0], 0)
        write(self.root, GDH + "/logs/extra.log", b"wlan0 hw aa:bb:cc:dd:ee:ff ip 172.20.10.5 serial: S123456\n")
        outdir = os.path.join(self.tmp, "rep")
        rc, out = gdh(self.root, "report", "--out", outdir)
        self.assertEqual(rc, 0, out)
        tars = os.listdir(outdir)
        self.assertEqual(len(tars), 1)
        path = os.path.join(outdir, tars[0])
        members = dict((n, rd_member(path, n)) for n, _, _ in B.read_members(path))
        blob = b"\n".join(members.values()).decode()
        for secret in ("aa:bb:cc:dd:ee:ff", "172.20.10.5", "S123456"):
            self.assertNotIn(secret, blob)
        self.assertIn("<MAC>", blob)
        self.assertIn("<IP>", blob)
        self.assertIn(KERNEL, blob)                                  # probe identity survives
        self.assertIn("state.json", members)
        self.assertIn("last_probe.json", members)
        self.assertTrue([n for n in members if n.startswith("logs/")])
        # the report is read-only on the unit
        self.assertTrue(os.path.exists(self.root + GDH + "/state.json"))


def rd_member(path, name):
    for n, size, off in B.read_members(path):
        if n == name:
            f = open(path, "rb")
            f.seek(off)
            try:
                return f.read(size)
            finally:
                f.close()


class TestCommands(RootCase):
    def test_verify_exit_codes(self):
        good = self.bundle()
        self.assertEqual(gdh(self.root, "verify", good)[0], 0)
        data = bytearray(rd(good))
        data[1000] ^= 0xFF
        bad = os.path.join(self.tmp, "bad.gdhb")
        write("", bad, bytes(data))
        self.assertEqual(gdh(self.root, "verify", bad)[0], 3)
        self.assertEqual(gdh(self.root, "verify", os.path.join(self.tmp, "nope"))[0], 2)
        rc, out = run("--root", self.root, "--keys", os.path.join(self.tmp), "verify", good)   # no trusted keys
        self.assertEqual(rc, 2)
        self.assertIn("no trusted keys", out)

    def test_check_has_no_side_effects(self):
        from common import tree
        before = tree(self.root, skip=())
        rc, out = gdh(self.root, "check", self.bundle())
        self.assertEqual(rc, 0, out)
        self.assertIn("check OK", out)
        self.assertIn("READY", out)
        self.assertEqual(tree(self.root, skip=()), before)

    def test_probe_output(self):
        rc, out = gdh(self.root, "probe", "--bundle", self.bundle())
        self.assertEqual(rc, 0)
        d = loads(out)
        self.assertEqual(d["kernel"], KERNEL)
        self.assertEqual(d["hashes"]["/etc/rc.local"], sha(rd(self.root + "/etc/rc.local")))
        dest = os.path.join(self.tmp, "probe.json")
        self.assertEqual(gdh(self.root, "probe", "--out", dest)[0], 0)
        self.assertTrue(loads(rd(dest))["hashes"])

    def test_scan_media(self):
        write(self.root, "/media/usb0/update.gdhb", b"x" * 10)
        write(self.root, "/media/usb0/gdh/other.gdhb", b"y")
        write(self.root, "/media/usb0/readme.txt", b"no")
        write(self.root, "/mnt/sd/skipped.gdhb", b"z")
        rc, out = gdh(self.root, "scan-media")
        self.assertEqual(rc, 0)
        self.assertIn("update.gdhb", out)
        self.assertIn("other.gdhb", out)
        self.assertNotIn("skipped", out)
        rc, out = gdh(self.root, "scan-media", "--media", "/mnt/*")
        self.assertIn("skipped.gdhb", out)
        write(self.root, GDH + "/media_roots", b"# configured\n/mnt/*\n")
        self.assertIn("skipped.gdhb", gdh(self.root, "scan-media")[1])
        shutil.rmtree(self.root + "/media")
        self.assertIn("skipped.gdhb", gdh(self.root, "scan-media")[1])

    def test_usage_errors_are_exit_2(self):
        self.assertEqual(gdh(self.root, "frobnicate")[0], 2)
        self.assertEqual(gdh(self.root)[0], 2)
        self.assertEqual(gdh(self.root, "verify")[0], 2)
        self.assertEqual(gdh(self.root, "uninstall", "--yes")[0], 2)

    def test_internal_error_is_exit_1(self):
        orig = cli.cmd_status
        try:
            cli.COMMANDS["status"] = lambda *a: 1 / 0
            self.assertEqual(gdh(self.root, "status")[0], 1)
        finally:
            cli.COMMANDS["status"] = orig


class TestHelloExample(RootCase):
    def test_build_sign_verify_install_uninstall(self):
        spec = os.path.join(self.tmp, "hello")
        shutil.copytree(os.path.join(INSTALLER, "examples", "hello"), spec)
        j = loads(rd(spec + "/bundle.in.json"))
        j["profiles"] = [profile()]                                  # fake-root profile for the test
        write("", spec + "/bundle.in.json", dumps(j))
        out = os.path.join(self.tmp, "hello-0.1.0.gdhb")
        B.build_bundle(spec, signer(), out, created="2020-01-01T00:00:00Z")
        from common import tree
        before = tree(self.root)
        self.assertEqual(gdh(self.root, "verify", out)[0], 0)
        rc, o = gdh(self.root, "install", out, "--yes")
        self.assertEqual(rc, 0, o)
        self.assertEqual(rd(self.root + "/home/meego/gdh-hello/hello.txt"), b"hello from a gdh bundle\n")
        self.assertEqual(gdh(self.root, "status")[0], 0)
        self.assertEqual(gdh(self.root, "uninstall", "--all", "--yes")[0], 0)
        self.assertEqual(tree(self.root), before)
        self.assertFalse(os.path.exists(self.root + "/home/meego/gdh-hello"))

    def test_example_as_shipped_is_unproven(self):
        out = build(self.tmp, os.path.join(INSTALLER, "examples", "hello"))
        rc, o = gdh(self.root, "check", out)
        self.assertEqual(rc, 4, o)                                   # fake root is not that firmware


class TestHostTools(RootCase):
    def tool(self, name, *args, **kw):
        return subprocess.Popen([sys.executable, os.path.join(INSTALLER, "host", name)] + list(args),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)

    def test_keygen_refuses_overwrite_and_sets_mode(self):
        if not PY3:
            return
        prefix = os.path.join(self.tmp, "k")
        out = self.tool("gdh-keygen", prefix).communicate()[0]
        self.assertEqual(os.stat(prefix + ".key").st_mode & 0o777, 0o600)
        self.assertEqual(len(rd(prefix + ".pub").strip()), 64)
        p = self.tool("gdh-keygen", prefix)
        out = p.communicate()[0]
        self.assertEqual(p.returncode, 2)
        self.assertIn(b"refusing to overwrite", out)

    def test_bundle_tool_builds_a_verifiable_bundle(self):
        if not PY3:
            return
        spec = make_spec(self.tmp)
        dest = os.path.join(self.tmp, "tool.gdhb")
        key = os.path.join(KEYS, "dev_UNSAFE_ed25519.key")
        p = self.tool("gdh-bundle", "build", spec, "--key", key, "--out", dest)
        out = p.communicate()[0]
        self.assertEqual(p.returncode, 0, out)
        self.assertEqual(gdh(self.root, "verify", dest)[0], 0)
        # same bytes as the library build (deterministic, signature deterministic)
        lib = os.path.join(self.tmp, "lib.gdhb")
        B.build_bundle(spec, signer(), lib, created=loads(B.open_bundle(dest).read("bundle.json"))["created"])
        self.assertEqual(rd(lib), rd(dest))

    def test_push_local_transport_and_no_address_encoded(self):
        if not PY3:
            return
        bundle = self.bundle()
        cfg = os.path.join(self.tmp, "push.ini")
        write("", cfg, ("[transport]\nkind = local\nlocal_dir = %s/ldir\nroot = %s\nkeys = %s\n"
                        % (self.tmp, self.root, KEYS)).encode())
        key = os.path.join(KEYS, "dev_UNSAFE_ed25519.pub")
        p = self.tool("gdh-push", "--config", cfg, "--trust-key", key, bundle)
        out = p.communicate()[0].decode()
        self.assertEqual(p.returncode, 0, out)
        self.assertIn("check OK", out)
        self.assertFalse(os.path.exists(self.root + GDH))                       # check wrote nothing
        names = os.listdir(self.tmp + "/ldir/installer")
        self.assertIn("gdh", names)
        self.assertNotIn("tests", names)
        pub = os.path.join(self.tmp, "ldir", "installer", "trusted_keys", "staged.pub")
        self.assertEqual(rd(pub).strip(), rd(key).strip())
        self.assertFalse([n for n in os.listdir(self.tmp + "/ldir/installer/trusted_keys") if n.endswith(".key")])
        p = self.tool("gdh-push", "--config", cfg, bundle, "install")
        self.assertEqual(p.communicate()[0].count(b"needs --yes"), 1)
        self.assertEqual(p.returncode, 2)
        p = self.tool("gdh-push", "--config", cfg, "--yes", bundle, "install")
        out = p.communicate()[0].decode()
        self.assertEqual(p.returncode, 0, out)
        self.assertTrue(os.path.exists(self.root + "/home/meego/alpha/bin/alpha"))

    def test_push_command_template_dry_run(self):
        if not PY3:
            return
        cfg = os.path.join(self.tmp, "cmd.ini")
        write("", cfg, b"[transport]\nkind = command\nhost = unit\nremote_dir = /home/meego/gdh-push\n"
                       b"copy = mycopy {src} {host}:{dst}\nrun = myrun {host} {cmd}\n")
        p = self.tool("gdh-push", "--config", cfg, "--dry-run", self.bundle())
        out = p.communicate()[0].decode()
        self.assertEqual(p.returncode, 0, out)
        self.assertIn("+ mycopy ", out)
        self.assertIn("+ myrun unit ", out)
        self.assertLess(out.index("mkdir -p"), out.index("+ mycopy"))
        self.assertIn("gdh check", out)
        src = open(os.path.join(INSTALLER, "host", "gdh-push")).read()
        self.assertFalse(re.search(r"\b\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b", src))

    def test_bin_gdh_entry_point(self):
        if not PY3:
            return
        p = subprocess.Popen([sys.executable, os.path.join(INSTALLER, "bin", "gdh"), "--version"],
                             stdout=subprocess.PIPE)
        self.assertIn(("gdh " + VERSION).encode(), p.communicate()[0])
        first = open(os.path.join(INSTALLER, "bin", "gdh")).readline()
        self.assertEqual(first.strip(), "#!/usr/bin/env python")
        self.assertTrue(os.access(os.path.join(INSTALLER, "bin", "gdh"), os.X_OK))


class TestCheckUnderMountedOverlay(RootCase):
    """`gdh check` while a factory UI overlay is mounted -- the normal running
    state of the car from the first reboot after any install onward. A live
    probe of an overlaid path reads the overlay's bytes, not the stock bytes
    the embedded profile was built against, so cmd_check must substitute the
    recorded stock hash for such a path -- but only when it can be trusted --
    rather than either always refusing (the old bug) or always accepting
    (which would defeat the gate). These tests have no real mount namespace:
    `_mount` simulates what a real bind mount makes visible, the same way
    test_txn.py's test_mounted_factory_overlay_blocks_mutators does."""

    def _mount(self, content=OVERLAY_RESULT):
        write(self.root, "/proc/mounts", ("fixture %s ext4 rw 0 0\n" % QML).encode("ascii"))
        write(self.root, QML, content)

    def test_check_matches_a_compatible_update_while_mounted(self):
        self.assertEqual(gdh(self.root, "install", self.bundle(), "--yes")[0], 0)
        self._mount()
        rc, out = gdh(self.root, "check", self.bundle(version="0.2.0", content_tag="b"))
        self.assertEqual(rc, 0, out)
        self.assertIn("check OK", out)
        self.assertIn("READY", out)

    def test_check_refuses_when_the_mounted_overlay_content_is_tampered(self):
        self.assertEqual(gdh(self.root, "install", self.bundle(), "--yes")[0], 0)
        self._mount(content=b"not what gdh installed\n")
        rc, out = gdh(self.root, "check", self.bundle(version="0.2.0", content_tag="b"))
        self.assertEqual(rc, 4, out)
        self.assertIn("no embedded profile matches", out)

    def test_check_refuses_for_an_unexpected_mount_nothing_installed(self):
        self._mount(content=b"some other project's content\n")
        rc, out = gdh(self.root, "check", self.bundle())
        self.assertEqual(rc, 4, out)
        self.assertIn("no embedded profile matches", out)

    def test_check_refuses_when_the_overlay_state_record_is_missing(self):
        self.assertEqual(gdh(self.root, "install", self.bundle(), "--yes")[0], 0)
        self._mount()
        state_path = self.root + GDH + "/state.json"
        state = loads(rd(state_path))
        state["components"]["alpha"]["overlays"] = {}
        write("", state_path, dumps(state))
        rc, out = gdh(self.root, "check", self.bundle(version="0.2.0", content_tag="b"))
        self.assertEqual(rc, 4, out)
        self.assertIn("no embedded profile matches", out)

    def test_check_refuses_when_the_factory_snapshot_disagrees_with_state(self):
        self.assertEqual(gdh(self.root, "install", self.bundle(), "--yes")[0], 0)
        self._mount()
        fpath = self.root + GDH + "/factory/index.json"
        findex = loads(rd(fpath))
        findex["paths"][QML]["hash"] = sha(b"a forged stock hash claim\n")
        write("", fpath, dumps(findex))
        rc, out = gdh(self.root, "check", self.bundle(version="0.2.0", content_tag="b"))
        self.assertEqual(rc, 4, out)
        self.assertIn("no embedded profile matches", out)

    def test_check_refuses_on_the_wrong_firmware_while_mounted(self):
        self.assertEqual(gdh(self.root, "install", self.bundle(), "--yes")[0], 0)
        self._mount()
        write(self.root, "/proc/sys/kernel/osrelease", b"2.6.37-other-build\n")
        rc, out = gdh(self.root, "check", self.bundle(version="0.2.0", content_tag="b"))
        self.assertEqual(rc, 4, out)
        self.assertIn("no embedded profile matches", out)

    def test_install_and_update_are_unaffected_by_trusted_probe(self):
        """cmd_install and gdh update's own gate (run_staged, before any mount
        exists) never see a mounted overlay, so trusted_probe is a pass-through
        for them -- unchanged from before this change."""
        self.assertEqual(gdh(self.root, "install", self.bundle(), "--yes")[0], 0)
        rc, out = gdh(self.root, "install", self.bundle(version="0.2.0", content_tag="b"), "--yes")
        self.assertEqual(rc, 0, out)


if __name__ == "__main__":
    unittest.main()
