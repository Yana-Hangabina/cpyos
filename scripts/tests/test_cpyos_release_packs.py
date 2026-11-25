"""build_cpyos_release.py's data-manifest completeness gate.

A release bundle is assembled from build/data_manifest.txt, and every role that row is
missing removes a feature without any symptom at boot: no i18n row means 33 languages
silently fall back to English, no web row means the file-transfer page is a recovery stub,
no core row means ordinary Han in book titles and shelf rows draws boxes. The generator
already refuses to omit the core when it fits, so the bundler refusing to package a
manifest that left one out is the second half of that guarantee -- the half that runs at
release time, against whatever file happens to be on disk.
"""

import contextlib
import hashlib
import io
import sys
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[1]
ROOT = SCRIPTS.parent
sys.path.insert(0, str(SCRIPTS))

import build_cpyos_release as bundle  # noqa: E402


def write_manifest(root: Path, roles) -> Path:
    build = root / "build"
    build.mkdir(parents=True, exist_ok=True)
    lines = ["# generated", "partition\tspiffs\t0x00df0000\t0x00200000"]
    for index, role in enumerate(roles):
        blob = build / f"{role}.dat"
        blob.write_bytes(role.encode("utf-8") * (16 + index))
        data = blob.read_bytes()
        address = 0xDF0000 + index * 0x1000
        lines.append("\t".join((
            "data", role, f"0x{index * 0x1000:08x}", f"0x{address:08x}",
            str(len(data)), hashlib.sha256(data).hexdigest(), f"build/{role}.dat",
        )))
    path = build / "data_manifest.txt"
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return path


class RequiredDataRolesTest(unittest.TestCase):
    def test_complete_manifest_is_accepted(self):
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            write_manifest(root, bundle.REQUIRED_DATA_ROLES)
            rows = bundle.read_data_manifest(root)
            self.assertEqual([r["role"] for r in rows], list(bundle.REQUIRED_DATA_ROLES))
            self.assertEqual(rows[0]["offset"], 0xDF0000)

    def test_missing_core_is_refused(self):
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            write_manifest(root, [r for r in bundle.REQUIRED_DATA_ROLES if r != "core"])
            stderr = io.StringIO()
            with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit):
                bundle.read_data_manifest(root)
            self.assertIn("core", stderr.getvalue())

    def test_every_required_role_is_individually_enforced(self):
        """One omission per run: a loop that only checked the first role would pass this."""
        import tempfile

        for missing in bundle.REQUIRED_DATA_ROLES:
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                write_manifest(root, [r for r in bundle.REQUIRED_DATA_ROLES if r != missing])
                with self.assertRaises(SystemExit, msg=missing):
                    bundle.read_data_manifest(root)

    def test_manifest_partition_must_match_the_image(self):
        """The 0.8.0 failure mode: a manifest for another layout, bundled without complaint.

        Read Pico has two partition tables (the plain one and the XIP one the shipping
        environment uses). Packs written at the wrong base are simply never read, so this
        comparison is the difference between a release that works and one that boots into
        English-only UI and a missing reading font.
        """
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            write_manifest(root, bundle.REQUIRED_DATA_ROLES)
            self.assertEqual(
                len(bundle.read_data_manifest(root, spiffs=(0xDF0000, 0x200000))), 6)
            stderr = io.StringIO()
            with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit):
                bundle.read_data_manifest(root, spiffs=(0xE70000, 0x180000))
            self.assertIn("describes spiffs", stderr.getvalue())

    def test_a_swapped_blob_is_refused(self):
        """The path column names a tiered core file; replacing its bytes must be caught.

        This is the release-time mirror of the 15.9 hazard: build/cjk_core.dat is an alias
        for whichever tier was generated last, so a bundle assembled after a Read Pico
        build on the same machine could otherwise carry the narrow carrier while its
        manifest still describes the wide one.
        """
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            write_manifest(root, bundle.REQUIRED_DATA_ROLES)
            (root / "build" / "core.dat").write_bytes(b"someone-else-tier" * 40)
            stderr = io.StringIO()
            with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit):
                bundle.read_data_manifest(root)
            self.assertIn("no longer matches", stderr.getvalue())



class ReleaseContentsTest(unittest.TestCase):
    """The image must actually contain what this release is named for.

    A build of the wrong environment (readpico_nosource, or a checkout without the private
    src/jjwxc) succeeds and boots -- it just has no JJWXC app and no PDF engine. Nothing in
    the version, size or SHA checks would notice, so the bundle step reads the bytes.
    """

    def test_both_markers_present_is_accepted(self):
        blob = b"".join(bundle.REQUIRED_IMAGE_MARKERS)
        bundle.check_release_contents(blob)

    def test_missing_jjwxc_is_refused(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit):
            bundle.check_release_contents(b"not a CPYOS PDF engine image")
        self.assertIn("VIP chain ok:", stderr.getvalue())

    def test_missing_pdf_loader_is_refused(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit):
            bundle.check_release_contents(b"VIP chain ok:")
        self.assertIn("PDF engine image", stderr.getvalue())

    def test_markers_exist_in_a_real_image(self):
        """Guard against a check that can never pass because a string was reworded."""
        elf = ROOT / ".pio/build/readpico_pdf_jjwxc/firmware.bin"
        if not elf.is_file():
            self.skipTest("no local build; the marker strings are unverified here")
        blob = elf.read_bytes()
        for marker in bundle.REQUIRED_IMAGE_MARKERS:
            self.assertIn(marker, blob, f"{marker!r} is not in the image anyone built today")


if __name__ == "__main__":
    unittest.main()
