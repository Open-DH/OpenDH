# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""The overlay format, on an invented screen file."""
import unittest

from common import OVERLAY_GEN, QML, STOCK_QML, T, sha
from gdh import overlay, policy, txn
from gdh.errors import Refused
from gdh.util import dumps, loads


class OverlayFormatTests(T):
    def test_synthetic_spec_gives_the_expected_file(self):
        self.assertEqual(sha(overlay.apply_spec(OVERLAY_GEN, STOCK_QML)), OVERLAY_GEN["result_sha256"])

    def test_malformed_generator_is_a_refusal_not_an_internal_error(self):
        for bad in ({}, {"format": "gdh-overlay/1"},
                    {"format": "gdh-overlay/1", "target": "x", "ops": []}):
            self.assertRaises(Refused, txn.parse_generator, dumps(bad))

    def test_overlay_target_policy_is_ui_only(self):
        self.assertIsNone(policy.check_target(QML))
        self.assertIn("outside allowed UI", policy.check_target("/etc/sudoers"))

    def test_malformed_op_shape_is_an_overlay_error(self):
        spec = loads(dumps(OVERLAY_GEN))
        spec["ops"].append({"op": "insert_after", "text": ["x"]})
        try:
            overlay.apply_spec(spec, STOCK_QML)
        except overlay.OverlayError as e:
            self.assertIn("missing line", str(e))
            return
        self.fail("malformed op was accepted")

    def test_retired_simple_format_is_refused(self):
        retired = {"ops": [{"op": "replace", "find": "stock", "with": "carplay", "count": 1}]}
        try:
            overlay.apply_spec(retired, STOCK_QML)
        except overlay.OverlayError as e:
            self.assertIn("gdh-overlay/1", str(e))
            return
        self.fail("retired generator format was accepted")

    def test_installer_rejects_stock_hash_mismatch(self):
        spec = dict(OVERLAY_GEN)
        try:
            overlay.apply_spec(spec, STOCK_QML + b"x")
        except overlay.OverlayError as e:
            self.assertIn("stock file hash", str(e))
            return
        self.fail("stock hash mismatch was accepted")

    def test_installer_rejects_result_hash_mismatch(self):
        spec = loads(dumps(OVERLAY_GEN))
        spec["result_sha256"] = "0" * 64
        try:
            overlay.apply_spec(spec, STOCK_QML)
        except overlay.OverlayError as e:
            self.assertIn("result hash", str(e))
            return
        self.fail("result hash mismatch was accepted")


if __name__ == "__main__":
    unittest.main()
