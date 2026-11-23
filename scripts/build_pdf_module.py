#!/usr/bin/env python3
"""Build build/pdfmod.bin: the MuPDF engine executed from the pdfmod partition.

The firmware ELF is the symbol source for the module.  This is deliberate:
the engine and app are one ABI (HalStorage, logging, newlib/libstdc++); a
module built against a different firmware is rejected by the app tag/ABI
checks instead of running with stale absolute addresses.

Typical use:
  pio run -e readpico_pdf
  pio run -t compiledb -e readpico_pdf
  python3 scripts/build_pdf_module.py --firmware-elf .pio/build/readpico_pdf/firmware.elf
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PREBUILT = os.path.join(ROOT, "patches", "mupdf", "prebuilt")
MUPDF_INCLUDE = os.path.join(ROOT, "patches", "mupdf", "include")
HEADER_BYTES = 0x10000
PART_SIZE = 0x1E0000
def _parse_header_int(name: str) -> int:
    """Read one integer constant out of the shared ABI header.

    The header is the single source of truth for everything both images must agree on --
    the loader compares these values against its own compiled-in constants, so a literal
    duplicated here is a latent refusal or, worse, a silent acceptance.  `ABI` used to be
    exactly that: a literal 2 with a comment saying "must match kPdfModuleAbiVersion" and
    nothing enforcing it.  Bumping the ABI to 3 for the paragraph-split op left the built
    image stamped 2, and the pair would have been refused on device by the app's own check.
    """
    header = os.path.join(ROOT, "src", "pdf", "PdfModuleApi.h")
    with open(header, encoding="utf-8") as f:
        m = re.search(rf"{name}\s*=\s*(0x[0-9A-Fa-f]+|\d+)[uU]?", f.read())
    if not m:
        raise SystemExit(f"{name} not found in PdfModuleApi.h")
    return int(m.group(1), 0)


MAGIC = _parse_header_int("kPdfModuleMagic")
VERSION = _parse_header_int("kPdfModuleVersion")
ABI = _parse_header_int("kPdfModuleAbiVersion")


def _parse_code_vaddr() -> int:
    # The module .text MUST link at the exact virtual address the app loader
    # (PdfModuleRuntime) maps and checks, so read it from the single source of
    # truth (src/pdf/PdfModuleApi.h) instead of duplicating a literal here.
    header = os.path.join(ROOT, "src", "pdf", "PdfModuleApi.h")
    with open(header, encoding="utf-8") as f:
        m = re.search(r"kPdfModuleCodeVaddr\s*=\s*(0x[0-9A-Fa-f]+)", f.read())
    if not m:
        raise SystemExit("kPdfModuleCodeVaddr not found in PdfModuleApi.h")
    return int(m.group(1), 16)


CODE_VADDR = _parse_code_vaddr()


def _parse_vaddr(name: str) -> int:
    header = os.path.join(ROOT, "src", "pdf", "PdfModuleApi.h")
    with open(header, encoding="utf-8") as f:
        m = re.search(name + r"\s*=\s*(0x[0-9A-Fa-f]+)", f.read())
    if not m:
        raise SystemExit(name + " not found in PdfModuleApi.h")
    return int(m.group(1), 16)


# .bss is also derived from the header: the loader memsets bssSize bytes at
# kPdfModuleDataVaddr + kPdfModuleDataBssGap, so the two must never drift apart
# (see verify_bss_coverage).
RODATA_VADDR = _parse_vaddr("kPdfModuleRodataVaddr")
DATA_VADDR = _parse_vaddr("kPdfModuleDataVaddr")
BSS_VADDR = DATA_VADDR + _parse_vaddr("kPdfModuleDataBssGap")


def run(cmd: list[str], cwd: str = ROOT) -> None:
    print("+", " ".join(cmd))
    subprocess.run(cmd, cwd=cwd, check=True)


def tool(name: str) -> str:
    # The module is built for the running SoC, so the toolchain cannot be
    # hardcoded: Read Pico uses the Xtensa esp32s3 compiler, the Plus uses the
    # RISC-V esp32s31 one from the ESP-IDF export.
    tc = os.environ.get("PDF_MODULE_TOOLCHAIN") or os.environ.get(
        "XTENSA_TOOLCHAIN", os.path.expanduser("~/.platformio/packages/toolchain-xtensa-esp-elf/bin"))
    prefix = os.environ.get("PDF_MODULE_TOOL_PREFIX", "xtensa-esp32s3-elf-")
    return os.path.join(tc, prefix + name)


def compile_source(compile_db: str, source: str, out_obj: str, extra: list[str]) -> None:
    with open(compile_db, encoding="utf-8") as f:
        entries = json.load(f)
    entry = next((e for e in entries if e["file"].endswith(source)), None)
    if entry is None:
        raise SystemExit("compile command missing for " + source)
    cmd = entry["command"]
    cmd = cmd.replace(" -DCROSSPOINT_PDF_XIP=1", "")
    cmd = cmd.replace(" -DCROSSPOINT_PDF_XIP_SD=1", "")
    cmd = cmd.replace(" -c ", " " + " ".join(extra) + " -c ", 1)
    cmd = re.sub(r"-o \S+", "-o " + out_obj, cmd, count=1)
    run(["/bin/sh", "-c", cmd])


def read_bss(elf: str) -> int:
    out = subprocess.check_output([tool("size"), "-A", elf], text=True)
    for line in out.splitlines():
        fields = line.split()
        if fields and fields[0] == ".bss":
            return int(fields[1])
    return 0


def verify_bss_coverage(elf: str, bss: int, data: int) -> None:
    """Every bss/data object must be inside the span the loader zeroes/copies.

    The loader (PdfModuleRuntime) copies `dataSize` bytes at kPdfModuleDataVaddr
    and memsets exactly `bssSize` bytes at kPdfModuleDataVaddr +
    kPdfModuleDataBssGap.  In 2026-11-19 the MuPDF/FreeType statics were in
    `.ext_ram.bss`, which the link script did not collect, so the linker placed
    them right after `.bss` -- outside the memset.  They stayed as raw 0xCD
    PSRAM and the first pdf_load_xref dereferenced one (EXCVADDR 0xcdcd),
    crashing the XIP engine and wedging the PSRAM init state until a full power
    cycle.  A separate output section or a stray symbol is the whole bug, so
    fail the build instead of shipping it.
    """
    sections = subprocess.check_output([tool("size"), "-A", elf], text=True)
    for line in sections.splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[0].startswith(".ext_ram"):
            raise SystemExit(f"module has a separate {fields[0]} section; it would never be zeroed")
        if len(fields) >= 2 and fields[0] in (".tbss", ".tdata") and int(fields[1]) > 0:
            # The loader maps only .text/.rodata/.data and zeroes .bss.  The
            # app's thread pointer covers the app's TLS block, not the module's,
            # so a TLS variable here would be read/written at a bogus offset.
            raise SystemExit(f"module has a {fields[0]} section ({fields[1]} bytes); TLS cannot cross images")
    names = subprocess.check_output([tool("nm"), "-S", "--defined-only", elf], text=True)
    windows = {"b": (BSS_VADDR, BSS_VADDR + bss), "d": (DATA_VADDR, DATA_VADDR + data)}
    for line in names.splitlines():
        fields = line.split()
        if len(fields) != 4 or fields[2].lower() not in windows:
            continue
        lo, hi = windows[fields[2].lower()]
        start, size = int(fields[0], 16), int(fields[1], 16)
        if not (lo <= start and start + size <= hi):
            raise SystemExit(
                f"'{fields[2]}' object outside its window [{lo:#010x}, {hi:#010x}): "
                f"0x{start:08x}+0x{size:x} {fields[3]}"
            )


def defined_globals(paths: list[str]) -> dict[str, int]:
    """Global defined symbols and their addresses from ELF files/archives.

    Each path is queried separately: with several inputs nm prefixes every line
    with `archive:a.o:` and the address is no longer its own field.
    """
    symbols: dict[str, int] = {}
    for path in paths:
        out = subprocess.check_output([tool("nm"), "--defined-only", "-g", path], text=True)
        for line in out.splitlines():
            fields = line.split()
            if len(fields) < 3:
                continue
            name = fields[-1]
            if "@" in name or not re.fullmatch(r"[A-Za-z_.$][A-Za-z0-9_.$]*", name):
                continue
            try:
                symbols[name] = int(fields[-3], 16)
            except ValueError:
                continue
    return symbols


def host_provides(firmware_elf: str) -> list[str]:
    """Bind only symbols the module does not implement itself.

    --just-symbols used to expose the whole firmware symbol table, which made
    the module call the app's FreeType and zlib.  Those are different builds
    with different private struct layouts (the app's FreeType is patched, its
    zlib is miniz), so text extraction and flate streams corrupted the heap.
    Symbols provided by libmupdf*.a stay undefined here so the linker pulls
    the module's own copies; libc/HAL symbols still come from the firmware.
    """
    app = defined_globals([firmware_elf])
    bundled = defined_globals(
        [os.path.join(PREBUILT, "libmupdf.a"), os.path.join(PREBUILT, "libmupdf-third.a")]
    )
    # Linker layout symbols name positions inside the APP image (ext_ram bss,
    # irom/iram bounds, heap ends ...). Handing one to the module turns a
    # "zero my own globals" into "zero the firmware's", which is how a PDF open
    # started wiping live lwIP state (AGENTS.md section on this fix). Anything
    # the module still references afterwards fails to link loudly.
    # Single-underscore linker layout symbols only.  `__`-prefixed names are
    # compiler runtime helpers (__divsf3, __stack_chk_fail) and must stay.
    layout = re.compile(r"^_[a-z0-9_]+_(start|end|begin|limit)$")
    lines = []
    skipped = []
    for name in sorted(app):
        if name in bundled:
            continue
        if layout.match(name):
            skipped.append(name)
            continue
        # Unconditional, not PROVIDE: GNU ld only honours PROVIDE for
        # references from regular objects, and every MuPDF reference comes
        # from an archive member.  With PROVIDE, libc's nano-malloc was pulled
        # in (and with it picolibc's sbrk, whose __heap_start does not exist in
        # a module), instead of the app's heap.  --allow-multiple-definition is
        # already on, so a duplicate with a bundled symbol is not a hazard.
        lines.append("%s = 0x%08x;" % (name, app[name]))
    if skipped:
        print("host symbols: %d linker layout symbols withheld" % len(skipped))
    print("host symbols: %d provided, %d bundled by the module" % (len(lines), len(bundled)))
    return lines


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--firmware-elf", required=True)
    ap.add_argument("--compile-db", default=os.path.join(ROOT, "compile_commands.json"))
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "pdfmod.bin"))
    ap.add_argument("--app-tag", default=os.environ.get("CPYOS_PDF_APP_TAG", ""))
    ap.add_argument("--mupdf-libs", default=PREBUILT,
                    help="directory holding libmupdf.a / libmupdf-third.a (default: prebuilt)")
    args = ap.parse_args()

    if not os.path.exists(args.firmware_elf):
        raise SystemExit("missing firmware ELF: " + args.firmware_elf)
    # The module binds host symbols to ABSOLUTE addresses taken from this exact
    # ELF.  A version string cannot detect symbol drift after an app-only
    # rebuild, so the tag is the SHA-256 of the firmware ELF itself; the app
    # compares it against the ELF-sha256 field its own image header carries
    # (esptool --elf-sha256-offset 0xb0).
    with open(args.firmware_elf, "rb") as f:
        elf_sha256 = hashlib.sha256(f.read()).digest()
    explicit_tag = bool(os.environ.get("CPYOS_PDF_APP_TAG")) and args.app_tag
    if not args.app_tag:
        with open(args.compile_db, encoding="utf-8") as f:
            entries = json.load(f)
        entry = next(e for e in entries if e["file"].endswith("src/pdf/PdfDocument.cpp"))
        matches = re.findall(r'-DCROSSPOINT_VERSION=\\?"([^"\\]+)', entry["command"])
        args.app_tag = matches[-1] if matches else "readpico_pdf"
    print("app tag: elf-sha256 %s%s" % (elf_sha256.hex(), " (legacy string override)" if explicit_tag else ""))
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    work = tempfile.mkdtemp(prefix="pdfmod_")
    try:
        doc_o = os.path.join(work, "PdfDocument.o")
        entry_o = os.path.join(work, "PdfModuleEntry.o")
        # The module must link at the same fixed window the app's loader maps.
        # CROSSPOINT_PDF_XIP_SD selects the SD/PSRAM layout in PdfModuleApi.h;
        # CROSSPOINT_PDF_XIP stays OFF so PdfDocument.cpp compiles its body.
        common = [
            "-DCROSSPOINT_PDF_MODULE=1",
            "-DCROSSPOINT_PDF_XIP_SD=1",
            "-D__PICOLIBC_ERRNO_FUNCTION=__errno",
            "-DPdfDocument=PdfModuleDocument",
            "-I" + MUPDF_INCLUDE,
        ]
        compile_source(args.compile_db, "src/pdf/PdfDocument.cpp", doc_o, common)
        compile_source(args.compile_db, "src/pdf/PdfModuleEntry.cpp", entry_o, common)

        stub = os.path.join(work, "stubs.c")
        with open(stub, "w", encoding="utf-8") as f:
            f.write(
                """#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <dirent.h>
