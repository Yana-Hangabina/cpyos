#!/usr/bin/env python3
"""Negative cases for the three historical release failure shapes (R2.4)."""
from __future__ import annotations

import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "scripts" / "tests"))

import release_descriptor as rd  # noqa: E402
import release_verify as rv  # noqa: E402
from test_install_plan import write_release  # noqa: E402


class ReleaseVerificationShapesTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="cpyos_release_verify_")
        self.dir = pathlib.Path(self.tmp.name) / "release"
        self.dir.mkdir()
        write_release(self.dir, "readpico")
        (self.dir / "readpico-factory.bin").write_bytes(b"factory")

    def tearDown(self):
        self.tmp.cleanup()

    def test_latest_pointer_stolen_by_plus_is_rejected(self):
        pointers = {"latest": "cpyos-plus-0.8.12-e4p"}
        with self.assertRaises(rv.VerificationError):
            rv.verify_latest_pointer(pointers, "readpico", "0.8.12")
        with self.assertRaises(rv.VerificationError):
            rv.verify_latest_pointer({"latest": "0.8.11"}, "readpico", "0.8.12")
        rv.verify_latest_pointer({"latest": "0.8.12"}, "readpico", "0.8.12")

    def test_manifest_naming_missing_asset_is_rejected(self):
        rv.verify_manifest_assets(self.dir, "readpico-packs.txt")
        (self.dir / "pinyin.dat").unlink()
        with self.assertRaises(rv.VerificationError):
            rv.verify_manifest_assets(self.dir, "readpico-packs.txt")

    def test_factory_and_app_only_are_not_interchangeable(self):
        factory = rd.build_descriptor(self.dir, "readpico", "0.8.12", "factory")
        ota = rd.build_descriptor(self.dir, "readpico", "0.8.12", "ota-app")
        rv.verify_artifact_kind(self.dir, factory, "factory")
        rv.verify_artifact_kind(self.dir, ota, "ota-app")
        with self.assertRaises(rv.VerificationError):
            rv.verify_artifact_kind(self.dir, ota, "factory")
        with self.assertRaises(rv.VerificationError):
            rv.verify_artifact_kind(self.dir, factory, "ota-app")
        with self.assertRaises(rv.VerificationError):
            rv.verify_final_assets(self.dir, ota, {"latest": "0.8.12"}, "plus", "0.8.12",
                                   "factory", "plus-packs.txt")

    def test_full_final_asset_check_passes_for_expected_shape(self):
        ota = rd.build_descriptor(self.dir, "readpico", "0.8.12", "ota-app")
        rv.verify_final_assets(self.dir, ota, {"latest": "0.8.12"}, "readpico",
                               "0.8.12", "ota-app", "readpico-packs.txt")


if __name__ == "__main__":
    unittest.main(verbosity=2)
