// Host-only definitions for the callback guard used by the layout sources.
//
// The production implementation records skips in the RTC fault ring (lib/Diagnostics),
// which a bare-g++ layout harness has no reason to pull in. The templates in
// InvokeCallback.h only need noteEmpty(), so a tiny counting stub keeps the harness
// dependency-free while still making a skipped callback visible to the test.
#include <InvokeCallback.h>

#include <cstddef>

namespace callbacks {
namespace {
size_t g_skipped = 0;
}

bool noteEmptyOnce(const char* tag) {
  (void)tag;
  return false;
}

void reportEmpty(const char* tag) {
  (void)tag;
  ++g_skipped;
}

void noteEmpty(const char* tag) { reportEmpty(tag); }

const char* siteTagAt(const size_t index) {
  (void)index;
  return "";
}

size_t skippedForTest() { return g_skipped; }

}  // namespace callbacks