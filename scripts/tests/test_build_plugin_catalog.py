"""build_plugin_catalog.py must refuse artifacts the device loader cannot load.

The builder is the moment an ELF becomes a publishable catalog row. A digest
over a broken package is still a broken package, so the static loader checks
that verify_plugin_catalog.py applies must run here too, before the TSV exists.
"""
from __future__ import annotations

import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from build_plugin_catalog import main  # noqa: E402
from test_plugin_catalog_verify import build_elf  # noqa: E402

BASE_URL = "https://example.invalid/plugin-catalog"


class BuildPluginCatalogGate(unittest.TestCase):
    def run_builder(self, out: pathlib.Path, elf: pathlib.Path, arch: str = "riscv32"):
        spec = f"demo:Demo:1.0.0:{arch}:{elf}"
        with contextlib.redirect_stdout(io.StringIO()):
            return main(["--out", str(out), "--base-url", BASE_URL, "--artifact", spec])

    def test_loadable_artifact_writes_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            elf = pathlib.Path(tmp) / "demo-riscv32.elf"
            elf.write_bytes(build_elf())
            out = pathlib.Path(tmp) / "manifest-v1.txt"
            self.assertEqual(self.run_builder(out, elf), 0)
            lines = out.read_text(encoding="utf-8").splitlines()
            self.assertEqual(lines[0], "PEXT1")
            self.assertEqual(len(lines), 2)
            self.assertEqual(lines[1].split("\t")[7], f"{BASE_URL}/demo-riscv32.elf")

    def test_unloadable_artifact_writes_nothing(self):
        with tempfile.TemporaryDirectory() as tmp:
            elf = pathlib.Path(tmp) / "demo-riscv32.elf"
            elf.write_bytes(build_elf(entry=0x9000))
            out = pathlib.Path(tmp) / "manifest-v1.txt"
            with self.assertRaises(SystemExit) as raised:
                self.run_builder(out, elf)
            self.assertIn("not loadable", str(raised.exception))
            self.assertFalse(out.exists())

    def test_wrong_architecture_artifact_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            elf = pathlib.Path(tmp) / "demo-riscv32.elf"
            elf.write_bytes(build_elf(machine=94))  # Xtensa bytes declared as riscv32
            out = pathlib.Path(tmp) / "manifest-v1.txt"
            with self.assertRaises(SystemExit) as raised:
                self.run_builder(out, elf)
            self.assertIn("e_machine 94", str(raised.exception))
            self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
