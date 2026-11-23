"""Host regressions for the Plus PDF port's artifacts and staging tools.

No device and no MuPDF build are required: the engine manifest and the staging
script are pure file operations, so a synthetic ELF/blob pair pins the pairing
rule (appTag == sha256(ELF)) that the device's 0xb0 comparison relies on.
"""
from __future__ import annotations

import hashlib
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


class StagingTest(unittest.TestCase):
    def test_sha_only_matches_files(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            engine = tmpdir / "pdfmod-rv.bin"
            bundle = tmpdir / "pdf_full_assets.bin"
            engine.write_bytes(b"engine-bytes" * 100)
            bundle.write_bytes(b"bundle-bytes" * 100)
            out = subprocess.check_output(
                [
                    sys.executable,
                    str(ROOT / "ports/metalio_plus/scripts/stage_pdf_sd.py"),
                    "--engine",
                    str(engine),
                    "--bundle",
                    str(bundle),
                    "--sha-only",
                ],
                text=True,
            )
            self.assertIn(sha256(engine), out)
            self.assertIn(sha256(bundle), out)

    def test_copies_to_card_layout(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            card = tmpdir / "card"
            card.mkdir()
            engine = tmpdir / "pdfmod-rv.bin"
            bundle = tmpdir / "pdf_full_assets.bin"
            engine.write_bytes(b"E" * 4096)
            bundle.write_bytes(b"B" * 8192)
            subprocess.check_call(
                [
                    sys.executable,
                    str(ROOT / "ports/metalio_plus/scripts/stage_pdf_sd.py"),
                    "--card",
                    str(card),
                    "--engine",
                    str(engine),
                    "--bundle",
                    str(bundle),
                ],
                stdout=subprocess.DEVNULL,
            )
            self.assertEqual((card / ".crosspoint/pdf/pdfmod.bin").read_bytes(), engine.read_bytes())
            self.assertEqual((card / ".crosspoint/pdf_assets.bin").read_bytes(), bundle.read_bytes())


class EngineManifestTest(unittest.TestCase):
    def test_manifest_binds_to_elf_sha(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            elf = tmpdir / "app.elf"
            blob = tmpdir / "pdfmod.bin"
            out = tmpdir / "manifest.txt"
            elf.write_bytes(b"\x7fELF" + os.urandom(2048))
            # The manifest builder refuses a blob whose header appTag (bytes
            # 60..92) is not sha256(ELF); a synthetic blob must carry it too.
            tag = hashlib.sha256(elf.read_bytes()).digest()
            blob_data = bytearray(os.urandom(4096))
            blob_data[60:92] = tag
            blob.write_bytes(bytes(blob_data))
            subprocess.check_call(
                [
                    sys.executable,
                    str(ROOT / "scripts/build_pdf_engine_manifest.py"),
                    "--firmware-elf",
                    str(elf),
                    "--pdfmod",
                    str(blob),
                    "--url",
                    "https://example.invalid/pdfmod.bin",
                    "--out",
                    str(out),
                ],
                stdout=subprocess.DEVNULL,
            )
            fields = out.read_text().strip().split("\t")
            self.assertEqual(len(fields), 4)
            self.assertEqual(fields[0], "https://example.invalid/pdfmod.bin")
            self.assertEqual(int(fields[1]), blob.stat().st_size)
            self.assertEqual(fields[2], sha256(blob))
            self.assertEqual(fields[3], sha256(elf))


class BuiltArtifactsTest(unittest.TestCase):
    """Skip when the RISC-V build outputs are absent (clean checkout / CI)."""

    def test_module_header_tags_the_firmware_elf(self) -> None:
        elf = ROOT / "ports/metalio_plus/build_shell/cpyos_metalio_plus.elf"
        module = ROOT / "build/pdfmod-rv.bin"
        if not elf.is_file() or not module.is_file():
            self.skipTest("build artifacts absent")
        data = module.read_bytes()
        self.assertGreater(len(data), 128)
        magic, version, abi = struct.unpack_from("<IHH", data, 0)
        self.assertEqual(magic, 0x31504D43)
        self.assertEqual(version, 1)
        self.assertEqual(abi, 3)
        # appTag sits after 15 u32 fields (56 bytes) + the 4-byte reserved slot.
        self.assertEqual(data[60:92], hashlib.sha256(elf.read_bytes()).digest())
        # The CRC fields must describe the images the loader will verify.
        (code_size,) = struct.unpack_from("<I", data, 20)
        (code_crc,) = struct.unpack_from("<I", data, 24)
        self.assertEqual(data[0x10000:0x10000 + code_size].__len__(), code_size)
        import zlib

        self.assertEqual(zlib.crc32(data[0x10000:0x10000 + code_size]) & 0xFFFFFFFF, code_crc)

    def test_asset_bundle_header(self) -> None:
        bundle = ROOT / "build/pdf_full_assets.bin"
        if not bundle.is_file():
            self.skipTest("asset bundle absent")
        data = bundle.read_bytes()
        self.assertEqual(data[:4], b"PFPK")
        (font_raw, font_comp, cmap_size) = struct.unpack_from("<III", data, 8)
        self.assertGreater(font_raw, 0)
        self.assertGreater(font_comp, 0)
        self.assertGreater(cmap_size, 0)
        self.assertEqual(len(data) - 20, font_comp + cmap_size)


if __name__ == "__main__":
    unittest.main()
