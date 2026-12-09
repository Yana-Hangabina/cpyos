"""Host regression for the CloudZao factory-image assembler.

The market burner only installs a blank/stock Plus when the uploaded file is a
factory image (0xFF prefix, partition table at 0x8000, app at 0x10000). This
suite builds a synthetic IDF output and pins both the accepted layout and the
refusals that keep a bad upload away from users.
"""
from __future__ import annotations

import importlib.util
import json
import pathlib
import sys
import struct
import tempfile
import unittest

PORT_DIR = pathlib.Path(__file__).resolve().parents[1]
SCRIPTS = PORT_DIR / "scripts"
PARTITIONS = PORT_DIR / "partitions_plus_ota.csv"


def load_script(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / filename)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


factory = load_script("factory_builder", "build_factory_image.py")


def encode_table(rows: list[dict]) -> bytes:
    blob = bytearray()
    for row in rows:
        entry = struct.pack("<HBBII", 0x50AA, 0, 0, row["offset"], row["size"])
        entry += row["name"].encode("ascii")[:16].ljust(16, b"\0")
        entry += struct.pack("<I", 0)
        blob += entry
    return bytes(blob)


def make_app(version: str = "0.8.9-e4p", project: str = "cpyos_metalio_plus",
             size: int = 0x2000) -> bytes:
    data = bytearray(b"\x00" * size)
    data[0] = 0xE9
    struct.pack_into("<I", data, 0x20, 0xABCD5432)
    data[0x30:0x30 + len(version)] = version.encode("ascii")
    data[0x50:0x50 + len(project)] = project.encode("ascii")
    return bytes(data)


def make_build(root: pathlib.Path, rows: list[dict], app: bytes,
               bootloader_at: bool = True) -> pathlib.Path:
    build = root / "build_shell"
    (build / "bootloader").mkdir(parents=True)
    (build / "partition_table").mkdir()
    (build / "bootloader" / "bootloader.bin").write_bytes(b"\xe9" + b"\x00" * 0xFF)
    (build / "partition_table" / "partition-table.bin").write_bytes(encode_table(rows))
    (build / "ota_data_initial.bin").write_bytes(b"\xff" * 0x2000)
    (build / "cpyos_metalio_plus.bin").write_bytes(app)
    flash_files = {
        "0x8000": "partition_table/partition-table.bin",
        "0xe000": "ota_data_initial.bin",
        "0x10000": "cpyos_metalio_plus.bin",
    }
    if bootloader_at:
        flash_files["0x2000"] = "bootloader/bootloader.bin"
    (build / "flasher_args.json").write_text(json.dumps({"flash_files": flash_files}))
    return build


class FactoryImageTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.tmp.name)
        self.rows = factory.flash.parse_partition_rows(PARTITIONS)
        self.app = make_app()
        self.build = make_build(self.root, self.rows, self.app)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def test_factory_layout(self) -> None:
        image, _ = factory.assemble(self.build, PARTITIONS, "0.8.9-e4p")
        self.assertEqual(len(image), 0x10000 + len(self.app))
        self.assertNotEqual(image[0], 0xE9)
        self.assertEqual(image[0x2000], 0xE9)
        self.assertEqual(image[0x8000:0x8002], b"\xaa\x50")
        self.assertEqual(image[0x10000], 0xE9)
        self.assertEqual(image[0x10000:], self.app)  # exactly what plus_ota strips
        magic, = struct.unpack_from("<I", image, 0x10020)
        self.assertEqual(magic, 0xABCD5432)

    def test_wrong_version_is_refused(self) -> None:
        with self.assertRaises(SystemExit):
            factory.assemble(self.build, PARTITIONS, "9.9.9")

    def test_missing_bootloader_is_refused(self) -> None:
        build = make_build(self.root / "noboot", self.rows, self.app, bootloader_at=False)
        with self.assertRaises(SystemExit):
            factory.assemble(build, PARTITIONS, "0.8.9-e4p")

    def test_partition_table_mismatch_is_refused(self) -> None:
        table = bytearray(encode_table(self.rows))
        offset, size = struct.unpack_from("<II", table, 4)
        struct.pack_into("<I", table, 4, offset + 0x1000)  # move the first row
        (self.build / "partition_table" / "partition-table.bin").write_bytes(table)
        with self.assertRaises(SystemExit):
            factory.assemble(self.build, PARTITIONS, "0.8.9-e4p")

    def test_app_larger_than_slot_is_refused(self) -> None:
        rows = [dict(row) for row in self.rows]
        for row in rows:
            if row["name"] == "app0":
                row["size"] = 0x100
        csv = self.root / "tiny_app_slot.csv"
        lines = ["nvs,data,nvs,0x9000,0x5000,", "otadata,data,ota,0xe000,0x2000,",
                 "app0,app,ota_0,0x10000,0x100,", "app1,app,ota_1,0x670000,0x660000,",
                 "spiffs,data,spiffs,0xcd0000,0x320000,", "coredump,data,coredump,0xff0000,0x10000,"]
        csv.write_text("\n".join(lines) + "\n")
        build = make_build(self.root / "tiny", rows, make_app(size=0x1000))
        with self.assertRaises(SystemExit):
            factory.assemble(build, csv, "0.8.9-e4p")


if __name__ == "__main__":
    unittest.main()