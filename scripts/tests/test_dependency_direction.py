#!/usr/bin/env python3
"""Machine gate for architecture dependency direction (D1-D3).

The target architecture separates Domain Core, System Services, Activities and
platform adapters.  This gate makes the direction a machine check before any
code is moved:

  D1  Domain Core (lib/SystemContracts and pure algorithm libraries) never
      includes Arduino / ESP-IDF / FreeRTOS / board headers.
  D2  Activities never call low-level Wi-Fi / NVS / partition / OTA / sleep
      APIs directly; they go through System Services.
  D3  Board macros in ``#if`` belong to adapter/build layers only.

Existing violations were inventoried in Stage 0.  ``scripts/architecture_baseline.json``
records them per file and kind; counts may shrink as migration lands but a file
may never grow past its baseline, and a new file must be clean.

Run: python3 -m unittest scripts.tests.test_dependency_direction -v
"""
from __future__ import annotations

import json
import os
import pathlib
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts import architecture_audit as audit

ROOT = pathlib.Path(os.environ.get("CPYOS_GUARD_ROOT") or REPO_ROOT).resolve()
BASELINE = json.loads(
    (REPO_ROOT / "scripts" / "architecture_baseline.json").read_text(encoding="utf-8")
)


def _write(root: pathlib.Path, rel: str, text: str):
    target = root / rel
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(text, encoding="utf-8")


class DependencyDirectionGateTest(unittest.TestCase):
    def test_tree_has_no_new_or_grown_violations(self):
        current = audit.summarize(ROOT)
        problems = audit.compare_against_baseline(current, BASELINE)
        self.assertEqual([], problems, "\n".join(problems))

    def test_scan_is_not_vacuous(self):
        current = audit.summarize(ROOT)
        self.assertGreaterEqual(
            current["D2_activities_low_level"]["totals"]["wifi_api"], 80,
            "the Wi-Fi API pattern stopped matching the real tree",
        )
        self.assertGreaterEqual(
            current["D3_board_macros"]["total"], 150,
            "the board-macro pattern stopped matching the real tree",
        )
        self.assertGreaterEqual(
            len(current["D1_domain_core"]["dirs"]), 15,
            "the domain-core directory list shrank unexpectedly",
        )

    def test_each_rule_catches_an_injected_violation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            _write(root, "lib/SystemContracts/contract.h",
                   "struct Result { int code; };\n")
            _write(root, "lib/hal/HalThing.h",
                   "#ifdef READPICO\n#include <Arduino.h>\n#endif\n")
            _write(root, "src/activities/Good.cpp",
                   "void f() { NetworkStartup::setMode(); }\n")
            clean = audit.summarize(root)
            self.assertEqual([], audit.compare_against_baseline(clean, {
                "schema": 1,
                "D1_domain_core": {"violations": []},
                "D2_activities_low_level": {"files": {}},
                "D3_board_macros": {"files": {}},
            }))

            _write(root, "lib/SystemContracts/bad.h",
                   "#include <Arduino.h>\nvoid g();\n")
            d1 = audit.summarize(root)
            self.assertTrue(
                any("lib/SystemContracts/bad.h" in item for item in
                    audit.compare_against_baseline(d1, BASELINE)),
                "a platform include in Domain Core was not reported",
            )

        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            _write(root, "src/activities/Bad.cpp",
                   "void f() { WiFi.begin(\"x\", \"y\"); nvs_commit(h); }\n")
            _write(root, "src/activities/BadMacro.cpp",
                   "#ifdef READPICO\nvoid g() {}\n#endif\n")
            data = audit.summarize(root)
            self.assertEqual(
                {"wifi_api": 1, "nvs": 1},
                data["D2_activities_low_level"]["files"]["src/activities/Bad.cpp"],
            )
            self.assertEqual(1, data["D3_board_macros"]["files"]["src/activities/BadMacro.cpp"])
            problems = audit.compare_against_baseline(data, {
                "schema": 1,
                "D1_domain_core": {"violations": []},
                "D2_activities_low_level": {"files": {}},
                "D3_board_macros": {"files": {}},
            })
            self.assertTrue(any("D2" in p and "Bad.cpp" in p for p in problems))
            self.assertTrue(any("D3" in p and "BadMacro.cpp" in p for p in problems))

    def test_baseline_only_allows_decrease(self):
        baseline = {
            "schema": 1,
            "D1_domain_core": {"violations": []},
            "D2_activities_low_level": {
                "files": {"src/activities/A.cpp": {"wifi_api": 2}}
            },
            "D3_board_macros": {"files": {"src/activities/A.cpp": 3}},
        }
        shrunk = {
            "schema": 1,
            "D1_domain_core": {"violations": []},
            "D2_activities_low_level": {
                "files": {"src/activities/A.cpp": {"wifi_api": 1}}
            },
            "D3_board_macros": {"files": {"src/activities/A.cpp": 1}},
        }
        self.assertEqual([], audit.compare_against_baseline(shrunk, baseline))

        grown = {
            "schema": 1,
            "D1_domain_core": {"violations": []},
            "D2_activities_low_level": {
                "files": {"src/activities/A.cpp": {"wifi_api": 3}}
            },
            "D3_board_macros": {"files": {"src/activities/A.cpp": 4}},
        }
        problems = audit.compare_against_baseline(grown, baseline)
        self.assertEqual(2, len(problems), problems)

    def test_comments_and_strings_do_not_count(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            _write(root, "src/activities/Doc.cpp",
                   "// WiFi.begin() is documented here\n"
                   "const char* s = \"nvs_commit(x)\";\n")
            data = audit.summarize(root)
            self.assertEqual({}, data["D2_activities_low_level"]["files"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
