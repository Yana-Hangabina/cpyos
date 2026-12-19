#!/usr/bin/env python3
"""Audit and inventory CPYOS architecture dependency rules (D1-D3).

This module is shared by ``scripts/tests/test_dependency_direction.py`` (the
machine gate) and manual inventory runs:

    python3 scripts/architecture_audit.py --report
    python3 scripts/architecture_audit.py --write-baseline

The baseline records existing violations per file and kind.  A gate compares
the tree against it with a one-way rule: counts may shrink (migration progress)
but may never grow, and a file absent from the baseline may not introduce a
violation at all.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
BASELINE_FILE = pathlib.Path(__file__).resolve().parent / "architecture_baseline.json"

# Pure algorithm/resource-format libraries.  Extend this list only with a
# directory that has no platform include today; old platform-coupled libraries
# stay out until their migration phase moves them.
DOMAIN_CORE_DIRS = (
    "lib/AsciiText",
    "lib/AvatarGen",
    "lib/BookCache",
    "lib/Callbacks",
    "lib/Cbz",
    "lib/FsHelpers",
    "lib/HttpHeader",
    "lib/InflateReader",
    "lib/JpegHybrid",
    "lib/JsonParser",
    "lib/KOReaderSync",
    "lib/MiniBidi",
    "lib/OpdsParser",
    "lib/SloppyDigits",
    "lib/SoundFeedback",
    "lib/SystemContracts",
    "lib/Utf8",
    "lib/XmlParserUtils",
    "lib/ZipFile",
    "lib/expat",
    "lib/miniz",
    "lib/uzlib",
)

SOURCE_SUFFIXES = {".h", ".hpp", ".cpp", ".c"}
SHARED_ROOTS = ("src", "lib")
# The private JJWXC component is cloned into src/jjwxc by release CI, not carried
# in this repository, so it has no baseline entries and is not audited here.
EXCLUDED_PREFIXES = ("src/jjwxc/",)
GENERATED_PATHS = {
    "lib/I18n/I18nKeys.h",
    "lib/I18n/I18nStrings.cpp",
    "lib/I18n/I18nStrings.h",
}

# D1: domain core must stay free of platform and board includes/macros.
PLATFORM_INCLUDE = re.compile(
    r'#\s*include\s*[<"]'
    r'(Arduino\.h|WiFi\.h|esp_[^">]+\.h|freertos/[^">]+|driver/[^">]+|'
    r'soc/[^">]+|hal/[^">]+|platform/[^">]+|board[^">]*\.h)'
)
PLATFORM_CONDITIONAL = re.compile(
    r"^\s*#\s*(?:if|ifdef|ifndef|elif)\b[^\n]*\b"
    r"(ESP_PLATFORM|ARDUINO|ARDUINO_ARCH_ESP32|CONFIG_IDF_TARGET_[A-Z0-9_]+|"
    r"BOARD_[A-Z0-9_]+|PLUS|READPICO|METALIO|ESP32_S31)\b",
    re.M,
)

# D2: Activities must use System Services, never low-level platform calls.
LOW_LEVEL_PATTERNS = {
    "wifi_api": re.compile(
        r"\b(?:esp_wifi_[a-z_0-9]+|WiFi\s*\.\s*[A-Za-z_]\w*)\s*\("
    ),
    "nvs": re.compile(
        r"\b(?:nvs_(?:open|close|set|get|commit|erase|flash)[a-z_0-9]*|Preferences)\b"
    ),
    "internal_flash": re.compile(
        r"\b(?:esp_partition_[a-z_0-9]+|esp_ota_[a-z_0-9]+|esp_flash_[a-z_0-9]+)\s*\("
    ),
    "sleep": re.compile(
        r"\b(?:esp_sleep_[a-z_0-9]+|esp_light_sleep_[a-z_0-9]+|"
        r"esp_deep_sleep_[a-z_0-9]+)\s*\("
    ),
    "storage_mount": re.compile(
        r"\b(?:Storage\s*\.\s*(?:begin|end|mount|unmount)|"
        r"SdCard\s*\.\s*(?:begin|end|mount|unmount)|"
        r"(?:sd|SD)\s*\.\s*begin)\s*\("
    ),
}

# D3: board macros belong to adapters and build configuration.
BOARD_MACRO = re.compile(
    r"^\s*#\s*(?:if|ifdef|ifndef|elif)\b[^\n]*\b"
    r"(PLUS|READPICO|METALIO|ESP32_S31|CONFIG_IDF_TARGET_[A-Z0-9_]+|"
    r"BOARD_[A-Z0-9_]+)\b",
    re.M,
)
ADAPTER_PREFIXES = ("src/platform/", "lib/hal/")

NOISE = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.S
)


def strip_noise(text: str) -> str:
    """Blank comments and literals while preserving line numbers."""
    return NOISE.sub(lambda m: " " * len(m.group(0)), text)


def _source_files(root: pathlib.Path, roots):
    for sub in roots:
        base = root / sub
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            rel = path.relative_to(root).as_posix()
            if path.suffix in SOURCE_SUFFIXES and rel not in GENERATED_PATHS \
                    and not rel.startswith(EXCLUDED_PREFIXES):
                yield path


def scan_domain_core(root: pathlib.Path):
    """[(relative path, reason)] for D1 violations."""
    found = []
    for rel_dir in DOMAIN_CORE_DIRS:
        base = root / rel_dir
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.suffix not in SOURCE_SUFFIXES:
                continue
            rel = path.relative_to(root).as_posix()
            clean = strip_noise(path.read_text(encoding="utf-8", errors="ignore"))
            for match in PLATFORM_INCLUDE.finditer(clean):
                found.append(f"{rel}: platform include {match.group(1)}")
            for match in PLATFORM_CONDITIONAL.finditer(clean):
                found.append(f"{rel}: platform conditional {match.group(1)}")
    return found


def scan_activities_low_level(root: pathlib.Path):
    """{relative path: {kind: count}} for D2 violations."""
    result = {}
    base = root / "src" / "activities"
    if not base.is_dir():
        return result
    for path in sorted(base.rglob("*")):
        if path.suffix not in SOURCE_SUFFIXES:
            continue
        rel = path.relative_to(root).as_posix()
        clean = strip_noise(path.read_text(encoding="utf-8", errors="ignore"))
        per_kind = {}
        for kind, pattern in LOW_LEVEL_PATTERNS.items():
            count = len(pattern.findall(clean))
            if count:
                per_kind[kind] = count
        if per_kind:
            result[rel] = per_kind
    return result


def scan_board_macros(root: pathlib.Path):
    """{relative path: count} for D3 violations outside adapters."""
    result = {}
    for path in _source_files(root, SHARED_ROOTS):
        rel = path.relative_to(root).as_posix()
        if rel.startswith(ADAPTER_PREFIXES):
            continue
        clean = strip_noise(path.read_text(encoding="utf-8", errors="ignore"))
        count = len(BOARD_MACRO.findall(clean))
        if count:
            result[rel] = count
    return result


def summarize(root: pathlib.Path = ROOT):
    low = scan_activities_low_level(root)
    kind_totals = {kind: 0 for kind in LOW_LEVEL_PATTERNS}
    for counts in low.values():
        for kind, count in counts.items():
            kind_totals[kind] += count
    macros = scan_board_macros(root)
    return {
        "schema": 1,
        "description": "Existing D1-D3 violations. Counts may decrease, never increase; new files must be zero.",
        "D1_domain_core": {
            "dirs": list(DOMAIN_CORE_DIRS),
            "violations": scan_domain_core(root),
        },
        "D2_activities_low_level": {
            "totals": kind_totals,
            "files": {path: low[path] for path in sorted(low)},
        },
        "D3_board_macros": {
            "total": sum(macros.values()),
            "files": {path: macros[path] for path in sorted(macros)},
        },
    }


def compare_against_baseline(current, baseline):
    """List human-readable regressions (empty means pass)."""
    problems = []
    if baseline.get("schema") != 1 or current.get("schema") != 1:
        return ["baseline schema mismatch: regenerate with --write-baseline"]

    d1 = current["D1_domain_core"]["violations"]
    if d1:
        problems.extend(f"D1: {item}" for item in d1)

    def compare_map(label, current_map, baseline_map):
        for path, counts in sorted(current_map.items()):
            allowed = baseline_map.get(path)
            if allowed is None:
                problems.append(f"{label}: new violation in {path}: {counts}")
                continue
            if isinstance(counts, int):
                if counts > allowed:
                    problems.append(
                        f"{label}: {path} grew from {allowed} to {counts}"
                    )
            else:
                for kind, count in sorted(counts.items()):
                    max_allowed = allowed.get(kind, 0)
                    if count > max_allowed:
                        problems.append(
                            f"{label}: {path} {kind} grew from {max_allowed} to {count}"
                        )

    compare_map(
        "D2",
        current["D2_activities_low_level"]["files"],
        baseline.get("D2_activities_low_level", {}).get("files", {}),
    )
    compare_map(
        "D3",
        current["D3_board_macros"]["files"],
        baseline.get("D3_board_macros", {}).get("files", {}),
    )
    return problems


def format_report(data):
    d1 = data["D1_domain_core"]
    d2 = data["D2_activities_low_level"]
    d3 = data["D3_board_macros"]
    lines = [
        "D1 domain-core dirs: %d, violations: %d" % (len(d1["dirs"]), len(d1["violations"])),
        "D2 activity low-level totals: %s" % ", ".join(
            f"{kind}={count}" for kind, count in sorted(d2["totals"].items())
        ),
        "D2 files: %d" % len(d2["files"]),
        "D3 board-macro conditionals: %d in %d files" % (d3["total"], len(d3["files"])),
    ]
    for item in d1["violations"]:
        lines.append("  D1 " + item)
    return "\n".join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--write-baseline", action="store_true")
    parser.add_argument("--report", action="store_true")
    args = parser.parse_args(argv)
    data = summarize(ROOT)
    if args.write_baseline:
        BASELINE_FILE.write_text(
            json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
        )
        print(f"wrote {BASELINE_FILE}")
    if args.report or not args.write_baseline:
        print(format_report(data))
    return 0


if __name__ == "__main__":
    sys.exit(main())
