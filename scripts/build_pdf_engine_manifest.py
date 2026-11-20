#!/usr/bin/env python3
"""Build the PDF engine update manifest for a readpico_pdf build.

Produces the one-line manifest that pdf_engine::parseRelease consumes
(url<TAB>size<TAB>sha256hex<TAB>appTaghex) plus, optionally, copies the paired
pdfmod.bin next to it for upload as a GitHub Release asset.

The critical invariant: the appTag MUST equal sha256(firmware.elf) -- exactly
what scripts/build_pdf_module.py stamps into the module header and what the
device compares against the running image's 0xb0 field.  A manifest whose appTag
does not match the firmware the device is running is refused before download, so
this script derives it from the same ELF, never a version string.

  python3 scripts/build_pdf_engine_manifest.py \
      --firmware-elf .pio/build/readpico_pdf/firmware.elf \
      --pdfmod build/pdfmod.bin \
      --url https://github.com/OWNER/cpyos/releases/download/TAG/readpico-pdfmod.bin \
      --out build/pdf-engine-manifest.txt
"""
import argparse
import hashlib
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def sha256_file(path: str) -> bytes:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.digest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--firmware-elf", required=True)
    ap.add_argument("--pdfmod", required=True)
    ap.add_argument("--url", required=True, help="where the device will download pdfmod.bin (https)")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "pdf-engine-manifest.txt"))
    ap.add_argument("--check", action="store_true",
                    help="do not write: verify the manifest at --out already matches these inputs "
                         "and that the blob header carries the same appTag")
    args = ap.parse_args()

    for p in (args.firmware_elf, args.pdfmod):
        if not os.path.isfile(p):
            print(f"missing input: {p}", file=sys.stderr)
            return 2
    if not args.url.startswith("https://"):
        print("url must be https (the transport is wolfSSL)", file=sys.stderr)
        return 2

    size = os.path.getsize(args.pdfmod)
    if size < 512 or size > 4 * 1024 * 1024:
        print(f"pdfmod.bin size {size} out of range", file=sys.stderr)
        return 2

    blob_sha = sha256_file(args.pdfmod).hex()
    app_tag = sha256_file(args.firmware_elf).hex()  # same value build_pdf_module.py stamps
    line = f"{args.url}\t{size}\t{blob_sha}\t{app_tag}\n"

    # The module header's appTag field (see PdfModuleApi.h: bytes 60..92) is what
    # the device compares against its own 0xb0 ELF SHA at load time.  A manifest
    # whose appTag differs from the blob it points at would download fine and
    # then be refused -- catch that here, on the publishing side.
    with open(args.pdfmod, "rb") as f:
        header_tag = f.read(92)[60:92].hex()
    if header_tag != app_tag:
        print(f"blob appTag {header_tag} != sha256(firmware.elf) {app_tag}; "
              "rebuild the module from this ELF", file=sys.stderr)
        return 1

    if args.check:
        try:
            current = open(args.out, encoding="utf-8").read()
        except OSError as exc:
            print(f"--check: cannot read {args.out}: {exc}", file=sys.stderr)
            return 1
        if current != line:
            print(f"--check: {args.out} does not match these inputs\n"
                  f"  expected: {line.rstrip()}\n  found:    {current.rstrip()}", file=sys.stderr)
            return 1
        print("check ok:", args.out, "matches", args.pdfmod, "and", args.firmware_elf)
        print("  appTag =", app_tag)
        return 0

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(line)
    print("wrote", args.out)
    print("  url    =", args.url)
    print("  size   =", size)
    print("  sha256 =", blob_sha)
    print("  appTag =", app_tag, "(sha256 of firmware ELF; device refuses a mismatch)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
