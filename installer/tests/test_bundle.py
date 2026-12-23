# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
import json
import os
import unittest

from common import (rfile, wfile, KEYS, KID, PUB, SEED, QML, RootCase, T, build, forge, gdh, make_spec, profile,
                    sha, signer)
from gdh import bundle as B, ed25519
from gdh.errors import Refused, VerifyFailure
from gdh.util import dumps


def trusted():
    return B.load_trusted([KEYS])


def raw_members(path):
    b = B.open_bundle(path)
    return dict((n, b.read(n)) for n in b.names() if n not in ("SHA256SUMS", "SHA256SUMS.sig"))


class TestBundle(RootCase):
    def test_valid_roundtrip(self):
        b = B.open_bundle(self.bundle()).verify(trusted())
        self.assertEqual(b.key_id, KID)
        self.assertEqual(b.manifest["format"], "gdh-bundle/1")
        self.assertEqual(b.manifest["components"][0]["files"][0]["size"], b.size_of("payload/alpha.bin"))

    def test_reread_requires_the_verified_member_bytes(self):
        bundle = B.open_bundle(self.bundle()).verify(trusted())
        path = bundle.path
        name = "bundle.json"
        data = bundle.read_verified(name)
        offset = bundle.index[name][1]
        stream = open(path, "r+b")
        try:
            stream.seek(offset)
            stream.write(b" " if data[:1] != b" " else b"{")
        finally:
            stream.close()
        self.raises(VerifyFailure, bundle.read_verified, name)

    def test_files_directly_in_the_home_folder_are_reserved(self):
        from gdh.policy import check_dst
        for name in ("startup.sh", ".profile", "x"):
            self.assertIn("reserved for the factory", check_dst("/home/meego/" + name))
        self.assertIsNone(check_dst("/home/meego/app/startup.sh"))

    def test_first_install_core_is_reserved_but_apps_are_not(self):
        from gdh.policy import check_dst
        for path in ("/home/meego/opendh", "/home/meego/opendh/gdh",
                     "/home/meego/opendh/gdh/bin/gdh", "/home/meego/opendh/stage",
                     "/home/meego/opendh/stage/bundle-0.gdhb"):
            self.assertIn("first-install bootstrap", check_dst(path))
        self.assertIsNone(check_dst("/home/meego/opendh/apps/installer/installer"))
        self.assertIsNone(check_dst("/home/meego/opendh/apps/installer/app.manifest"))

    def test_gnu_tar_can_list_it(self):
        import subprocess
        out = subprocess.Popen(["tar", "tf", self.bundle()], stdout=subprocess.PIPE).communicate()[0]
        self.assertIn(b"SHA256SUMS.sig", out)

    def test_unknown_key(self):
        path = self.bundle()
        e = self.raises(VerifyFailure, B.open_bundle(path).verify, {})
        self.assertIn("not a trusted key", str(e))
        other = ed25519.public_key(b"\x09" * 32)
        self.raises(VerifyFailure, B.open_bundle(path).verify, {ed25519.key_id(other): other})

    def test_signature_by_other_key_is_invalid(self):
        items = raw_members(self.bundle())
        path = forge(os.path.join(self.tmp, "forged"), items, seed=b"\x42" * 32)
        # claims another key id: not trusted
        e = self.raises(VerifyFailure, B.open_bundle(path).verify, trusted())
        self.assertIn("not a trusted key", str(e))

    def test_bad_signature_bytes(self):
        path = self.bundle()
        data = bytearray(rfile(path))
        i = data.find(b'"alg": "ed25519"')
        i = data.find(b'"sig": "', i) + 8
        data[i] = ord("0") if data[i] != ord("0") else ord("1")
        wfile(path, bytes(data))
        e = self.raises(VerifyFailure, B.open_bundle(path).verify, trusted())
        self.assertIn("does not verify", str(e))

    def test_tampered_payload_member(self):
        path = self.bundle()
        data = bytearray(rfile(path))
        i = data.find(b"payload alpha.bin")
        data[i + 8] ^= 0x01
        wfile(path, bytes(data))
        e = self.raises(VerifyFailure, B.open_bundle(path).verify, trusted())
        self.assertIn("hash mismatch", str(e))

    def test_tampered_manifest_member(self):
        items = raw_members(self.bundle())
        sums = dict((n, sha(d)) for n, d in items.items())
        items["bundle.json"] = items["bundle.json"].replace(b"alpha", b"omega", 1)
        path = forge(os.path.join(self.tmp, "t"), items, sums=sums)     # signed sums, wrong manifest hash
        e = self.raises(VerifyFailure, B.open_bundle(path).verify, trusted())
        self.assertIn("hash mismatch", str(e))

    def test_unlisted_member(self):
        items = raw_members(self.bundle())
        sums = dict((n, sha(d)) for n, d in items.items())
        items["payload/evil.sh"] = b"rm -rf /\n"
        path = forge(os.path.join(self.tmp, "u"), items, sums=sums)
        e = self.raises(VerifyFailure, B.open_bundle(path).verify, trusted())
        self.assertIn("unlisted member payload/evil.sh", str(e))

    def test_listed_but_missing_member(self):
        items = raw_members(self.bundle())
        sums = dict((n, sha(d)) for n, d in items.items())
        sums["payload/ghost"] = "0" * 64
        path = forge(os.path.join(self.tmp, "m"), items, sums=sums)
        self.raises(VerifyFailure, B.open_bundle(path).verify, trusted())

    def test_path_traversal_member_names(self):
        for bad in ("../evil", "payload/../../evil", "/abs/evil", "payload//x", "payload/./x"):
            items = raw_members(self.bundle())
            items[bad] = b"x"
            path = forge(os.path.join(self.tmp, "p"), items)
            e = self.raises(VerifyFailure, B.open_bundle, path)
            self.assertIn("unsafe member name", str(e), bad)

    def _tar_with_type(self, typeflag):
        import hashlib
        hdr = bytearray(512)
        hdr[0:6] = b"payload"[:6]
        hdr[100:108] = b"0000644\x00"
        hdr[124:136] = b"00000000000\x00"
        hdr[156:157] = typeflag
        hdr[257:263] = b"ustar\x00"
        hdr[263:265] = b"00"
        hdr[148:156] = b"        "
        hdr[148:156] = ("%06o\x00 " % sum(hdr)).encode()
        path = os.path.join(self.tmp, "t" + str(ord(typeflag)))
        wfile(path, bytes(hdr) + b"\x00" * 1024)
        return path

    def test_symlink_device_dir_members_rejected(self):
        for flag in (b"2", b"1", b"3", b"4", b"5", b"6"):
            e = self.raises(VerifyFailure, B.open_bundle, self._tar_with_type(flag))
            self.assertIn("non-regular", str(e))

    def test_duplicate_member_names(self):
        path = os.path.join(self.tmp, "dup")
        B.write_tar(path, [("payload/a", b"1"), ("payload/a", b"2")], 0)
        e = self.raises(VerifyFailure, B.open_bundle, path)
        self.assertIn("duplicate member", str(e))

    def test_trailing_garbage_and_truncation(self):
        path = self.bundle()
        data = rfile(path)
        wfile(path, data + b"junk")
        self.raises(VerifyFailure, B.open_bundle, path)
        wfile(path, data[:700])
        self.raises(VerifyFailure, B.open_bundle, path)

    def test_bad_dst_prefix_refused_at_build_and_install(self):
        for dst in ("/etc/passwd", "/app/share/x", "/home/meegoX/x", "/home/meego/../etc/x",
                    "relative/x", "/home/meego/.gdh/state.json", "/home/meego/", "/home/meego/a//b",
                    "/home/meego/a%2Fb"):
            spec = make_spec(self.tmp, dst_override=dst, hooks=False, overlay=False,
                             files=[("/home/meego/x/a.bin", "a.bin", "0644")])
            e = self.raises(Refused, build, self.tmp, spec)
            self.assertTrue("dst" in str(e) or "absolute" in str(e) or "normalized" in str(e)
                            or "forbidden" in str(e), "%s: %s" % (dst, e))
        # installer side: forge a manifest the builder would have refused
        spec = make_spec(self.tmp, hooks=False, overlay=False)
        good = B.open_bundle(build(self.tmp, spec)).verify(trusted())
        m = json.loads(good.read("bundle.json").decode())
        m["components"][0]["files"][0]["dst"] = "/etc/evil"
        items = raw_members(good.path)
        items["bundle.json"] = dumps(m)
        path = forge(os.path.join(self.tmp, "f"), items)
        e = self.raises(Refused, B.open_bundle(path).verify, trusted())
        self.assertIn("outside allowed prefixes", str(e))

    def test_refused_flags(self):
        for flag in ("ibox_policy_change", "transmits_vehicle_bus", "micom_write"):
            spec = make_spec(self.tmp, flags=[flag], hooks=False, overlay=False)
            e = self.raises(Refused, build, self.tmp, spec)
            self.assertIn("refused by the public installer", str(e))
        spec = make_spec(self.tmp, flags=["something_new"], hooks=False, overlay=False)
        e = self.raises(Refused, build, self.tmp, spec)
        self.assertIn("unknown flag", str(e))

    def test_refused_flags_at_install_time(self):
        good = B.open_bundle(self.bundle()).verify(trusted())
        m = json.loads(good.read("bundle.json").decode())
        m["components"][0]["flags"] = ["ibox_policy_change"]
        items = raw_members(good.path)
        items["bundle.json"] = dumps(m)
        path = forge(os.path.join(self.tmp, "f"), items)
        rc, out = gdh(self.root, "verify", path)
        self.assertEqual(rc, 2)
        self.assertIn("ibox_policy_change", out)

    def test_expect_old_required_and_member_hash_must_match_manifest(self):
        good = B.open_bundle(self.bundle()).verify(trusted())
        m = json.loads(good.read("bundle.json").decode())
        m["components"][0]["files"][0]["sha256"] = "1" * 64
        items = raw_members(good.path)
        items["bundle.json"] = dumps(m)
        e = self.raises(Refused, B.open_bundle(forge(os.path.join(self.tmp, "g"), items)).verify, trusted())
        self.assertIn("does not match SHA256SUMS", str(e))

    def test_min_installer(self):
        spec = make_spec(self.tmp)
        j = json.loads(rfile(spec + "/bundle.in.json").decode())
        j["min_installer"] = "9.0.0"
        wfile(spec + "/bundle.in.json", dumps(j))
        e = self.raises(Refused, build, self.tmp, spec)
        self.assertIn("needs installer", str(e))

    def test_build_is_reproducible(self):
        spec = make_spec(self.tmp)
        a, b = os.path.join(self.tmp, "a"), os.path.join(self.tmp, "b")
        B.build_bundle(spec, signer(), a, created="2020-01-01T00:00:00Z")
        B.build_bundle(spec, signer(), b, created="2020-01-01T00:00:00Z")
        self.assertEqual(rfile(a), rfile(b))


if __name__ == "__main__":
    unittest.main()
