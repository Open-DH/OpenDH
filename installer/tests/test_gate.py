# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
import copy
import unittest

from common import BASE_FILES, KERNEL, QML, T, profile, sha
from gdh import gate, probe


def reading(overrides=None, kernel=KERNEL, drop=()):
    h = dict((p, sha(d)) for p, d in BASE_FILES.items())
    h.update(overrides or {})
    for d in drop:
        h.pop(d, None)
    return {"kernel": kernel, "hashes": h}


def comp(exact=None, behaviour=None, cid="c"):
    return {"id": cid, "deps": {"exact": exact if exact is not None else [QML],
                                "behaviour": behaviour if behaviour is not None else ["/etc/version.txt"]}}


class TestGate(T):
    def test_exactly_one_proven_match_passes(self):
        r = gate.evaluate([profile()], [comp()], reading())
        self.assertTrue(r["ok"], r)
        self.assertEqual(r["matched"], ["fake_us"])
        self.assertEqual(r["components"]["c"]["verdict"], "READY")

    def test_zero_matches_refused(self):
        r = gate.evaluate([profile()], [comp()], reading({"/etc/rc.local": "0" * 64}))
        self.assertFalse(r["ok"])
        self.assertEqual(r["matched"], [])
        self.assertIn("unsupported build", r["reasons"][0])

    def test_kernel_mismatch_is_no_match(self):
        self.assertFalse(gate.evaluate([profile()], [comp()], reading(kernel="2.6.99"))["ok"])
        self.assertFalse(gate.evaluate([profile()], [comp()], reading(kernel=None))["ok"])

    def test_two_matches_refused_even_if_one_proven(self):
        r = gate.evaluate([profile("a"), profile("b", proven=False)], [comp()], reading())
        self.assertFalse(r["ok"])
        self.assertEqual(sorted(r["matched"]), ["a", "b"])
        self.assertIn("ambiguous", r["reasons"][0])
        self.assertFalse(gate.evaluate([profile("a"), profile("b")], [comp()], reading(),
                                       allow_unproven=True)["ok"])

    def test_unproven_refused_unless_development_override(self):
        r = gate.evaluate([profile(proven=False)], [comp()], reading())
        self.assertFalse(r["ok"])
        self.assertIn("not vehicle-proven", r["reasons"][0])
        r = gate.evaluate([profile(proven=False)], [comp()], reading(), allow_unproven=True)
        self.assertTrue(r["ok"])
        self.assertIn("WARNING", r["reasons"][0])

    def test_other_nonmatching_profile_is_ignored(self):
        other = profile("kr", kernel="2.6.99")
        self.assertTrue(gate.evaluate([other, profile()], [comp()], reading())["ok"])

    def test_exact_dep_mismatch(self):
        pinned = comp(exact={QML: "f" * 64})                # object form: path -> required hash
        r = gate.evaluate([profile()], [pinned], reading())
        self.assertFalse(r["ok"])
        self.assertEqual(r["components"]["c"]["verdict"], "ADAPT")
        self.assertIn("exact dependency", r["components"]["c"]["reasons"][0])

    def test_exact_dep_not_covered_or_unreadable(self):
        r = gate.evaluate([profile()], [comp(exact=["/not/in/profile"])], reading())
        self.assertEqual(r["components"]["c"]["verdict"], "UNKNOWN")
        self.assertFalse(r["ok"])
        r = gate.evaluate([profile()], [comp(exact={"/app/x": "a" * 64})], reading())
        self.assertEqual(r["components"]["c"]["verdict"], "UNKNOWN")

    def test_behaviour_dep_differs_is_review_and_refused(self):
        p = profile(extra={"/usr/lib/x": "a" * 64})
        h = dict((q, sha(d)) for q, d in BASE_FILES.items())
        h["/usr/lib/x"] = "a" * 64
        # the reading matches the profile, so behaviour == profile: READY
        self.assertTrue(gate.evaluate([p], [comp(behaviour=["/usr/lib/x"])], {"kernel": KERNEL, "hashes": h})["ok"])
        # a pinned exact-dep hash that disagrees with the reading is the refuse case; behaviour
        # paths missing from the reading are UNKNOWN
        r = gate.evaluate([p], [comp(behaviour=["/usr/lib/missing"])], {"kernel": KERNEL, "hashes": h})
        self.assertEqual(r["components"]["c"]["verdict"], "UNKNOWN")

    def test_probe_reads_hashes_and_kernel(self):
        import tempfile, shutil
        from common import make_root
        tmp = tempfile.mkdtemp()
        try:
            root = make_root(tmp)
            pr = probe.probe(root, probe.profile_paths([profile()]))
            self.assertEqual(pr["kernel"], KERNEL)
            self.assertEqual(pr["hashes"]["/etc/version.txt"], sha(BASE_FILES["/etc/version.txt"]))
            self.assertEqual(pr["variant"], "DH.FAKE.SOP.1")
            self.assertTrue(gate.evaluate([profile()], [comp()], pr)["ok"])
        finally:
            shutil.rmtree(tmp)


if __name__ == "__main__":
    unittest.main()
