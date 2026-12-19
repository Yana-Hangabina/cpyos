#!/usr/bin/env python3
"""ReleaseDescriptor determinism, artifact-kind refusal and explicit channels."""
from __future__ import annotations

import json
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "scripts" / "tests"))

import release_descriptor as rd  # noqa: E402
from test_install_plan import write_release  # noqa: E402


class ReleaseDescriptorTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="cpyos_release_desc_")
        self.dir = pathlib.Path(self.tmp.name) / "release"
        self.dir.mkdir()
        write_release(self.dir, "readpico")
        (self.dir / "readpico-factory.bin").write_bytes(b"factory-image")
        self.previous = pathlib.Path(self.tmp.name) / "previous"
        self.previous.mkdir()
        write_release(self.previous, "readpico")

    def tearDown(self):
        self.tmp.cleanup()

    def test_same_input_produces_identical_bytes(self):
        first = rd.build_descriptor(self.dir, "readpico", "0.8.12", "ota-app",
                                    previous_dir=self.previous, channel="stable")
        second = rd.build_descriptor(self.dir, "readpico", "0.8.12", "ota-app",
                                     previous_dir=self.previous, channel="stable")
        self.assertEqual(rd.descriptor_json(first), rd.descriptor_json(second))
        self.assertEqual(first["schemaVersion"], 1)
        self.assertEqual(first["chipId"], 9)
        self.assertEqual(first["artifactKind"], "ota-app")

    def test_layout_change_refuses_ota_descriptor(self):
        changed = pathlib.Path(self.tmp.name) / "changed"
        changed.mkdir()
        write_release(changed, "readpico")
        rows_table = changed / "readpico-partitions.bin"
        blob = bytearray(rows_table.read_bytes())
        # Shrink app1 size to move the layout key while keeping the table parseable.
        blob[32 * 3 + 8:32 * 3 + 12] = (0x500000).to_bytes(4, "little")
        rows_table.write_bytes(bytes(blob))
        (changed / "readpico-factory.bin").write_bytes(b"factory-image")
        with self.assertRaises(rd.DescriptorError):
            rd.build_descriptor(changed, "readpico", "0.8.12", "ota-app", previous_dir=self.previous)
        factory = rd.build_descriptor(changed, "readpico", "0.8.12", "factory", previous_dir=self.previous)
        self.assertEqual(factory["artifactKind"], "factory")

    def test_wrong_artifact_kind_is_refused_by_every_consumer(self):
        descriptor = rd.build_descriptor(self.dir, "readpico", "0.8.12", "factory",
                                         previous_dir=self.previous)
        for consumer, expected in (("ota", "ota-app"), ("web-flasher", "factory"),
                                   ("market", "factory")):
            if consumer == "ota":
                with self.assertRaises(rd.DescriptorError):
                    rd.consume(descriptor, consumer, "readpico", expected)
            else:
                self.assertEqual("accept", rd.consume(descriptor, consumer, "readpico", expected))
        with self.assertRaises(rd.DescriptorError):
            rd.consume(descriptor, "ota", "plus", "factory")

    def test_invalid_combinations_and_missing_artifact_fail(self):
        with self.assertRaises(rd.DescriptorError):
            rd.build_descriptor(self.dir, "readpico", "0.8.12", "bootloader")
        with self.assertRaises(rd.DescriptorError):
            rd.build_descriptor(self.dir, "readpico", "0.8.12", "plugin")
        descriptor = rd.build_descriptor(self.dir, "readpico", "0.8.12", "factory")
        (self.dir / "readpico-factory.bin").write_bytes(b"tampered")
        with self.assertRaises(rd.DescriptorError):
            rd.validate_descriptor(descriptor, self.dir)

    def test_web_install_plan_carries_the_same_factory_descriptor(self):
        import install_plan
        plans = install_plan.write_plans(self.dir, self.dir / "plans", "0.8.12")
        plan = json.loads(plans["readpico"].read_text(encoding="utf-8"))
        descriptor = plan["releaseDescriptor"]
        self.assertEqual(descriptor["artifactKind"], "factory")
        self.assertEqual(descriptor["boardId"], "readpico")
        self.assertEqual(descriptor["chipId"], plan["chipId"])
        self.assertEqual(descriptor["layoutKey"], plan["layoutKey"])
        self.assertEqual(rd.consume(descriptor, "web-flasher", "readpico", "factory"), "accept")
        with self.assertRaises(rd.DescriptorError):
            rd.consume(descriptor, "ota", "readpico", "ota-app")
        self.assertEqual(descriptor["sha256"],
                         rd._sha256(self.dir / descriptor["primaryArtifact"]))

    def test_creating_release_does_not_move_channel_pointers(self):
        pointers = {"stable": "0.8.11", "beta": "0.8.11", "development": "0.8.11"}
        before = json.dumps(pointers, sort_keys=True)
        rd.build_descriptor(self.dir, "readpico", "0.8.12", "factory")
        self.assertEqual(before, json.dumps(pointers, sort_keys=True))
        advanced = rd.advance_channel(pointers, "beta", "0.8.12")
        self.assertEqual(advanced["beta"], "0.8.12")
        self.assertEqual(advanced["stable"], "0.8.11")
        self.assertEqual(pointers["beta"], "0.8.11")


if __name__ == "__main__":
    unittest.main(verbosity=2)
