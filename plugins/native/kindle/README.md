# MOBI / AZW3 converter plugins

Three native plugin packages share this converter (`mobi` covers MOBI and the
early AZW/PRC containers):

| id | input | output |
|---|---|---|
| `mobi` | `.mobi`, `.azw`, `.prc` | EPUB 2 |
| `azw3` | `.azw3` | EPUB 2 |
| `fb2` | `.fb2` | EPUB 2 |

Both use the ABI v2 conversion services (one source file in, one EPUB out) and
never see a filesystem path. Books are converted once; the generated EPUB is
registered by the host so the file browser keeps one row per book and reuses the
existing conversion until the source size/mtime changes.

## Build

```bash
./build.sh xtensa    # dist-xtensa/{mobi,azw3,fb2}/
./build.sh riscv32   # dist-e4p/{mobi,azw3,fb2}/
```

Install a package by copying its directory to
`/.crosspoint/plugins/<id>/` (or publish it through the plugin catalog). The
manifest declares `api: 2`, `kind: "converter"` and the claimed extensions.

## Support

* MOBI 4/5/6 and PalmDOC: uncompressed, PalmDOC and HUFF/CDIC text, EXTH metadata,
  cover/images, page-break chapters. `.azw`/`.prc` are the same Mobipocket
  containers and are covered by the `mobi` package.
* KF8/AZW3: FDST flows, skeleton + fragment reconstruction, resource tables,
  `kindle:embed`/`kindle:flow` rewriting, CSS flows, cover, images.
* Combo MOBI/KF8 files use the KF8 part when present.
* FB2: sections/chapters, paragraphs/inline markup, cover and base64 images,
  metadata, windows-1251/UTF-8 text.
* DRM (`encryptionType != 0`) is refused with a visible message; no DRM is ever
  circumvented.
* Fixed-layout/periodical constructs are flattened to reflowable text.

## Host test

`host_test/kindle_host.c` is a POSIX-backed `KtlIo` harness:

```bash
cc -std=c11 -O1 -Isrc -o host_test/kindle_host host_test/kindle_host.c \
   src/kindle_util.c src/kindle_zip.c src/kindle_html.c src/kindle_mobi.c \
   src/kindle_epub.c src/kindle_convert.c src/kindle_kf8.c src/kindle_fb2.c
python3 host_test/make_mobi.py host_test/test.mobi
host_test/kindle_host host_test/test.mobi host_test/test.epub "Test Book"
```

The output is a store-only EPUB with a data descriptor per entry; the reader's
ZIP implementation consumes the central directory, so no seek-back is needed
on the device.

The harness is more forgiving than the firmware; keep these host-only traps in
mind (all four were found on a Metalio Plus, see
`docs/engineering/native-plugins.md`):

```bash
sh host_test/run_fb2_test.sh   # healthy converts; truncated/empty fail loudly
sh host_test/run_fuzz_test.sh  # ASan+UBSan: 464 truncated/mutated inputs, no crash, no silent success
```

`run_fuzz_test.sh` poisons each 4-byte word of every fixture's header area and
truncates at structural offsets; a run that aborts in a sanitizer, dies on a
signal, or returns 0 without a valid EPUB fails the gate. It found the two
32-bit wraparound reads on `title_offset+title_length` and `pos+len` in the EXTH
loop; keep bounds checks subtraction-based (`len > rec0_size - pos`), because
`pos + len` wraps.

The gate exists because the converter ABI has no failure-text field: a plugin
that stops without committing only reaches the user through its last `log()`
line (the host keeps it for the failure popup). A truncated FB2 must therefore
log a reason and return nonzero — never "succeed" with an empty book. On the
device the ELF return value is not visible (`esp_elf_request` only reports that
the entry ran), so that log line is the only channel the popup can use.

* `source_read()` is capped at 64 KiB and may return short reads — use
  `ktl_read_exact()`, never one `io.read()` for a whole PDB section.
* `output_write()` returns a status code (`0` = OK), not a byte count.
* The ESP32-S31 plugin task stack is 24 KiB and internal; keep cursors, render
  state and INDX tables on the heap.
* The SD VFS refuses renaming onto an existing file; registry writes remove and
  retry.