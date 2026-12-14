#!/usr/bin/env python3
"""Build the native-plugin catalog TSV from packaged ELF files.

    python3 scripts/build_plugin_catalog.py --out site/plugins/manifest-v1.txt \
      --base-url https://github.com/Yana-Hangabina/cpyos/releases/download/plugin-catalog \
      --artifact 2048:2048:1.1.0:riscv32:site/plugins/2048-riscv32.elf \
      --artifact 2048:2048:1.1.0:xtensa:site/plugins/2048-xtensa.elf

Each artifact is `id:name:version:arch:path`; the URL is
`<base-url>/<id>-<arch>.elf`. Converter packages may append
`:converter:<ext,ext>:epub:<cap,cap>` to emit the optional trailing columns.
The device verifies size and SHA-256 before installing, and uses the same TSV
for its checked-in local catalog fallback. Every artifact is also run through
verify_plugin_catalog's static loader checks first: a package that cannot load
must not become publishable just because its digest is honest.
"""
from __future__ import annotations

import argparse
import hashlib
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

from verify_plugin_catalog import check_elf  # noqa: E402


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=pathlib.Path, required=True)
    parser.add_argument("--base-url", required=True)
    parser.add_argument("--artifact", action="append", default=[], metavar="ID:NAME:VERSION:ARCH:PATH")
    args = parser.parse_args(argv)
    lines = ["PEXT1"]
    for spec in args.artifact:
        parts = spec.split(":")
        if len(parts) not in (5, 9):
            raise SystemExit(f"bad artifact spec: {spec}")
        pid, name, version, arch, path_text = parts[:5]
        if arch not in ("riscv32", "xtensa"):
            raise SystemExit(f"unsupported arch in {spec}")
        path = pathlib.Path(path_text)
        data = path.read_bytes()
        errors: list[str] = []
        check_elf(path, arch, errors)
        if errors:
            raise SystemExit("artifact is not loadable: " + "; ".join(errors))
        digest = hashlib.sha256(data).hexdigest()
        url = f"{args.base_url.rstrip('/')}/{pid}-{arch}.elf"
        row = [pid, name, version, "1", arch, str(len(data)), digest, url, "CPYOS native plugin"]
        if len(parts) == 9:
            _pid, _name, _version, _arch, _path, kind, exts, output, requires = parts
            if kind != "converter" or output != "epub":
                raise SystemExit(f"bad converter descriptor: {spec}")
            row[3] = "2"
            row += [kind, exts, output, requires]
        lines.append("\t".join(row))
    if len(lines) == 1:
        raise SystemExit("at least one --artifact is required")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"wrote {args.out} ({len(lines) - 1} entries)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
