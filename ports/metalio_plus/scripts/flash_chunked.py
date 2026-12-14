#!/usr/bin/env python3
"""Chunked recovery writer for the Metalio E-INK4 Plus.

The USB-Serial/JTAG link on the bench unit drops after roughly 0.5 MB of a
single `esptool write-flash`, at 921600, 460800 and even 115200 baud. A
64 KB chunk per esptool invocation keeps every transfer short; a dropped chunk
is retried. Flash writes are idempotent and the regular flash tool still
requires a full 16 MiB backup, so this is a recovery path, not a replacement.

Data-pack addresses and file names come from `build/data_manifest_plus.txt`,
never from literals in this file. Three of the five addresses here used to be
stale after the i18n pack and the core tier moved, and a wrong address is
silent: the device boots and the pack is simply never found. The manifest is
the only place that map is written down, and this script also refuses to write
a blob whose size or sha256 disagrees with it.

Run it with a Python that has esptool (PlatformIO's penv works):

    ~/.platformio/penv/bin/python ports/metalio_plus/scripts/flash_chunked.py \
        --firmware ports/metalio_plus/build/cpyos_metalio_plus.bin

`--app-only` rewrites app0/app1 only (for iterating after a full install).
`--dry-run` prints exactly what would be written, without opening the port.
"""
from __future__ import annotations

import argparse
import glob
import pathlib
import subprocess
import sys
import time

PORT_DIR = pathlib.Path(__file__).resolve().parent.parent
REPO = PORT_DIR.parent.parent
CHUNK = 64 * 1024
DEFAULT_MANIFEST = REPO / "build" / "data_manifest_plus.txt"

# (flash address, file, label, manifest row or None). The table and the two app
# slots have no manifest row; the data packs do, and their row is what the digest
# check reads.
Segment = tuple[int, pathlib.Path, str, "dict | None"]


def discover_port() -> str:
    ports = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not ports:
        raise SystemExit("no /dev/cu.usbmodem*; connect the board and retry")
    return ports[0]


def load_data_segments(manifest: pathlib.Path) -> list[Segment]:
    """Data-pack segments from the manifest, with the spiffs base cross-checked."""
    if not manifest.is_file():
        raise SystemExit(
            f"missing {manifest}\n"
            "generate it with:\n"
            "  python3 scripts/generate_data_manifest.py \\\n"
            "      --partitions ports/metalio_plus/partitions_plus_ota.csv \\\n"
            "      --out build/data_manifest_plus.txt")

    base = None
    for line in manifest.read_text(encoding="utf-8").splitlines():
        fields = line.split("\t")
        if len(fields) >= 4 and fields[0] == "partition" and fields[1] == "spiffs":
            base = int(fields[2], 0)
    if base is None:
        raise SystemExit(f"{manifest}: no data/spiffs partition row")

    sys.path.insert(0, str(REPO / "scripts"))
    import data_manifest  # noqa: E402  (path depends on REPO)

    segments: list[Segment] = []
    for row in data_manifest.rows(manifest):
        address, offset = int(row["address"]), int(row["offset"])
        if address != base + offset:
            raise SystemExit(
                f"{row['name']}: address {address:#x} != spiffs base {base:#x} + offset {offset:#x}")
        path = REPO / str(row["path"])
        segments.append((address, path, str(row["name"]), row))
    if not segments:
        raise SystemExit(f"{manifest}: no data rows")
    return segments


def check_blob(data: bytes, path: pathlib.Path, row: dict | None) -> None:
    if row is None:
        return
    sys.path.insert(0, str(REPO / "scripts"))
    import data_manifest  # noqa: E402

    try:
        data_manifest.verified_bytes(REPO, row, data)
    except data_manifest.Stale as stale:
        raise SystemExit(f"{stale}; regenerate the manifest:\n"
                         "  python3 scripts/generate_data_manifest.py \\\n"
                         "      --partitions ports/metalio_plus/partitions_plus_ota.csv \\\n"
                         "      --out build/data_manifest_plus.txt") from None


