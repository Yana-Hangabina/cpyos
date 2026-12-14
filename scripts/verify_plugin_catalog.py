#!/usr/bin/env python3
"""Verify the native-plugin catalog and the ELF packages it names.

    python3 scripts/verify_plugin_catalog.py
    python3 scripts/verify_plugin_catalog.py --remote
    python3 scripts/verify_plugin_catalog.py --remote \
        --require-ids 2048,sokoban,gomoku,minesweeper,sudoku,chinese-chess

The device trusts the catalog only after it parses this exact shape (PEXT1,
nine fields for an app, thirteen for a converter, `api` 1 or 2) and re-checks
each downloaded package's size and SHA-256. This script checks the same
contract before publication:

  * every row has nine fields (`api=1`, app) or thirteen (`api=2`,
    `kind=converter`, extensions/output/requires), a safe plugin id, one of
    the two architectures this firmware runs, and a 64-hex SHA-256;
  * each id appears once per architecture, and every id has both `xtensa` and
    `riscv32` packages (the same six games ship for Read Pico and the Plus);
  * each local asset exists under `--assets-dir`, has the manifest's size and
    digest, and is a 32-bit little-endian ELF for the row's architecture;
  * with `--remote`, every URL is fetched and must return the same bytes, so a
    stale Pages URL or a missing release asset fails here instead of on a
    device that silently keeps its old package.

It deliberately does not execute the plugin or inspect undefined symbols: the
loader and the per-architecture build scripts own those checks.
"""
from __future__ import annotations

import argparse
import hashlib
import pathlib
import re
import struct
import sys
import urllib.error
import urllib.request

DEFAULT_MANIFEST = pathlib.Path("site/plugins/manifest-v1.txt")
DEFAULT_ASSETS_DIR = pathlib.Path("site/plugins")
DEFAULT_URL_PREFIX = "https://github.com/Yana-Hangabina/cpyos/releases/download/plugin-catalog/"
ARCH_MACHINE = {"riscv32": 243, "xtensa": 94}  # EM_RISCV / EM_XTENSA
ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,32}$")
SHA_RE = re.compile(r"^[0-9a-f]{64}$")
# The firmware parses this manifest before downloading anything and rejects the
# whole catalog past kMaxCatalogEntries. The 18-row catalog outgrew a 16-row cap
# unnoticed: every fetch answered "catalog has too many entries" while this gate
# stayed green. Read the device constant here so growing the catalog past it is
# a release-gate error, not a field failure.
DEVICE_CATALOG_HEADER = pathlib.Path(__file__).resolve().parents[1] / "src/plugins/PluginCatalog.h"
DEVICE_CAP_RE = re.compile(r"kMaxCatalogEntries\s*=\s*(\d+)")


def fail(errors: list[str], message: str) -> None:
    errors.append(message)


def check_device_budget(rows: list[dict[str, str]], errors: list[str]) -> None:
    try:
        header = DEVICE_CATALOG_HEADER.read_text(encoding="utf-8")
    except OSError:
        fail(errors, f"missing device catalog header {DEVICE_CATALOG_HEADER}")
        return
    match = DEVICE_CAP_RE.search(header)
    if match is None:
        fail(errors, f"{DEVICE_CATALOG_HEADER}: kMaxCatalogEntries not found")
        return
    cap = int(match.group(1))
    if len(rows) > cap:
        fail(errors, f"catalog has {len(rows)} rows but the device accepts at most {cap} "
                     f"(kMaxCatalogEntries); the firmware rejects the whole catalog")


def parse_manifest(text: str, errors: list[str]) -> list[dict[str, str]]:
    lines = text.splitlines()
    if not lines or lines[0] != "PEXT1":
        fail(errors, "header is not PEXT1")
        return []
    rows: list[dict[str, str]] = []
    for lineno, line in enumerate(lines[1:], start=2):
        if not line:
            continue
        fields = line.split("\t")
        if len(fields) not in (9, 13):
            fail(errors, f"line {lineno}: {len(fields)} fields, expected 9 or 13")
            continue
        names = ("id", "name", "version", "api", "arch", "size", "sha256", "url", "description")
        if len(fields) == 13:
            names += ("kind", "extensions", "output", "requires")
        row = dict(zip(names, fields))
        if not ID_RE.match(row["id"]):
            fail(errors, f"line {lineno}: unsafe id {row['id']!r}")
        if not row["name"] or not row["version"]:
            fail(errors, f"line {lineno}: empty name or version")
        if row["api"] not in ("1", "2"):
            fail(errors, f"line {lineno}: api {row['api']!r}, expected 1 or 2")
        if (row["api"] == "1") != (len(fields) == 9):
            fail(errors, f"line {lineno}: api {row['api']} does not match its field count")
        if len(fields) == 13:
            if row["kind"] != "converter":
                fail(errors, f"line {lineno}: kind {row['kind']!r}, expected converter")
            if row["output"] != "epub":
                fail(errors, f"line {lineno}: output {row['output']!r}, expected epub")
            if not row["extensions"] or not all(e.startswith(".") for e in row["extensions"].split(",")):
                fail(errors, f"line {lineno}: bad extensions {row['extensions']!r}")
            if not row["requires"]:
                fail(errors, f"line {lineno}: empty requires")
        if row["arch"] not in ARCH_MACHINE:
            fail(errors, f"line {lineno}: unsupported arch {row['arch']!r}")
        if not row["size"].isdigit() or int(row["size"]) <= 0:
            fail(errors, f"line {lineno}: bad size {row['size']!r}")
        if not SHA_RE.match(row["sha256"]):
            fail(errors, f"line {lineno}: bad sha256 {row['sha256']!r}")
        if not row["url"].startswith("https://"):
            fail(errors, f"line {lineno}: URL is not https")
        rows.append(row)
    if not rows:
        fail(errors, "manifest has no entries")
    return rows


