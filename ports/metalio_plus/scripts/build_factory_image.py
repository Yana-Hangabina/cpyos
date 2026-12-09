#!/usr/bin/env python3
"""Assemble the factory image CloudZao's browser burner writes from address 0x0.

The market publishes one file per version, and the device's updates/check
download uses that same URL. The file therefore has to serve both readers:

* the browser writes it from 0x0, so it must carry the bootloader, partition
  table and initial otadata as well as the app;
* plus_ota strips [0x10000:] and hands that slice to firmware_flash, which
  writes the inactive OTA slot.

Addresses come from the build's flasher_args.json, so this file cannot disagree
with what `idf.py flash` would write. The tool refuses an image the market
burner would not detect as merged (see the site's createSingleImagePlan: a
0xE9 first byte, or no AA50 at a known partition-table offset, means "flat app").

Usage (the release workflow runs this after the app build):

    python3 ports/metalio_plus/scripts/build_factory_image.py \
        --build-dir ports/metalio_plus/build_shell \
        --version 0.8.9-e4p \
        --out dist/cpyos-plus/0.8.9/cpyos-plus-0.8.9-e4p-factory.bin
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
PORT_DIR = SCRIPT_DIR.parent
sys.path.insert(0, str(SCRIPT_DIR))
import flash_metalio_plus as flash  # noqa: E402

ESP_IMAGE_MAGIC = 0xE9
ESP_APP_DESC_MAGIC = 0xABCD5432
APP_DESC_MAGIC_OFFSET = 0x20
APP_DESC_VERSION_OFFSET = 0x30
APP_DESC_PROJECT_OFFSET = 0x50
FLASH_BYTES = 0x1000000
TABLE_ADDRESS = 0x8000
BOOTLOADER_ADDRESS = 0x2000


def fail(message: str) -> None:
    raise SystemExit(message)


def load_flash_files(build_dir: Path) -> list[tuple[int, Path]]:
    """The exact address/file plan the IDF build emits for `idf.py flash`."""
    args_path = build_dir / "flasher_args.json"
    if not args_path.is_file():
        fail(f"missing {args_path}; run `idf.py build` first")
    try:
        data = json.loads(args_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        fail(f"{args_path}: cannot read flasher args: {exc}")
    files = data.get("flash_files")
    if not isinstance(files, dict) or not files:
        fail(f"{args_path}: flash_files is empty")
    segments: list[tuple[int, Path]] = []
    for offset_text, relative in files.items():
        try:
            offset = int(str(offset_text), 0)
        except ValueError:
            fail(f"{args_path}: bad offset {offset_text!r}")
        path = build_dir / str(relative)
        if not path.is_file():
            fail(f"{args_path}: {relative} is missing from the build")
        if offset < 0 or offset >= FLASH_BYTES:
            fail(f"{args_path}: {relative} is at {offset:#x}, outside 16 MB")
        segments.append((offset, path))
    segments.sort(key=lambda item: item[0])
    for (offset, path), (next_offset, next_path) in zip(segments, segments[1:]):
        if offset + path.stat().st_size > next_offset:
            fail(f"{path.name} at {offset:#x} overlaps {next_path.name} at {next_offset:#x}")
    return segments


def read_app_desc(data: bytes, label: str) -> tuple[str, str]:
    if len(data) < APP_DESC_PROJECT_OFFSET + 0x20:
        fail(f"{label}: too small for esp_app_desc")
    if data[0] != ESP_IMAGE_MAGIC:
        fail(f"{label}: does not start with the 0xE9 app magic")
    magic, = struct.unpack_from("<I", data, APP_DESC_MAGIC_OFFSET)
    if magic != ESP_APP_DESC_MAGIC:
        fail(f"{label}: no esp_app_desc at +0x{APP_DESC_MAGIC_OFFSET:x}")
    version = data[APP_DESC_VERSION_OFFSET:APP_DESC_PROJECT_OFFSET].split(b"\0", 1)[0].decode(
        "ascii", "replace")
    project = data[APP_DESC_PROJECT_OFFSET:APP_DESC_PROJECT_OFFSET + 0x20].split(b"\0", 1)[0].decode(
        "ascii", "replace")
    return project, version


def assemble(build_dir: Path, partitions: Path, expected_version: str) -> tuple[bytes, list[tuple[int, Path]]]:
    segments = load_flash_files(build_dir)
    by_offset = {offset: path for offset, path in segments}

    bootloader = by_offset.get(BOOTLOADER_ADDRESS)
    table_path = by_offset.get(TABLE_ADDRESS)
    if bootloader is None or table_path is None:
        fail(f"{build_dir/'flasher_args.json'}: needs a bootloader at {BOOTLOADER_ADDRESS:#x} "
             f"and a partition table at {TABLE_ADDRESS:#x}")

    rows = flash.parse_partition_rows(partitions)
    if not rows:
        fail(f"{partitions}: no partition rows")
    by_name = {row["name"]: row for row in rows}
    for required in ("app0", "app1", "otadata", "spiffs"):
        if required not in by_name:
            fail(f"{partitions}: missing {required}")

    table_data = table_path.read_bytes()
    actual_rows = flash.read_partition_table_binary(table_data)
    if not flash.tables_match(rows, actual_rows):
        fail(f"{table_path}: does not match {partitions.name}\n"
             f"  csv:    {flash.describe_table(rows)}\n"
             f"  binary: {flash.describe_table(actual_rows)}")
    table_limit = by_name.get("nvs", {}).get("offset", TABLE_ADDRESS + 0x1000) - TABLE_ADDRESS
    if len(table_data) > table_limit:
        fail(f"{table_path}: {len(table_data)} B does not fit before the next partition "
             f"({table_limit} B)")

    app_offset = by_name["app0"]["offset"]
    app_path = by_offset.get(app_offset)
    if app_path is None:
        fail(f"flasher args place no image at app0 {app_offset:#x}")
    app_data = app_path.read_bytes()
    project, version = read_app_desc(app_data, app_path.name)
    if project != "cpyos_metalio_plus":
        fail(f"{app_path}: project {project!r} is not the Plus port")
    if version != expected_version:
        fail(f"{app_path}: app version {version!r}, expected {expected_version!r}")
    if len(app_data) > by_name["app0"]["size"]:
        fail(f"{app_path}: {len(app_data)} B does not fit the {by_name['app0']['size']} B app0 slot")

    otadata_path = by_offset.get(by_name["otadata"]["offset"])
    if otadata_path is None:
        fail(f"flasher args place no initial otadata at {by_name['otadata']['offset']:#x}")

    end = max(offset + path.stat().st_size for offset, path in segments)
    # The image ends inside app0; never let it reach the data partition (and the
    # 12 reserved factory bytes at spiffs+0x80000) even if a future slot grows.
    if end > by_name["spiffs"]["offset"]:
        fail(f"factory image ends at {end:#x}, past spiffs {by_name['spiffs']['offset']:#x}")

    image = bytearray(b"\xff" * end)
    for offset, path in segments:
        blob = path.read_bytes()
        image[offset:offset + len(blob)] = blob

    # Exactly the discriminators the market burner reads.
    if image[0] == ESP_IMAGE_MAGIC:
        fail("factory image starts with 0xE9; the burner would treat it as a flat app")
    if image[TABLE_ADDRESS:TABLE_ADDRESS + 2] != b"\xaa\x50":
        fail(f"factory image has no partition table at {TABLE_ADDRESS:#x}")
    if image[app_offset] != ESP_IMAGE_MAGIC:
        fail(f"factory image has no app header at {app_offset:#x}")
    magic, = struct.unpack_from("<I", image, app_offset + APP_DESC_MAGIC_OFFSET)
    if magic != ESP_APP_DESC_MAGIC:
        fail(f"factory image has no esp_app_desc at {app_offset + APP_DESC_MAGIC_OFFSET:#x}")
    return bytes(image), segments


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build-dir", type=Path, default=PORT_DIR / "build_shell")
    parser.add_argument("--partitions", type=Path, default=PORT_DIR / "partitions_plus_ota.csv")
    parser.add_argument("--version", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()

    image, segments = assemble(args.build_dir, args.partitions, args.version)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(image)
    digest = hashlib.sha256(image).hexdigest()
    print(f"factory image: {args.out} ({len(image):,} B, sha256={digest})")
    for offset, path in segments:
        print(f"  {offset:#08x}  {path.stat().st_size:>10,d} B  {path.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())