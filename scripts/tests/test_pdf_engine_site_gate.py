#!/usr/bin/env python3
"""Host tests for the pdf-engine gate in scripts/build_cpyos_site.py.

Why this matters: `site/pdf-engine/` is the whole mechanism behind "update the
PDF engine without re-flashing" -- the device reads the manifest, downloads the
sibling blob and checks size + sha256 before erasing anything.  Before this
gate, the site builder verified the OTA manifests and flasher parts but said
nothing about those two files, so publishing a fresh manifest beside a stale
blob (or forgetting one of them) reached production and made 检查更新 fail on
every device.

The gate also compares the staged engine's appTag against the `0xb0` ELF SHA of
the firmware image published in the same release -- the same equality the device
enforces before it will run the engine.  That check found a real mismatch here on
its first run (a staged `pdfmod.bin` paired to an older app), which would have
published an update every device on the new firmware refused to install.
"""
from __future__ import annotations

import hashlib
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from build_cpyos_site import check_pdf_engine, firmware_is_xip_build  # noqa: E402

REPO = Path(__file__).resolve().parents[2]

APP_TAG = "a" * 64


def module_blob(tag: str = APP_TAG, body: bytes = b"engine-bytes") -> bytes:
    """A blob whose PdfModuleHeader carries `tag` at offset 60..92.

    The real gate reads that field, so a fixture of arbitrary bytes would test a
    rule the shipped code never applies.
    """
    head = bytearray(60)
    return bytes(head) + bytes.fromhex(tag) + body


def firmware_image(tag: str = APP_TAG) -> bytes:
    """A firmware .bin carrying `tag` at 0xb0, which is the ELF SHA the device uses."""
    head = bytearray(0xB0)
    return bytes(head) + bytes.fromhex(tag) + b"\0" * 16


