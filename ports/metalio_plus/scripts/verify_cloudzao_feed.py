#!/usr/bin/env python3
"""Verify the CloudZao partner feed for the Metalio E-INK4 Plus.

The device asks the partner API "is there a newer stable release for this
firmwareId?" and installs whatever downloadUrl it gets. This tool asks the same
public question (no device token is involved) and checks that the served file is
the kind the release intends:

  factory  the market file the browser burner writes from 0x0; plus_ota strips
           0x10000 and updates the inactive slot (the release shape)
  app      a flat app image that only works on an already-installed device

Usage:
  # After publishing a release, from the previous version:
  python3 ports/metalio_plus/scripts/verify_cloudzao_feed.py --current-version 0.8.8-e4p \
      --expect-version 0.8.9-e4p --expect-kind factory

  # A device already on the new version must see no update:
  python3 ports/metalio_plus/scripts/verify_cloudzao_feed.py --current-version 0.8.9-e4p \
      --expect-version 0.8.9-e4p
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import struct
import sys
import urllib.error
import urllib.request

PORT_DIR = pathlib.Path(__file__).resolve().parents[1]
IDS = PORT_DIR / "components/cpyos_app/plus_cloudzao_ids.h"
CHECK_URL = "https://claw.cloudzao.cn/xiaozhi/api/partner/v1/updates/check"
APP_PROJECT = "cpyos_metalio_plus"
ESP_IMAGE_MAGIC = 0xE9
ESP_APP_DESC_MAGIC = 0xABCD5432
FACTORY_APP_OFFSET = 0x10000
FACTORY_TABLE_OFFSET = 0x8000
BOOTLOADER_OFFSET = 0x2000


def fail(message: str) -> None:
    raise SystemExit(message)


def read_ids() -> tuple[str, str]:
    text = IDS.read_text(encoding="utf-8")
    integration = re.search(r'kIntegrationId\s*=\s*"([0-9a-fA-F]+)"', text)
    firmware = re.search(r'kFirmwareId\s*=\s*"([0-9a-fA-F]+)"', text)
    if integration is None or firmware is None:
        fail(f"{IDS}: cannot read kIntegrationId/kFirmwareId")
    return integration.group(1), firmware.group(1)


def post_check(integration: str, firmware: str, version: str) -> dict:
    body = json.dumps({"integrationId": integration, "firmwareId": firmware,
                       "currentVersion": version}).encode()
    request = urllib.request.Request(CHECK_URL, data=body, method="POST", headers={
        "Content-Type": "application/json", "Accept": "application/json"})
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            raw = response.read()
            status = response.status
    except urllib.error.HTTPError as exc:
        fail(f"updates/check: HTTP {exc.code}: {exc.read().decode('utf-8', 'replace')[:300]}")
    except (urllib.error.URLError, TimeoutError) as exc:
        fail(f"updates/check: {exc}")
    if status != 200:
        fail(f"updates/check: HTTP {status}")
    try:
        return json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        fail(f"updates/check: invalid JSON: {exc}")


def fetch_head(url: str, size: int) -> bytes:
    # classify() reads the app magic at +0x20; describe() reads the version
    # (+0x30) and project (+0x50) strings, so the head must cover +0x70.
    need = FACTORY_APP_OFFSET + 0x70
    if size and size < need:
        fail(f"served file is {size} B, too small for either image kind")
    request = urllib.request.Request(url, headers={"Range": f"bytes=0-{need - 1}"})
    try:
        with urllib.request.urlopen(request, timeout=60) as response:
            data = response.read(need)
    except urllib.error.HTTPError as exc:
        fail(f"download: HTTP {exc.code}: {url}")
    except (urllib.error.URLError, TimeoutError) as exc:
        fail(f"download: {exc}")
    if len(data) < need:
        fail(f"download: got {len(data)} B, expected at least {need}")
    return data


def classify(data: bytes, size: int) -> tuple[str, int]:
    if data[0] == ESP_IMAGE_MAGIC:
        return "app", 0
    if data[BOOTLOADER_OFFSET] != ESP_IMAGE_MAGIC:
        fail("neither a flat app (0xE9 at 0) nor a factory image (0xE9 at 0x2000)")
    if data[FACTORY_TABLE_OFFSET:FACTORY_TABLE_OFFSET + 2] != b"\xaa\x50":
        fail(f"factory image has no partition table at 0x{FACTORY_TABLE_OFFSET:X}")
    if data[FACTORY_APP_OFFSET] != ESP_IMAGE_MAGIC:
        fail(f"factory image has no app header at 0x{FACTORY_APP_OFFSET:X}")
    return "factory", FACTORY_APP_OFFSET


def describe(data: bytes, app_offset: int, expected_version: str) -> str:
    magic, = struct.unpack_from("<I", data, app_offset + 0x20)
    if magic != ESP_APP_DESC_MAGIC:
        fail(f"no esp_app_desc at +0x{app_offset + 0x20:X}")
    version = data[app_offset + 0x30:app_offset + 0x50].split(b"\0", 1)[0].decode("ascii", "replace")
    project = data[app_offset + 0x50:app_offset + 0x70].split(b"\0", 1)[0].decode("ascii", "replace")
    if project != APP_PROJECT:
        fail(f"served project is {project!r}, expected {APP_PROJECT!r}")
    if version != expected_version:
        fail(f"served app version is {version!r}, expected {expected_version!r}")
    return f"{project} {version}"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--current-version", required=True,
                        help="version the (hypothetical) device is running")
    parser.add_argument("--expect-version", required=True,
                        help="release the feed must serve (or 'none' when current == expect)")
    parser.add_argument("--expect-kind", choices=("factory", "app"), default="factory")
    args = parser.parse_args()

    integration, firmware = read_ids()
    response = post_check(integration, firmware, args.current_version)
    available = bool(response.get("updateAvailable"))
    if args.current_version == args.expect_version:
        if available:
            fail(f"feed still offers an update when the device is already on {args.expect_version}")
        print(f"feed: {args.current_version} is current (updateAvailable=false)")
        return 0
    if not available:
        fail(f"feed offers no update from {args.current_version} to {args.expect_version}")
    release = response.get("release") or {}
    version = str(release.get("version") or "")
    url = str(release.get("downloadUrl") or "")
    size = int(release.get("sizeBytes") or 0)
    if version != args.expect_version:
        fail(f"feed offers {version!r}, expected {args.expect_version!r}")
    if not url or size <= 0:
        fail("release has no downloadUrl/sizeBytes")
    data = fetch_head(url, size)
    kind, app_offset = classify(data, size)
    if kind != args.expect_kind:
        label = "an app" if kind == "app" else "a factory"
        want = "an app" if args.expect_kind == "app" else "a factory"
        fail(f"feed serves {label} image, expected {want}")
    summary = describe(data, app_offset, args.expect_version)
    print(f"feed: {args.current_version} -> {version} ({size} B, {kind}, {summary})")
    return 0


if __name__ == "__main__":
    sys.exit(main())