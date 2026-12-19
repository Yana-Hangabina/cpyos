#!/usr/bin/env python3
"""Host contract gate for the privileged SystemExecutor (R1.2)."""
from __future__ import annotations

import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CONTRACTS = ROOT / "lib" / "SystemContracts"
SOURCE = ROOT / "src" / "system" / "SystemExecutor.cpp"
HEADER = ROOT / "src" / "system" / "SystemExecutor.h"
TEST = ROOT / "test" / "system_executor" / "SystemExecutorTest.cpp"


def compile_and_run(root: pathlib.Path, out: pathlib.Path):
    cmd = [
        "g++", "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-DSYSTEM_EXECUTOR_HOST",
        "-I", str(root / "lib" / "SystemContracts"),
        "-I", str(root / "src" / "system"),
        "-pthread", "-o", str(out),
        str(TEST), str(root / "src" / "system" / "SystemExecutor.cpp"),
    ]
    build = subprocess.run(cmd, capture_output=True, text=True)
    if build.returncode != 0:
        return build.returncode, build.stdout + build.stderr
    run = subprocess.run([str(out)], capture_output=True, text=True, timeout=30)
    return run.returncode, run.stdout + run.stderr


class SystemExecutorTest(unittest.TestCase):
    def test_executor_contract_passes(self):
        with tempfile.TemporaryDirectory(prefix="cpyos_sys_exec_") as tmp:
            code, output = compile_and_run(ROOT, pathlib.Path(tmp) / "executor")
            self.assertEqual(0, code, output)

    def test_unstarted_executor_does_not_run_work_inline(self):
        with tempfile.TemporaryDirectory(prefix="cpyos_sys_exec_mut_") as tmp:
            root = pathlib.Path(tmp) / "tree"
            shutil.copytree(CONTRACTS, root / "lib" / "SystemContracts")
            shutil.copytree(ROOT / "src" / "system", root / "src" / "system")
            shutil.copytree(ROOT / "test" / "system_executor", root / "test" / "system_executor")
            source = root / "src" / "system" / "SystemExecutor.cpp"
            text = source.read_text(encoding="utf-8")
            needle = '  if (!running()) {\n    return contracts::Result::failed(contracts::Status::Busy, "system executor not started");\n  }'
            replacement = '  if (!running()) {\n    work(context);\n    return contracts::Result::success();\n  }'
            self.assertEqual(1, text.count(needle), "mutation anchor missing")
            source.write_text(text.replace(needle, replacement), encoding="utf-8")
            code, output = compile_and_run(root, pathlib.Path(tmp) / "mutant")
            self.assertNotEqual(0, code, f"mutation was not detected:\n{output}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
