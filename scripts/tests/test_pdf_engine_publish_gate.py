#!/usr/bin/env python3
"""Gate tests for publishing a staged PDF engine (verify_release_artifacts.check_pdf_engine).

A PDF engine image is a second artifact with its own pairing rule, and it fails in the worst
place: after the user has downloaded ~2 MB, when the loader refuses it.  Worse, a rebuilt
engine is often exactly the same SIZE as the previous one (measured with this feature:
1,863,304 bytes before and after), so a stale `site/pdf-engine/pdfmod.bin` looks plausible in
a diff, on a release page, and in a content-length header.  This gate exists because that
stale case happened for real during development, twice over: an image stamped with an older
firmware's appTag sat in `site/` while the tree had already moved on.

Every test asserts an OUTCOME, and the two negative paths are checked as carefully as the
positive one -- a gate that cannot fail is not a gate.
"""
from __future__ import annotations

import hashlib
import importlib.util
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("verify_release_artifacts",
                                              ROOT / "scripts" / "verify_release_artifacts.py")
vra = importlib.util.module_from_spec(SPEC)
sys.argv = ["verify_release_artifacts"]
SPEC.loader.exec_module(vra)

SIZE = 1024


def good_abi() -> int:
    """The ABI the firmware actually requires, read the same way the gate reads it.

    A fixture must not invent its own number here: an earlier draft used 9, which made the
    positive case error out and -- worse -- made the negative cases "pass" for the wrong
    reason, because every image was refused on the ABI before the rule under test ran.
    """
    return vra._header_constant("kPdfModuleAbiVersion")


def engine_bytes(abi: int | None = None, magic: int = vra.PDF_MODULE_MAGIC) -> bytes:
    abi = good_abi() if abi is None else abi
    """A minimal but self-consistent pdfmod image: header + code padding."""
    head = bytearray(struct.pack("<IHHI", magic, 1, abi, 0x10000))
    # codeOffset, entryOffset, codeSize, codeCrc, rodataOff, rodataSize, rodataCrc,
    # dataOff, dataSize, dataCrc, bss, reserved
    head += struct.pack("<12I", 0x10000, 0x40, 0x200, 0, 0x20000, 0x100, 0, 0x30000, 0x100, 0, 0x100, 0)
    head += b"\0" * (SIZE - len(head))
    return bytes(head) + b"\xAA" * (SIZE - len(head))


def firmware_bytes(app_tag: bytes) -> bytes:
    """A firmware image whose 0xB0 field carries the ELF SHA the engine must pair with."""
    image = bytearray(0x200)
    image[vra.ELF_SHA256_OFFSET:vra.ELF_SHA256_OFFSET + 32] = app_tag
    return bytes(image)


class TestPdfEnginePublishGate(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        (self.root / "site" / "pdf-engine").mkdir(parents=True)
        self.firmware = Path(self._tmp.name) / "firmware.bin"
        self.engine = engine_bytes()
        tag = hashlib.sha256(self.engine).hexdigest()  # arbitrary; only equality matters
        self.firmware.write_bytes(firmware_bytes(bytes.fromhex(tag)))
        self.tag = tag

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def stage(self, blob: bytes | None = None, size: int | None = None, sha: str | None = None,
              app_tag: str | None = None, name: str = "pdfmod.bin",
              url: str | None = None) -> None:
        blob = self.engine if blob is None else blob
        (self.root / "site" / "pdf-engine" / name).write_bytes(blob)
        link = url or f"https://yana-hangabina.github.io/cpyos/pdf-engine/{name}"
        line = "\t".join([link, str(len(blob) if size is None else size),
                          sha or hashlib.sha256(blob).hexdigest(), app_tag or self.tag])
        (self.root / "site" / "pdf-engine" / "manifest-v1.txt").write_text(line + "\n")

    def run_gate(self, staged_required: bool = True):
        return vra.check_pdf_engine(self.root, str(self.firmware), staged_required)

    def test_paired_engine_is_accepted(self) -> None:
        self.stage()
        notes = self.run_gate()
        self.assertEqual(len(notes), 1)
        self.assertIn("pairs with this firmware", notes[0])
        self.assertIn(f"ABI {good_abi()}", notes[0])

    def test_missing_staging_is_not_an_error_when_nothing_is_published(self) -> None:
        notes = self.run_gate(staged_required=False)
        self.assertIn("not staged", notes[0])

    def test_staged_engine_without_a_firmware_flag_is_refused(self) -> None:
        # Publishing site/ silently unverified is the hole this closes.
        self.stage()
        with self.assertRaises(SystemExit):
            self.run_gate(staged_required=False)

    def test_stale_appTag_is_refused(self) -> None:
        # The exact accident this gate was written for: the staged engine still names the
        # firmware it was built against, but that firmware is no longer the one being shipped.
        self.stage(app_tag="00" * 32)
        try:
            self.run_gate()
        except SystemExit:
            return
        self.fail("an engine bound to a different firmware was accepted")

    def test_tampered_abi_is_refused(self) -> None:
        # The tag must be recomputed so only the ABI disagrees -- otherwise this test would
        # pass for the wrong reason (it would fail on the tag first).
        blob = engine_bytes(abi=good_abi() - 1)
        tag = hashlib.sha256(self.engine).hexdigest()
        self.firmware.write_bytes(firmware_bytes(bytes.fromhex(tag)))
        self.stage(blob=blob, app_tag=tag)
        try:
            self.run_gate()
        except SystemExit:
            return
        self.fail("an engine with the wrong ABI was accepted")

    def test_size_and_sha_must_match_the_staged_blob(self) -> None:
        self.stage(size=len(self.engine) - 1)
        with self.assertRaises(SystemExit):
            self.run_gate()
        self.stage(sha="f" * 64)
        with self.assertRaises(SystemExit):
            self.run_gate()

    def test_manifest_url_must_live_where_the_firmware_looks(self) -> None:
        # The firmware's default is compiled from platformio.ini; a manifest pointing
        # somewhere else means someone renamed a directory and finds out in production.
        if not vra._platformio_pdf_manifest_url():
            self.skipTest("platformio.ini defines no engine manifest URL")
        self.stage(url="https://example.org/elsewhere/pdfmod.bin")
        with self.assertRaises(SystemExit):
            self.run_gate()

    def test_not_an_engine_image_is_refused(self) -> None:
        blob = engine_bytes(magic=0xDEADBEEF)
        tag = hashlib.sha256(blob).hexdigest()
        self.firmware.write_bytes(firmware_bytes(bytes.fromhex(tag)))
        self.stage(blob=blob, app_tag=tag)
        with self.assertRaises(SystemExit):
            self.run_gate()

    def test_malformed_manifest_lines_are_refused(self) -> None:
        for line in ("only\ttwo\tfields", "\t".join(["https://x/y", "notanumber", "a" * 64, "b" * 64])):
            (self.root / "site" / "pdf-engine" / "pdfmod.bin").write_bytes(self.engine)
            (self.root / "site" / "pdf-engine" / "manifest-v1.txt").write_text(line + "\n")
            with self.assertRaises(SystemExit):
                self.run_gate()


if __name__ == "__main__":
    unittest.main(verbosity=2)
