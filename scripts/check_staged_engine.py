#!/usr/bin/env python3
"""Confirm a staged site/pdf-engine* channel pairs with the built firmware.

Three independent strings must agree: the manifest's appTag, the SHA-256 of the
firmware ELF the device runs, and the blob's own size/digest.  This exists because
the failure mode is invisible on every transport: a mismatched engine is the same
1,863,304 bytes and downloads happily, and only the device refuses it after the
user waited for the download.
"""
import hashlib
import pathlib
import re
import struct
import sys

ELF = pathlib.Path(sys.argv[1])
SITE = pathlib.Path(sys.argv[2])
channels = sys.argv[3:] or ["pdf-engine"]
HEADER = pathlib.Path(__file__).resolve().parents[1] / "src/pdf/PdfModuleApi.h"


def header_constant(name: str) -> int:
    """Read the constant the firmware itself compares against.

    Writing the magic/ABI numbers here would create a second source of truth, and a
    second source of truth drifts silently -- the staged blob is the same size either
    way, so nothing but the device would notice.
    """
    text = HEADER.read_text()
    match = re.search(rf"{name}\s*=\s*(0x[0-9A-Fa-f]+|\d+)", text)
    if not match:
        raise SystemExit(f"{name} not found in {HEADER}")
    return int(match.group(1), 0)


elf = ELF.read_bytes()
want_tag = hashlib.sha256(elf).hexdigest()
# The app image carries the same digest at 0xB0; read it rather than trusting the ELF.
image = pathlib.Path(str(ELF).replace("firmware.elf", "firmware.bin"))
in_image = image.read_bytes()[0xB0:0xB0 + 32].hex() if image.exists() else None
want_magic = header_constant("kPdfModuleMagic")
want_abi = header_constant("kPdfModuleAbiVersion")
bad = 0
for channel in channels:
    root = SITE / channel
    fields = (root / "manifest-v1.txt").read_text().strip().split("\t")
    if len(fields) != 4:
        print(f"{channel}: manifest must be url<TAB>size<TAB>sha256<TAB>appTag")
        bad += 1
        continue
    url, size, sha, tag = fields
    blob = (root / "pdfmod.bin").read_bytes()
    magic, version, abi = struct.unpack_from("<IHH", blob, 0)
    reasons = []
    if int(size) != len(blob):
        reasons.append(f"size {size} != blob {len(blob)}")
    if sha != hashlib.sha256(blob).hexdigest():
        reasons.append("sha256 does not match the staged blob")
    if tag.lower() != want_tag:
        reasons.append(f"appTag != ELF sha256 ({want_tag[:12]}..)")
    if in_image is not None and tag.lower() != in_image:
        reasons.append(f"appTag != the app image's 0xB0 field ({in_image[:12]}..)")
    if magic != want_magic:
        reasons.append(f"magic 0x{magic:08x} != 0x{want_magic:08x}")
    if abi != want_abi:
        reasons.append(f"blob ABI {abi} != header ABI {want_abi}")
    status = "pairs" if not reasons else "REFUSED: " + "; ".join(reasons)
    print(f"{channel}: {len(blob)} bytes, v{version} abi={abi}, appTag {tag[:12]}.. -> {status}")
    bad += bool(reasons)
sys.exit(1 if bad else 0)
