"""End-to-end host check for the Kindle converter plugin sources.

The plugin ELF itself is exercised on device; this gate compiles the same C
sources with a POSIX KtlIo, converts a synthetic MOBI 6 fixture and validates
that the produced EPUB is a real ZIP with the expected entries.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
PLUGIN = ROOT / "plugins/native/kindle"
SOURCES = [
    "src/kindle_util.c",
    "src/kindle_zip.c",
    "src/kindle_html.c",
    "src/kindle_mobi.c",
    "src/kindle_epub.c",
    "src/kindle_convert.c",
    "src/kindle_kf8.c",
    "src/kindle_fb2.c",
]


class KindleConverterTest(unittest.TestCase):
    def test_synthetic_mobi6_round_trip(self):
        with tempfile.TemporaryDirectory(prefix="kindle-convert-") as tmp:
            tmp = Path(tmp)
            harness = tmp / "kindle_host"
            subprocess.run(
                ["cc", "-std=c11", "-O1", "-DKTL_HOST", "-I", str(PLUGIN / "src"), "-o", str(harness),
                 str(PLUGIN / "host_test/kindle_host.c")] + [str(PLUGIN / s) for s in SOURCES],
                check=True,
            )
            mobi = tmp / "test.mobi"
            subprocess.run(["python3", str(PLUGIN / "host_test/make_mobi.py"), str(mobi)], check=True,
                           stdout=subprocess.DEVNULL)
            epub = tmp / "test.epub"
            subprocess.run([str(harness), str(mobi), str(epub), "Test Book"], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

            with zipfile.ZipFile(epub) as z:
                names = z.namelist()
                self.assertEqual(names[0], "mimetype")
                self.assertEqual(z.read("mimetype"), b"application/epub+zip")
                self.assertIn("META-INF/container.xml", names)
                self.assertIn("OEBPS/content.opf", names)
                self.assertIn("OEBPS/toc.ncx", names)
                self.assertTrue(any(n.startswith("OEBPS/Text/part") for n in names))
                self.assertTrue(any(n.startswith("OEBPS/Images/") for n in names))
                # Every XML resource must be well formed for the reader's expat
                # chapter parser.
                import xml.etree.ElementTree as ET
                for name in names:
                    if name.endswith((".xhtml", ".opf", ".ncx", ".xml")):
                        ET.fromstring(z.read(name))

    def test_synthetic_fb2_round_trip(self):
        with tempfile.TemporaryDirectory(prefix="fb2-convert-") as tmp:
            tmp = Path(tmp)
            harness = tmp / "kindle_host"
            subprocess.run(
                ["cc", "-std=c11", "-O1", "-DKTL_HOST", "-I", str(PLUGIN / "src"), "-o", str(harness),
                 str(PLUGIN / "host_test/kindle_host.c")] + [str(PLUGIN / s) for s in SOURCES],
                check=True,
            )
            png = bytes.fromhex(
                "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c489"
                "0000000d49444154789c6360000000020001e221bc330000000049454e44ae426082")
            import base64
            b64 = base64.b64encode(png).decode()
            fb2 = tmp / "test.fb2"
            fb2.write_text(
                '<?xml version="1.0" encoding="utf-8"?>'
                '<FictionBook xmlns:l="http://www.w3.org/1999/xlink"><description><title-info>'
                '<book-title>FB2 Test</book-title><author><first-name>Ada</first-name><last-name>Lovelace</last-name>'
                '</author><lang>en</lang><coverpage><image l:href="#cover"/></coverpage></title-info></description>'
                '<body><section><title><p>One</p></title><p>Hello.</p></section>'
                '<section><title><p>Two</p></title><p>World.</p><image l:href="#img"/></section></body>'
                f'<binary id="cover" content-type="image/png">{b64}</binary>'
                f'<binary id="img" content-type="image/png">{b64}</binary></FictionBook>')
            epub = tmp / "test.epub"
            subprocess.run([str(harness), str(fb2), str(epub), "FB2 Test"], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            with zipfile.ZipFile(epub) as z:
                self.assertIn("OEBPS/content.opf", z.namelist())
                self.assertTrue(any(n.startswith("OEBPS/Images/") for n in z.namelist()))
                text = b"".join(z.read(n) for n in z.namelist() if n.startswith("OEBPS/Text/"))
                self.assertIn(b"Hello.", text)
                self.assertIn(b"World.", text)

    def test_source_reads_are_chunked(self):
        """The host caps one source_read() at 64 KiB; a whole-section read of
        the 181 KB cover must still succeed through ktl_read_exact()."""
        with tempfile.TemporaryDirectory(prefix="kindle-read-") as tmp:
            tmp = Path(tmp)
            harness = tmp / "read_harness"
            src = tmp / "read_harness.c"
            src.write_text(
                r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kindle.h"

typedef struct { uint8_t* data; uint32_t size; int calls; } Fake;

static int32_t fake_read(void* opaque, uint64_t offset, void* buffer, int32_t capacity) {
  Fake* f = (Fake*)opaque;
  if (capacity > 64 * 1024) return -2; /* CPYOS_PLUGIN_ERR_RANGE */
  if (offset > f->size) return -2;
  uint32_t left = f->size - (uint32_t)offset;
  uint32_t take = (uint32_t)capacity < left ? (uint32_t)capacity : left;
  if (take > 8192) take = 8192; /* short reads are legal */
  memcpy(buffer, f->data + offset, take);
  f->calls++;
  return (int32_t)take;
}

int main(void) {
  enum { N = 200000 };
  Fake f;
  f.size = N;
  f.calls = 0;
  f.data = (uint8_t*)malloc(N);
  for (int i = 0; i < N; ++i) f.data[i] = (uint8_t)(i * 31);
  uint8_t* out = (uint8_t*)malloc(N + 16);
  KtlCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.io.opaque = &f;
  ctx.io.size = N;
  ctx.io.read = fake_read;
  if (!ktl_read_exact(&ctx, 0, out, N)) return 1;
  for (int i = 0; i < N; ++i) if (out[i] != (uint8_t)(i * 31)) return 2;
  if (f.calls < 25) return 3; /* it did not read in bounded chunks */
  if (ktl_read_exact(&ctx, N - 10, out, 20)) return 4; /* past EOF must fail */
  return 0;
}
''')
            subprocess.run(
                ["cc", "-std=c11", "-O1", "-DKTL_HOST", "-I", str(PLUGIN / "src"), "-o", str(harness),
                 str(src), str(PLUGIN / "src/kindle_util.c")],
                check=True,
            )
            subprocess.run([str(harness)], check=True)


if __name__ == "__main__":
    unittest.main()