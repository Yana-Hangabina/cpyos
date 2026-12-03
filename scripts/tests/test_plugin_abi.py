"""Pin the plugin ABI's append-only contract and converter manifests.

The native plugin ABI is intentionally frozen at api_version 1: every existing
game package does `api_version != CPYOS_PLUGIN_API_VERSION` and would refuse to
start if the constant moved. New services must be appended and guarded by
`struct_size`; this test fails if someone reorders or bumps them.
"""
from pathlib import Path
import json
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / "src/plugins/cpyos_plugin_api.h"
MANIFEST_DIR = ROOT / "plugins/native/kindle/manifest"


class PluginAbiTest(unittest.TestCase):
    def test_header_is_append_only(self):
        text = HEADER.read_text()
        self.assertIn("#define CPYOS_PLUGIN_API_VERSION 1u", text)

        # The v1 table ends at text(); every conversion service must follow it.
        order = [
            "int32_t (*data_write)",
            "const char* (*text)",
            "uint32_t (*capabilities)",
            "const char* (*source_name)",
            "uint64_t (*source_size)",
            "int32_t (*source_read)",
            "const char* (*output_name)",
            "int32_t (*output_write)",
            "int32_t (*output_finish)",
        ]
        positions = [text.index(marker) for marker in order]
        self.assertEqual(positions, sorted(positions), "conversion services must stay appended")

        with tempfile.TemporaryDirectory(prefix="plugin-abi-") as tmp:
            src = Path(tmp) / "abi.c"
            src.write_text(
                r'''
#include <assert.h>
#include <stddef.h>
#include "cpyos_plugin_api.h"

int main(void) {
  assert(CPYOS_PLUGIN_API_VERSION == 1u);
  assert(offsetof(CpyosPluginApi, capabilities) > offsetof(CpyosPluginApi, text));
  assert(offsetof(CpyosPluginApi, source_read) > offsetof(CpyosPluginApi, source_name));
  assert(offsetof(CpyosPluginApi, output_finish) > offsetof(CpyosPluginApi, output_write));
  CpyosPluginApi api = {0};
  api.struct_size = (uint32_t)(offsetof(CpyosPluginApi, capabilities));
  assert(!CPYOS_HAS_FIELD(&api, capabilities));
  api.struct_size = sizeof(CpyosPluginApi);
  assert(CPYOS_HAS_FIELD(&api, capabilities));
  return 0;
}
'''
            )
            for compiler, std in (("cc", "-std=c11"), ("c++", "-std=c++20")):
                exe = Path(tmp) / ("abi-" + compiler.replace("+", "p"))
                subprocess.run([compiler, std, "-I", str(HEADER.parent), str(src), "-o", str(exe)], check=True)
                subprocess.run([str(exe)], check=True)

    def test_converter_manifests(self):
        files = sorted(MANIFEST_DIR.glob("*.json"))
        self.assertEqual(len(files), 6, files)
        seen = set()
        for path in files:
            data = json.loads(path.read_text())
            pid, arch = path.stem.split("-", 1)
            self.assertEqual(data["id"], pid)
            self.assertEqual(data["arch"], arch)
            self.assertEqual(data["api"], 2)
            self.assertEqual(data["kind"], "converter")
            self.assertEqual(data["output"], "epub")
            self.assertEqual(set(data["requires"]), {"convert.source", "convert.output"})
            self.assertTrue(1 <= len(data["input_extensions"]) <= 8)
            for ext in data["input_extensions"]:
                self.assertTrue(ext.startswith("."))
                self.assertTrue(ext[1:].islower())
                self.assertTrue(ext[1:].isalnum())
                self.assertNotIn(ext, {".epub", ".pdf", ".txt", ".md", ".xtc", ".xtch", ".cbz"})
            key = (pid, arch)
            self.assertNotIn(key, seen)
            seen.add(key)
        self.assertEqual(seen, {("mobi", "xtensa"), ("mobi", "riscv32"), ("azw3", "xtensa"), ("azw3", "riscv32"), ("fb2", "xtensa"), ("fb2", "riscv32")})


if __name__ == "__main__":
    unittest.main()