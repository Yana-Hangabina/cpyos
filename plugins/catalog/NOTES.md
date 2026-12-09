Rolling asset-only release for the CPYOS native plugin catalog.

The device reads `manifest-v1.txt` from this tag and downloads the package named
on each row. Assets are replaced in place when packages change; the tag is not a
firmware release and must not be marked latest.

Contract: PEXT1 TSV, nine tab-separated fields, `api=1`, one package per
architecture (`xtensa` for Read Pico, `riscv32` for the Plus). Every package is
verified against the size/SHA-256 in the manifest before publication with
`python3 scripts/verify_plugin_catalog.py --remote`.