class PdfEngineSiteGate(unittest.TestCase):
    def setUp(self) -> None:
        import tempfile

        self._tmp = Path(tempfile.mkdtemp())
        self.site = self._tmp / "site"
        self.engine = self.site / "pdf-engine"
        self.engine.mkdir(parents=True)
        self.fw = self._tmp / "readpico-firmware.bin"
        self.fw.write_bytes(firmware_image())

    def tearDown(self) -> None:
        import shutil

        shutil.rmtree(self._tmp, ignore_errors=True)

    def publish(self, blob: bytes | None = None, size: int | None = None, sha: str | None = None,
                name: str = "pdfmod.bin", tag: str = APP_TAG) -> None:
        blob = module_blob(tag) if blob is None else blob
        (self.engine / name).write_bytes(blob)
        url = f"https://example.invalid/cpyos/pdf-engine/{name}"
        digest = sha or hashlib.sha256(blob).hexdigest()
        line = f"{url}\t{size if size is not None else len(blob)}\t{digest}\t{tag}"
        (self.engine / "manifest-v1.txt").write_text(line + "\n", encoding="utf-8")

    def refused(self, site: Path, firmware: Path | None = None) -> str:
        """Run the gate expecting failure, and return *why* it failed.

        `build_cpyos_site.fail()` prints the reason and raises SystemExit(1), so
        the exception carries nothing: the message only exists on stderr.  Without
        this the negative tests would pass on any unrelated refusal, which is how a
        gate test stops meaning anything once a new check is added.
        """
        import contextlib
        import io

        firmware = self.fw if firmware is None else firmware

        buf = io.StringIO()
        with self.assertRaises(SystemExit):
            with contextlib.redirect_stderr(buf):
                check_pdf_engine(site, firmware)
        return buf.getvalue()

    def test_absent_directory_is_not_an_error(self):
        check_pdf_engine(self._tmp / "no-such-site")

    def test_xip_firmware_without_an_engine_is_refused(self):
        # The case the old unconditional `return` let through: publish an XIP app and
        # forget the engine, after which no device on that firmware can ever update
        # PDF rendering, because 检查更新 cannot fetch a list that was never shipped.
        fw = self._tmp / "xip-firmware.bin"
        fw.write_bytes(firmware_image() + b"\0refusing the XIP engine\0")
        self.assertIn("does not exist", self.refused(self._tmp / "no-such-site", fw))

    def test_plain_firmware_needs_no_engine_directory(self):
        # A non-PDF release must stay unaffected -- otherwise this gate would block
        # every ordinary build instead of only the one class of mistake.
        fw = self._tmp / "plain-firmware.bin"
        fw.write_bytes(firmware_image())
        self.assertFalse(firmware_is_xip_build(fw))
        check_pdf_engine(self._tmp / "no-such-site", fw)

    def test_translation_text_is_not_an_xip_marker(self):
        """The trap this gate had while being written.

        '/pdfmod.bin' is the text of STR_PDF_ENGINE_INSTALL, so it ships inside the
        embedded translation blob of EVERY firmware -- including normal releases that
        have no pdfmod partition at all.  Keying the XIP test on it would make this
        gate refuse every ordinary release for missing site/pdf-engine/.
        Asserted against the real yaml string, not a paraphrase of it.
        """
        import re

        yaml = (REPO / "lib" / "I18n" / "translations" / "english.yaml").read_text(encoding="utf-8")
        match = re.search(r'^STR_PDF_ENGINE_INSTALL:\s*"([^"]+)"', yaml, re.M)
        self.assertIsNotNone(match, "the label this test guards is gone from the translations")
        label = match.group(1).encode("utf-8")
        self.assertIn(b"/pdfmod.bin", label)

        # A normal firmware: translations present, XIP loader absent.
        normal = self._tmp / "normal-firmware.bin"
        normal.write_bytes(firmware_image() + b"\0" + label + b"\0")
        self.assertFalse(firmware_is_xip_build(normal))
        check_pdf_engine(self._tmp / "no-such-site", normal)

    def test_xip_marker_actually_exists_in_a_real_image(self):
        """The gate's premise, checked against bytes rather than against the #ifs."""
        real = REPO / ".pio" / "build" / "readpico_pdf" / "firmware.bin"
        if not real.is_file():
            self.skipTest("build -e readpico_pdf first")
        self.assertTrue(firmware_is_xip_build(real),
                        "the marker the gate keys on is not in the XIP image")

    def test_consistent_pair_passes(self):
        self.publish()
        check_pdf_engine(self.site, self.fw)

    def test_missing_app_image_is_refused(self):
        # Pairing is the whole point, so 'cannot check' must not mean 'pass'.
        self.publish()
        self.assertIn('cannot verify the engine/app pairing',
                      self.refused(self.site, self._tmp / 'absent.bin'))

    def test_engine_paired_for_a_different_app_is_refused(self):
        # The device refuses an engine whose appTag is not its own ELF SHA, so a
        # published pair like this ships an update nobody can install.
        self.publish()
        self.fw.write_bytes(firmware_image(tag="b" * 64))
        self.assertIn("paired for a different firmware", self.refused(self.site))

    def test_stale_blob_is_refused(self):
        self.publish()
        # Same length, different bytes: otherwise the size check fires first and
        # this test would be asserting the sha rule while exercising the size one.
        (self.engine / "pdfmod.bin").write_bytes(b"\0" * (self.engine / "pdfmod.bin").stat().st_size)
        self.assertIn("sha256", self.refused(self.site))

    def test_manifest_and_blob_header_app_tag_must_agree(self):
        # A manifest describing one build while the sibling blob is another: the
        # download would succeed and then be refused at load.
        self.publish(tag="c" * 64)
        text = (self.engine / "manifest-v1.txt").read_text(encoding="utf-8")
        (self.engine / "manifest-v1.txt").write_text(text.replace("c" * 64, APP_TAG), encoding="utf-8")
        self.assertIn("the manifest describes a different blob", self.refused(self.site))

    def test_wrong_sha_is_refused(self):
        self.publish(sha="f" * 64)
        self.assertIn("sha256", self.refused(self.site))

    def test_wrong_size_is_refused(self):
        self.publish(size=7)
        self.assertIn("is 7 B", self.refused(self.site))

    def test_missing_manifest_is_refused(self):
        self.publish()
        (self.engine / "manifest-v1.txt").unlink()
        self.assertIn("without manifest-v1.txt", self.refused(self.site))

    def test_missing_blob_is_refused(self):
        self.publish()
        (self.engine / "pdfmod.bin").unlink()
        self.assertIn("which is not in", self.refused(self.site))

    def test_malformed_line_is_refused(self):
        (self.engine / "manifest-v1.txt").write_text("just-a-url\n", encoding="utf-8")
        (self.engine / "pdfmod.bin").write_bytes(b"x")
        self.assertIn("expected url/size/sha256/appTag", self.refused(self.site))

    def test_short_app_tag_is_refused(self):
        self.publish()
        text = (self.engine / "manifest-v1.txt").read_text(encoding="utf-8")
        (self.engine / "manifest-v1.txt").write_text(text.replace(APP_TAG, "deadbeef"), encoding="utf-8")
        self.assertIn("bad appTag", self.refused(self.site))

    def test_every_line_is_checked(self):
        # Two assets: corrupting only the second must still fail, and fail on the
        # second one -- an early return after asset one would hide it.
        self.publish()
        second_blob = module_blob(tag="d" * 64)
        (self.engine / "pdfmod2.bin").write_bytes(second_blob)
        extra = (f"https://example.invalid/cpyos/pdf-engine/pdfmod2.bin\t{len(second_blob)}\t"
                 f"{'0' * 64}\t{'d' * 64}\n")
        (self.engine / "manifest-v1.txt").write_text(
            (self.engine / "manifest-v1.txt").read_text(encoding="utf-8") + extra, encoding="utf-8")
        self.assertIn("pdfmod2.bin", self.refused(self.site))


if __name__ == "__main__":
    unittest.main()