/* No TLS in the module: the app's thread pointer only covers the app's own
   TLS block, so a module-local thread_local would sit at an offset the task
   never initialized.  errno is a module-static (the engine is single-threaded)
   and MuPDF is compiled with __PICOLIBC_ERRNO_FUNCTION=__errno so it calls
   this accessor instead of touching TLS. */
int *__errno(void){static int e;return &e;}
struct tm *localtime(const time_t *t){static struct tm out;return localtime_r(t,&out);}
struct tm *gmtime(const time_t *t){static struct tm out;return gmtime_r(t,&out);}
char *strtok(char *s,const char *d){static char *p;return strtok_r(s,d,&p);}
int rand(void){static unsigned r=1;r=r*1103515245u+12345u;return (int)((r>>16)&0x7fff);}
void srand(unsigned seed){(void)seed;}
long ftello(FILE *f){(void)f;return -1;}
int unlink(const char *p){(void)p;return -1;}
int remove(const char *p){(void)p;return -1;}
int stat(const char *p,struct stat*s){(void)p;(void)s;return -1;}
DIR *opendir(const char *p){(void)p;return 0;}
struct dirent *readdir(DIR *d){(void)d;return 0;}
int closedir(DIR *d){(void)d;return -1;}
int fflush(FILE *f){(void)f;return 0;}
int ftruncate(int fd,long n){(void)fd;(void)n;return -1;}
void _exit(int s){(void)s;for(;;){}}
void exit(int s){(void)s;for(;;){}}
FILE *fdopen(int fd,const char *m){(void)fd;(void)m;return 0;}
int ferror(FILE *f){(void)f;return 0;}
int fileno(FILE *f){(void)f;return -1;}
int fputc(int c,FILE *f){(void)c;(void)f;return -1;}
int putc(int c,FILE *f){(void)c;(void)f;return -1;}
int fputs(const char *s,FILE *f){(void)s;(void)f;return -1;}
int fseeko(FILE *f,long o,int w){(void)f;(void)o;(void)w;return -1;}
size_t fwrite(const void *p,size_t a,size_t b,FILE *f){(void)p;(void)a;(void)b;(void)f;return 0;}
int mkstemp(char *p){(void)p;return -1;}
int setvbuf(FILE *f,char *b,int m,size_t s){(void)f;(void)b;(void)m;(void)s;return -1;}
"""
            )
        stub_o = os.path.join(work, "stubs.o")
        arch_flags = os.environ.get("PDF_MODULE_STUB_CFLAGS",
                                    "-mlongcalls -mtext-section-literals").split()
        run([tool("gcc"), "-Os", *arch_flags, "-ffunction-sections", "-fdata-sections",
             "-c", stub, "-o", stub_o])

        ld = os.path.join(work, "module.ld")
        with open(ld, "w", encoding="utf-8") as f:
            f.write("ENTRY(pdfmod_entry)\n")
            for line in host_provides(args.firmware_elf):
                f.write(line + "\n")
            f.write(
                f"""SECTIONS {{
  .text 0x{CODE_VADDR:08X} : {{ *(.literal .literal.* .text .text.*) }}
  .rodata 0x{RODATA_VADDR:08X} : {{ *(.rodata .rodata.* .srodata .srodata.*) }}
  .data 0x{DATA_VADDR:08X} : {{ *(.data .data.* .sdata .sdata.*) }}
  .bss 0x{BSS_VADDR:08X} (NOLOAD) : {{ *(.bss .bss.* .sbss .sbss.*) *(.ext_ram.bss .ext_ram.bss.*) *(COMMON) }}
  /DISCARD/ : {{ *(.comment) *(.xtensa.info) *(.xt.prop) *(.debug*) *(.xt.lit) }}
}}
"""
            )
        elf = os.path.join(work, "pdfmod.elf")
        # The Xtensa toolchain links the module with no startup files at all.
        # A picolibc target needs the picolibc specs instead: the toolchain's
        # default libm is the newlib build and references `__errno`, which a
        # picolibc app does not export.  -nostartfiles keeps crt0 out while
        # letting the specs resolve -lm/-lc to the matching multilib.
        link_mode = ["-nostdlib"]
        link_specs = os.environ.get("PDF_MODULE_LINK_SPECS")
        # The specs replace the default linker script only when the driver sees
        # `-T` itself; passing -Wl,-T would leave picolibc.ld in the command and
        # its MEMORY regions would fight the module's fixed SECTIONS.
        link_script = ["-Wl,-T," + ld]
        if link_specs:
            link_mode = ["-nostartfiles", "-specs=" + link_specs]
            link_script = ["-T", ld]
        link = [
            tool("gcc"), *os.environ.get("PDF_MODULE_LINK_FLAGS", "").split(),
            *link_mode, *link_script, "-Wl,--gc-sections", "-Wl,--allow-multiple-definition",
            "-Wl,--undefined=pdfmod_entry", "-Wl,--undefined=pdfmod_open", "-Wl,--undefined=pdfmod_close",
            "-Wl,--undefined=pdfmod_page_count", "-Wl,--undefined=pdfmod_page_has_text",
            "-Wl,--undefined=pdfmod_extract_text", "-Wl,--undefined=pdfmod_outline_count",
            "-Wl,--undefined=pdfmod_outline_at", "-Wl,--undefined=pdfmod_render_bmp",
            "-Wl,--undefined=pdfmod_write_blank", "-Wl,--undefined=pdfmod_trim",
            "-Wl,--undefined=pdfmod_ensure_tile", "-Wl,--undefined=pdfmod_set_display_list",
            "-Wl,--start-group", doc_o, entry_o, stub_o,
            os.path.join(args.mupdf_libs, "libmupdf.a"), os.path.join(args.mupdf_libs, "libmupdf-third.a"),
            "-Wl,--end-group", "-lm", "-o", elf,
        ]
        trace = os.environ.get("PDF_MODULE_LD_TRACE")
        if trace:
            link[1:1] = ["-Wl,--trace-symbol=" + name for name in trace.split(",")]
        run(link)

        code_bin = os.path.join(work, "code.bin")
        rodata_bin = os.path.join(work, "rodata.bin")
        data_bin = os.path.join(work, "data.bin")
        run([tool("objcopy"), "-O", "binary", "--only-section=.text", elf, code_bin])
        run([tool("objcopy"), "-O", "binary", "--only-section=.rodata", elf, rodata_bin])
        run([tool("objcopy"), "-O", "binary", "--only-section=.data", elf, data_bin])
        code = open(code_bin, "rb").read()
        rodata = open(rodata_bin, "rb").read()
        data = open(data_bin, "rb").read()
        bss = read_bss(elf)
        verify_bss_coverage(elf, bss, len(data))
        if not code:
            raise SystemExit("module code image is empty")

        nm = subprocess.check_output([tool("nm"), elf], text=True)
        m = re.search(r"^([0-9a-fA-F]+)\s+T\s+pdfmod_entry$", nm, re.M)
        if not m:
            raise SystemExit("pdfmod_entry not found in module ELF")
        entry_addr = int(m.group(1), 16)
        entry_offset = entry_addr - CODE_VADDR
        if entry_offset < 0 or entry_offset >= len(code):
            raise SystemExit("pdfmod_entry is outside the module code image")

        rodata_offset = HEADER_BYTES + ((len(code) + 0xFFFF) & ~0xFFFF)
        data_offset = rodata_offset + ((len(rodata) + 0xFFFF) & ~0xFFFF)
        total = data_offset + len(data)
        if total > PART_SIZE:
            raise SystemExit("pdfmod image is too large: 0x%x > 0x%x" % (total, PART_SIZE))
        hdr = struct.pack("<IHH", MAGIC, VERSION, ABI) + struct.pack(
            "<13I",
            HEADER_BYTES, HEADER_BYTES, entry_offset,
            len(code), zlib.crc32(code) & 0xFFFFFFFF,
            rodata_offset, len(rodata), zlib.crc32(rodata) & 0xFFFFFFFF,
            data_offset, len(data), zlib.crc32(data) & 0xFFFFFFFF,
            bss, 0,
        ) + (args.app_tag.encode()[:32].ljust(32, b"\0") if explicit_tag else elf_sha256)
        if len(hdr) > HEADER_BYTES:
            raise SystemExit("header does not fit")
        out = bytearray(HEADER_BYTES)
        out[:len(hdr)] = hdr
        out += code
        out += b"\0" * (rodata_offset - len(out))
        out += rodata
        out += b"\0" * (data_offset - len(out))
        out += data
        with open(args.out, "wb") as f:
            f.write(out)
        shutil.copy2(elf, os.path.join(ROOT, "build", "pdfmod.elf"))
        print("pdfmod: code=%d rodata=%d data=%d bss=%d entry=+0x%x total=%d (0x%x) file=%s" %
              (len(code), len(rodata), len(data), bss, entry_offset, len(out), len(out), args.out))
        return 0
    finally:
        if os.environ.get("PDF_MODULE_KEEP_TEMP"):
            print("temp kept:", work)
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
