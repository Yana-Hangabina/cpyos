"""Run the production TLS guard with internal-only and PSRAM-backed heaps."""
import sys
from pathlib import Path
import re
import unittest

# The sibling helper lives next to this file. Importing it by name only works when
# scripts/tests is on sys.path, which `python3 -m unittest scripts.tests.X` does not do --
# that made this suite "fail" with an ImportError for anyone running it the documented way.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_reading_ui_regressions import method, run_cpp  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]


class TlsMemoryPreflightTest(unittest.TestCase):
    def test_allocator_capacity_and_boundaries(self):
        source = (ROOT / 'src/network/HttpDownloader.cpp').read_text()
        header = (ROOT / 'src/network/HttpDownloader.h').read_text()
        constants = '\n'.join(re.findall(r'  static constexpr uint32_t MIN_TLS_.*?;', header))
        run_cpp(r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
template <typename... Args> void logError(Args...) {}
#define LOG_ERR(...) logError(__VA_ARGS__)
struct HalMemory {
 struct HeapStats { size_t freeBytes, totalBytes, minFreeBytes, largestBlockBytes; };
 static inline HeapStats available{}, internal{}, psram{};
 static HeapStats getDefaultHeap() { return available; }
 static HeapStats getInternalHeap() { return internal; }
 static HeapStats getPsramHeap() { return psram; }
};
struct HttpDownloader {
''' + constants + r'''
 static bool hasMemoryForTls();
};
''' + method(source, 'bool HttpDownloader::hasMemoryForTls()') + r'''
int main() {
 HalMemory::internal = {30411, 287611, 0, 7156};
 HalMemory::psram = {6252576, 8373520, 0, 6160372};
 HalMemory::available = {6282987, 8661131, 0, 6160372};
 assert(HttpDownloader::hasMemoryForTls());
 // Even reported PSRAM must not bypass insufficient default-capability memory.
 HalMemory::available = {39999, 100000, 0, 20000};
 assert(!HttpDownloader::hasMemoryForTls());
 HalMemory::available = {40000, 100000, 0, 19999};
 assert(!HttpDownloader::hasMemoryForTls());
 HalMemory::available = {40000, 100000, 0, 20000};
 assert(HttpDownloader::hasMemoryForTls());
 // No PSRAM: identical thresholds, and insufficient internal memory stays blocked.
 HalMemory::psram = {};
 HalMemory::available = HalMemory::internal;
 assert(!HttpDownloader::hasMemoryForTls());
 HalMemory::available = HalMemory::internal = {40000, 100000, 0, 20000};
 assert(HttpDownloader::hasMemoryForTls());
}
''')

    def test_callers_use_shared_guard(self):
        for name in ('settings/FontDownloadActivity.cpp', 'CatalogActivity.cpp'):
            source = (ROOT / 'src/activities' / name).read_text()
            self.assertIn('if (!HttpDownloader::hasMemoryForTls())', source)
            self.assertNotIn('HttpDownloader::MIN_TLS_', source)
        opds = (ROOT / 'src/activities/browser/OpdsBookBrowserActivity.cpp').read_text()
        # What matters is that OPDS goes through the shared wrapper (CatalogActivity::downloadFile,
        # which releases font caches and applies the TLS heap floor) instead of reading the
        # constants itself. The call gained a fifth argument for custom auth headers, and pinning
        # the exact argument list made this check red for a change it was never about, so the
        # assertion stops at the arguments that identify the call.
        self.assertRegex(opds, r'downloadFile\(downloadUrl, filename, server\.username, server\.password[,)]')
        self.assertNotIn('HttpDownloader::MIN_TLS_', opds)


if __name__ == '__main__':
    unittest.main()
