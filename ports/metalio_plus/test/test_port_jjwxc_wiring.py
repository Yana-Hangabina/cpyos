#!/usr/bin/env python3
"""The private JJWXC component must stay wired for local dev and out of git."""

import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
CMAKE = ROOT / "ports" / "metalio_plus" / "components" / "cpyos_app" / "CMakeLists.txt"
README = ROOT / "ports" / "metalio_plus" / "README.md"
SHARED_MAIN = ROOT / "src" / "main.cpp"
SHELL = ROOT / "ports" / "metalio_plus" / "main" / "shell_demo.cpp"
UI_CMAKE = ROOT / "ports" / "metalio_plus" / "components" / "cpyos_ui" / "CMakeLists.txt"
HAL_STORAGE = ROOT / "ports" / "metalio_plus" / "components" / "cpyos_ui" / "HalStorage.cpp"
READPICO_SDCARD = ROOT / "freeink-sdk" / "libs" / "hardware" / "SDCardManager" / "include" / "SDCardManager.h"


class JjwxcWiringTest(unittest.TestCase):
    def setUp(self):
        self.cmake = CMAKE.read_text(encoding="utf-8")

    def test_opt_in_is_guarded_and_fails_loudly(self):
        self.assertIn("if(DEFINED ENV{CPYOS_PLUS_JJWXC})", self.cmake)
        self.assertIn("FATAL_ERROR", self.cmake)
        self.assertIn("CPYOS_JJWXC_DIR}", self.cmake)
        self.assertIn("app/*.cpp", self.cmake)
        self.assertIn("protocol/src/*.cpp", self.cmake)
        self.assertIn("CROSSPOINT_BOOKSOURCE_JJWXC=1", self.cmake)
        self.assertIn("IS_DIRECTORY", self.cmake)

    def test_default_build_does_not_require_the_private_tree(self):
        # The guarded block must come after the early return and must not be an
        # unconditional glob (a missing tree is only fatal when opted in).
        head = self.cmake.split("set(CPYOS_JJWXC_DIR", 1)[0]
        self.assertIn("if(NOT DEFINED ENV{CPYOS_ACTIVITY_PROBE})", head)
        self.assertNotIn("CPYOS_PLUS_JJWXC)", head.split("idf_component_register(", 1)[0])

    def test_private_tree_is_gitignored(self):
        check = subprocess.run(
            ["git", "-C", str(ROOT), "check-ignore", "-q", "src/jjwxc/app/JjwxcActivity.cpp"],
            capture_output=True, text=True, check=False)
        self.assertEqual(check.returncode, 0, "src/jjwxc must stay gitignored")

    def test_readme_documents_local_auto_enable(self):
        text = README.read_text(encoding="utf-8")
        self.assertIn("auto-enabled", text)
        self.assertIn("CPYOS_PLUS_JJWXC=0", text)
        self.assertIn("6,462,992", text)


class BookSourceLifecycleTest(unittest.TestCase):
    """src/main.cpp is excluded from this build, so the port must replay its hooks.

    The background cache queue, its badge and its yield rules are driven entirely
    from three calls in the shared main loop. A port that links the private
    component but never calls them gets a JJWXC tile that opens, an app whose
    "cache whole book" answers "已加入队列" and a queue page that stays empty --
    every part of that chain builds and tests green off-device.
    """

    def setUp(self):
        self.main = SHARED_MAIN.read_text(encoding="utf-8")
        self.shell = SHELL.read_text(encoding="utf-8")

    def test_port_still_owns_its_main_loop(self):
        # If this ever fails, src/main.cpp got compiled into cpyos_app and the
        # parity requirement below becomes moot (delete this test, not the calls).
        cmake = CMAKE.read_text(encoding="utf-8")
        self.assertIn(r'list(FILTER APP_SRCS EXCLUDE REGEX "/main\\.cpp$")', cmake)

    def test_shell_drives_every_hook_the_shared_loop_drives(self):
        hooks = set(re.findall(r"booksource::(\w+)\(", self.main))
        self.assertTrue(hooks, "src/main.cpp drives no booksource hook at all")
        for hook in sorted(hooks):
            self.assertIn(
                f"booksource::{hook}(",
                self.shell,
                f"src/main.cpp calls booksource::{hook}() but the Plus shell does not; "
                "the private component's service is then never started/polled here",
            )

    def test_registry_resolves_the_private_source_in_every_component(self):
        # Three components compile against the registry; only one of them missing
        # the define is enough to make active() return nullptr and the tile dead.
        self.assertIn("CROSSPOINT_BOOKSOURCE_JJWXC=1", UI_CMAKE.read_text(encoding="utf-8"))
        self.assertIn("CROSSPOINT_BOOKSOURCE_JJWXC=1", CMAKE.read_text(encoding="utf-8"))
        main_cmake = (ROOT / "ports" / "metalio_plus" / "main" / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("CROSSPOINT_BOOKSOURCE_JJWXC=1", main_cmake)


class ReplaceFileContractTest(unittest.TestCase):
    """`replaceFile` must REPLACE on this port's FAT, like it does on Read Pico.

    esp_vfs_fat maps rename() onto FatFs f_rename, which returns FR_EXIST for an
    existing destination, so a bare rename is not a replace here. Every shared
    caller (BookKey, HttpDownloader, TxtCache, FontExtras, PluginHost, Fb2) is
    written against the Read Pico contract, which removes the old file first.
    """

    @staticmethod
    def body(text):
        match = re.search(r"bool HalStorage::replaceFile\([^)]*\)\s*\{(.*?)\n\}", text, re.S)
        assert match, "HalStorage::replaceFile is missing or no longer defined in one block"
        return match.group(1)

    def test_readpico_reference_still_removes_first(self):
        ref = READPICO_SDCARD.read_text(encoding="utf-8").split("bool replaceFile", 1)[1].split("}", 1)[0]
        self.assertIn("remove", ref, "the Read Pico contract changed; re-derive this test")
        self.assertIn("rename", ref)

    def test_plus_renames_only_after_clearing_the_target(self):
        body = self.body(HAL_STORAGE.read_text(encoding="utf-8"))
        self.assertIn("remove(", body, "replaceFile must remove an existing target: FatFs rename does not overwrite")
        self.assertIn("rename(", body)
        # Last resort for a target that cannot be unlinked: the temp file must still
        # reach its destination, otherwise a complete write is reported as failure.
        self.assertIn("openFileForWrite", body, "replaceFile lost its in-place overwrite fallback")

    def test_bookkey_still_uses_the_replace_contract(self):
        book_key = (ROOT / "lib" / "Epub" / "BookKey.cpp").read_text(encoding="utf-8")
        self.assertIn("Storage.replaceFile(tmp.c_str(), path.c_str())", book_key)


if __name__ == "__main__":
    unittest.main()