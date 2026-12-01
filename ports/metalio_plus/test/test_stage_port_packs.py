"""Host regressions for ports/metalio_plus/scripts/stage_port_packs.py.

The bench flasher must use the same language pack the release does: the one the
port build generated with `--builtin-langs en,zh_cn`. A pack built from the
repository's all-language header is rejected by the firmware at boot, so every
non-Chinese language falls back to English while the flash itself looks fine.

These tests pin the three states of the staging step (no port pack / escape
hatch / port pack present) and, for the last one, that the manifest the
installer reads points at the staged file -- using the real manifest renderer
and the real installer parser, not a third copy of their format.
"""
from __future__ import annotations

import hashlib
import importlib.util
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
PORT_DIR = HERE.parent
REPO = PORT_DIR.parents[1]
SCRIPTS = PORT_DIR / "scripts"
INSTALLER = SCRIPTS / "flash_plus_data.py"
PARTITIONS_CSV = "ports/metalio_plus/partitions_plus_ota.csv"


def load(path: Path, name: str):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


stage = load(SCRIPTS / "stage_port_packs.py", "stage_port_packs")
flash = load(SCRIPTS / "flash_metalio_plus.py", "flash_metalio_plus")

if str(REPO / "scripts") not in sys.path:
    sys.path.insert(0, str(REPO / "scripts"))
import generate_data_manifest as manifest_gen  # noqa: E402


class StagePortPacksTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        # A populated repository pack: this is what a silent fallback would use.
        self.repo_build = self.root / "repo" / "build"
        self.repo_build.mkdir(parents=True)
        self.repo_pack = self.repo_build / "i18n_pack.dat"
        self.repo_pack.write_bytes(b"REPO-ALL-LANGUAGE" * 8)
        self.port_build = self.root / "port" / "build_shell"
        self.port_build.mkdir(parents=True)
        self.port_pack = self.port_build / "i18n_pack.dat"

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def test_default_refuses_when_no_port_pack_exists(self) -> None:
        """No port build => hard error, and the repository pack is left alone."""
        with self.assertRaises(SystemExit) as ctx:
            stage.stage(self.port_build, self.repo_build)
        message = str(ctx.exception)
        self.assertIn("no port-built language pack", message)
        self.assertIn(str(self.port_pack), message)
        self.assertIn("--allow-repo-packs", message)
        self.assertEqual(self.repo_pack.read_bytes(), b"REPO-ALL-LANGUAGE" * 8,
                         "the refusing path must not touch (or trust) the repository pack")
        self.assertFalse(self.port_pack.exists())

    def test_escape_hatch_is_required_to_use_the_repo_pack(self) -> None:
        """--allow-repo-packs returns the repo pack and warns; it never copies."""
        used = stage.stage(self.port_build, self.repo_build, allow_repo_packs=True)
        self.assertEqual(used, self.repo_pack)
        result = subprocess.run(
            [sys.executable, str(SCRIPTS / "stage_port_packs.py"),
             "--build-dir", str(self.port_build), "--repo-build", str(self.repo_build),
             "--allow-repo-packs"],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("warning: --allow-repo-packs", result.stderr)
        self.assertIn("fall back to English", result.stderr)

    def test_cli_refuses_without_the_escape_hatch(self) -> None:
        result = subprocess.run(
            [sys.executable, str(SCRIPTS / "stage_port_packs.py"),
             "--build-dir", str(self.port_build), "--repo-build", str(self.repo_build),
             "--dry-run"],
            capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no port-built language pack", result.stderr)

    def test_manifest_rows_point_at_the_staged_pack(self) -> None:
        """With a port pack present, the installer's manifest names that file."""
        self.port_pack.write_bytes(b"PORT-PACK-en-zh-builtin" * 4)
        staged = stage.stage(self.port_build, self.repo_build)
        self.assertEqual(staged, self.repo_pack)
        self.assertEqual(staged.read_bytes(), self.port_pack.read_bytes(),
                         "the staged pack must be the port build's own bytes")

        base, size = manifest_gen.read_spiffs_partition(str(REPO), PARTITIONS_CSV)
        offset = manifest_gen.read_cpp_constant(
            str(REPO / manifest_gen.I18N_PACK_HEADER), "I18N_PACK_PARTITION_OFFSET")
        self.assertEqual(offset, flash.pack_offset("i18n", 0),
                         "manifest generator and flash planner read different i18n constants")
        data = staged.read_bytes()
        rows = [{
            "name": "i18n",
            "offset": offset,
            "address": base + offset,
            "size": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
            "path": "build/i18n_pack.dat",
        }]
        manifest = self.root / "repo" / "data_manifest_plus.txt"
        manifest.write_text(manifest_gen.render(base, size, rows), encoding="utf-8")

        result = subprocess.run(
            [sys.executable, str(INSTALLER), "--manifest", str(manifest), "--dry-run"],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(str(staged), result.stdout,
                      "the manifest row must resolve to the staged (port-built) pack")
        self.assertIn("i18n@0x%06x" % (base + offset), result.stdout)

    def test_flash_dev_uses_the_stager(self) -> None:
        """The bench entry point must not regenerate the manifest from build/ alone."""
        text = (SCRIPTS / "flash_dev.sh").read_text(encoding="utf-8")
        self.assertIn("stage_port_packs.py", text)
        self.assertIn("--allow-repo-packs", text,
                      "the script must forward the escape hatch instead of inventing a "
                      "different one")
        stage_at = text.index("stage_port_packs.py")
        manifest_at = text.index("generate_data_manifest.py")
        self.assertLess(stage_at, manifest_at,
                        "the pack has to be staged before the manifest is regenerated")
        self.assertIn("--i18n", text,
                      "flash_dev.sh must write the staged pack; the planner's default is "
                      "ports/metalio_plus/build/i18n_pack.dat, which an older -B build tree "
                      "can leave behind")


if __name__ == "__main__":
    unittest.main()