def esptool(args: list[str], port: str, baud: int, tries: int = 8) -> bool:
    for attempt in range(tries):
        cmd = [sys.executable, "-m", "esptool", "--chip", "esp32s31", "--port", port,
               "--baud", str(baud), "--before", "default-reset", "--after", "hard-reset"] + args
        result = subprocess.run(cmd, capture_output=True, text=True)
        if result.returncode == 0:
            return True
        tail = (result.stderr or result.stdout).strip().splitlines()
        print(f"  retry {attempt + 1}: {tail[-1] if tail else 'failed'}", flush=True)
        time.sleep(1.5)
    return False


def write(offset: int, data: bytes, label: str, port: str, baud: int, chunk: int) -> None:
    total = (len(data) + chunk - 1) // chunk
    for index in range(total):
        part = data[index * chunk:(index + 1) * chunk]
        path = pathlib.Path("/tmp/cpyos_plus_chunk.bin")
        path.write_bytes(part)
        print(f"{label}: {index + 1}/{total} @0x{offset + index * chunk:06x}", flush=True)
        # `--force` is not cosmetic here: esptool v5 sniffs the bytes it is about to
        # write, and an app image contains embedded images (plugin ELFs, asset packs).
        # Whenever one of those starts exactly on a chunk boundary -- 0x1c0000 of the
        # shell bin did on 2026-12-04 -- esptool refused the slice with
        # "'cpyos_plus_chunk.bin' is not an ESP32-S31 image" and the writer died on
        # retry 8 three times in a row. This function deliberately writes raw slices at
        # arbitrary offsets, so the image check has nothing useful to say about them.
        if not esptool(["write-flash", "--no-compress", "--force",
                        hex(offset + index * chunk), str(path)],
                       port, baud):
            raise SystemExit(f"{label}: chunk at 0x{offset + index * chunk:06x} failed")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", default=None)
    parser.add_argument("--baud", type=int, default=460800)
    parser.add_argument("--chunk", type=int, default=CHUNK)
    parser.add_argument("--firmware", type=pathlib.Path,
                        default=PORT_DIR / "build" / "cpyos_metalio_plus.bin")
    parser.add_argument("--manifest", type=pathlib.Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--app-only", action="store_true")
    parser.add_argument("--dry-run", action="store_true",
                        help="print the plan and the digests; do not open the port")
    args = parser.parse_args()

    if not args.firmware.is_file():
        raise SystemExit(f"missing {args.firmware}")

    segments: list[Segment] = [
        (0x010000, args.firmware, "app0", None),
        (0x670000, args.firmware, "app1", None),
    ]
    if not args.app_only:
        # The table belongs to the full-install/recovery path. `--app-only` used
        # to write it anyway, which made an "iterate the app" run touch the one
        # structure the bench rules say is off limits; keep the two paths apart.
        segments.insert(0, (0x008000, PORT_DIR / "build" / "partition_table" / "partition-table.bin",
                            "table", None))
        segments += load_data_segments(args.manifest)

    # Read and check every blob before touching the port: a half-written image is
    # worse than a refusal, and the manifest digest is the only thing that proves
    # this checkout still matches the map.
    payloads: list[tuple[int, bytes, str]] = []
    for offset, path, label, row in segments:
        if not path.is_file():
            raise SystemExit(f"missing {path}")
        data = path.read_bytes()
        check_blob(data, path, row)
        payloads.append((offset, data, label))
        print(f"== {label}: {len(data)} B at 0x{offset:06x}  ({path.name})"
              + ("" if row is None else f"  sha256 {str(row['sha256'])[:12]}…"), flush=True)

    if args.dry_run:
        print("DRY RUN: nothing written", flush=True)
        return 0

    port = args.port or discover_port()
    for offset, data, label in payloads:
        write(offset, data, label, port, args.baud, args.chunk)
    print("ALL CHUNKS WRITTEN", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())