def check_layout(rows: list[dict[str, str]], errors: list[str]) -> None:
    seen: set[tuple[str, str]] = set()
    arches: dict[str, set[str]] = {}
    for row in rows:
        key = (row["id"], row["arch"])
        if key in seen:
            fail(errors, f"duplicate {row['id']} for {row['arch']}")
        seen.add(key)
        arches.setdefault(row["id"], set()).add(row["arch"])
    for pid, present in sorted(arches.items()):
        missing = set(ARCH_MACHINE) - present
        if missing:
            fail(errors, f"{pid}: missing {', '.join(sorted(missing))}")


def check_elf(path: pathlib.Path, arch: str, errors: list[str]) -> None:
    data = path.read_bytes()
    if len(data) < 20 or data[:4] != b"\x7fELF":
        fail(errors, f"{path}: not an ELF file")
        return
    if data[4] != 1:
        fail(errors, f"{path}: not ELF32")
    if data[5] != 1:
        fail(errors, f"{path}: not little-endian")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_type not in (2, 3):
        fail(errors, f"{path}: ELF type {e_type}, expected executable/shared")
    if e_machine != ARCH_MACHINE[arch]:
        fail(errors, f"{path}: e_machine {e_machine}, expected {ARCH_MACHINE[arch]} ({arch})")


def check_local(rows: list[dict[str, str]], assets_dir: pathlib.Path, errors: list[str]) -> None:
    for row in rows:
        name = f"{row['id']}-{row['arch']}.elf"
        path = assets_dir / name
        expected_url_suffix = "/" + name
        if not row["url"].endswith(expected_url_suffix):
            fail(errors, f"{row['id']}/{row['arch']}: URL does not end with {expected_url_suffix}")
        if not path.is_file():
            fail(errors, f"missing asset {path}")
            continue
        data = path.read_bytes()
        if len(data) != int(row["size"]):
            fail(errors, f"{path}: size {len(data)}, manifest {row['size']}")
        digest = hashlib.sha256(data).hexdigest()
        if digest != row["sha256"]:
            fail(errors, f"{path}: sha256 {digest}, manifest {row['sha256']}")
        check_elf(path, row["arch"], errors)


def check_urls(rows: list[dict[str, str]], timeout: float, errors: list[str]) -> None:
    for row in rows:
        url = row["url"]
        request = urllib.request.Request(url, headers={"User-Agent": "cpyos-plugin-catalog-verify/1"})
        try:
            with urllib.request.urlopen(request, timeout=timeout) as response:
                data = response.read()
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            fail(errors, f"{url}: {exc}")
            continue
        if len(data) != int(row["size"]):
            fail(errors, f"{url}: size {len(data)}, manifest {row['size']}")
        digest = hashlib.sha256(data).hexdigest()
        if digest != row["sha256"]:
            fail(errors, f"{url}: sha256 {digest}, manifest {row['sha256']}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", type=pathlib.Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--assets-dir", type=pathlib.Path, default=DEFAULT_ASSETS_DIR)
    parser.add_argument("--expect-url-prefix", default=DEFAULT_URL_PREFIX,
                        help="reject rows whose URL is not under this rolling release tag")
    parser.add_argument("--remote", action="store_true", help="also fetch every URL")
    parser.add_argument("--timeout", type=float, default=30.0)
    parser.add_argument("--require-ids", default="",
                        help="comma-separated ids that must be present (e.g. the six games)")
    args = parser.parse_args()

    errors: list[str] = []
    if not args.manifest.is_file():
        fail(errors, f"missing manifest {args.manifest}")
        rows: list[dict[str, str]] = []
    else:
        rows = parse_manifest(args.manifest.read_text(encoding="utf-8"), errors)
        check_device_budget(rows, errors)

    for row in rows:
        if args.expect_url_prefix and not row["url"].startswith(args.expect_url_prefix):
            fail(errors, f"{row['id']}/{row['arch']}: URL {row['url']} is not under {args.expect_url_prefix}")

    check_layout(rows, errors)
    if rows:
        check_local(rows, args.assets_dir, errors)

    required = [part for part in args.require_ids.split(",") if part]
    present = {row["id"] for row in rows}
    for pid in required:
        if pid not in present:
            fail(errors, f"required id {pid!r} is missing")

    if args.remote and rows:
        check_urls(rows, args.timeout, errors)

    if errors:
        for message in errors:
            print(f"error: {message}", file=sys.stderr)
        print(f"plugin catalog: FAIL ({len(errors)} problem(s))", file=sys.stderr)
        return 1

    ids = sorted(present)
    arches = sorted({row["arch"] for row in rows})
    print(f"plugin catalog: OK ({len(rows)} entries, {len(ids)} ids, arches {', '.join(arches)}"
          f"{', remote checked' if args.remote else ''})")
    return 0


if __name__ == "__main__":
    sys.exit(main())