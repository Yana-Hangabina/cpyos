#!/usr/bin/env python3
"""Host contract gate for lib/SystemContracts (R1.1).

Compiles the pure host test with ASan/UBSan, then proves the assertions have
teeth by mutating temporary copies of the headers (order, rollback, nesting,
generation isolation, late-bound cancellation).  Mutations never touch the tree.

Run: python3 -m unittest scripts.tests.test_system_contracts -v
"""
from __future__ import annotations

import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
HEADERS = ROOT / "lib" / "SystemContracts"
TEST = ROOT / "test" / "system_contracts" / "SystemContractsTest.cpp"

MUTATIONS = (
    (
        "release order reversed",
        "RadioSession.h",
        "for (int index = kResourceCount - 1; index >= 0; --index)",
        "for (int index = 0; index < kResourceCount; ++index)",
    ),
    (
        "partial failure does not roll back",
        "RadioSession.h",
        "      if (!result.ok()) {\n        releaseAcquired();\n        lastError_ = result;",
        "      if (!result.ok()) {\n        lastError_ = result;",
    ),
    (
        "nested begin reacquires resources",
        "RadioSession.h",
        "    if (depth_ > 0) {\n      ++depth_;",
        "    if (depth_ < 0) {\n      ++depth_;",
    ),
    (
        "stale generation is accepted",
        "RadioSession.h",
        "    if (generation == 0 || generation != current_) return false;",
        "    if (generation == 0) return false;",
    ),
    (
        "late bind ignores existing cancel",
        "RadioSession.h",
        "    if (callback_ && cancelled_.load(std::memory_order_acquire)) callback_(context_);",
        "    if (false) callback_(context_);",
    ),
    (
        "degraded collapses into success",
        "SystemResult.h",
        "  constexpr bool degraded() const { return status == Status::Degraded; }",
        "  constexpr bool degraded() const { return status == Status::Success; }",
    ),
)


def compile_and_run(include_dir: pathlib.Path, out: pathlib.Path):
    cmd = [
        "g++", "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-I", str(include_dir),
        "-o", str(out), str(TEST),
    ]
    build = subprocess.run(cmd, capture_output=True, text=True)
    if build.returncode != 0:
        return build.returncode, build.stdout + build.stderr
    run = subprocess.run([str(out)], capture_output=True, text=True)
    return run.returncode, run.stdout + run.stderr


class SystemContractsTest(unittest.TestCase):
    def test_contract_suite_passes(self):
        with tempfile.TemporaryDirectory(prefix="cpyos_system_contracts_") as tmp:
            include_dir = pathlib.Path(tmp) / "include"
            shutil.copytree(HEADERS, include_dir / "SystemContracts")
            code, output = compile_and_run(include_dir, pathlib.Path(tmp) / "contract_test")
            self.assertEqual(0, code, output)

    def test_mutations_turn_the_suite_red(self):
        for name, header, needle, replacement in MUTATIONS:
            with self.subTest(name=name), tempfile.TemporaryDirectory(
                    prefix="cpyos_system_contracts_mut_") as tmp:
                include_dir = pathlib.Path(tmp) / "include"
                shutil.copytree(HEADERS, include_dir / "SystemContracts")
                target = include_dir / "SystemContracts" / header
                text = target.read_text(encoding="utf-8")
                self.assertEqual(1, text.count(needle),
                                 f"mutation anchor is missing or ambiguous: {name}")
                target.write_text(text.replace(needle, replacement), encoding="utf-8")
                code, output = compile_and_run(include_dir, pathlib.Path(tmp) / "mutant")
                self.assertNotEqual(0, code, f"mutation was not detected: {name}\n{output}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
