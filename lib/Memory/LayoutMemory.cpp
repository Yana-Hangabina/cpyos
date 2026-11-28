#include "LayoutMemory.h"

#include <new>

#if defined(__has_include)
#if __has_include(<esp_heap_caps.h>)
#include <esp_heap_caps.h>
#define LAYOUT_MEM_HAS_CAPS 1
#endif
#endif

// One definition for every target, so the pool decision cannot vary with which
// component compiled the caller (metalio_plus sets BOARD_HAS_PSRAM per component,
// and main only reaches this header through Section.h).
namespace layout_mem {
namespace {

const Backend* g_backend = nullptr;
Stats g_stats;

#if defined(LAYOUT_MEM_HAS_CAPS)
void* capsAlloc(const size_t bytes, const uint32_t caps) {
  // 16-byte alignment keeps every STL element type usable without a second,
  // differently-aligned path (the largest alignment here is 8 on xtensa/riscv32).
  return heap_caps_aligned_alloc(16, bytes, caps);
}
#endif

}  // namespace

void setBackendForTest(const Backend* backend) { g_backend = backend; }
const Backend* backendForTest() { return g_backend; }

Stats stats() { return g_stats; }
void resetStats() { g_stats = Stats{}; }

bool psramPoolAvailable() {
#if defined(LAYOUT_MEM_HAS_CAPS)
  // A function-local static: one probe per boot, thread-safe initialisation.
  // PSRAM is initialised at boot (CONFIG_SPIRAM_BOOT_INIT), so layout never races
  // its registration; a target without the part reports 0 and takes the internal
  // path below.
  static const bool available = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
  return available;
#else
  // Host harnesses without a caps header (the bounded and backend-driven builds)
  // report no pool; the runtime build supplies a caps stub that reports one.
  return false;
#endif
}

size_t poolFreeBytes() {
#if defined(LAYOUT_MEM_HAS_CAPS)
  if (psramPoolAvailable()) return heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  return heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
#else
  return 0;
#endif
}

bool unboundedLayoutEnabled() {
#if defined(CROSSPOINT_LAYOUT_UNBOUNDED)
  return true;
#else
  return psramPoolAvailable();
#endif
}

void* allocate(const size_t bytes) {
  if (bytes == 0) return nullptr;
  if (g_backend != nullptr) {
    void* p = g_backend->alloc(bytes);
    if (p != nullptr) {
      ++g_stats.backendAllocs;
      g_stats.backendBytes += bytes;
    } else {
      ++g_stats.refusals;
    }
    return p;
  }
#if defined(LAYOUT_MEM_HAS_CAPS)
  if (psramPoolAvailable()) {
    if (void* p = capsAlloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) {
      ++g_stats.psramAllocs;
      g_stats.psramBytes += bytes;
      return p;
    }
    // PSRAM is populated but refused this request: internal is the fallback, and
    // it is counted separately so a test can prove the fallback happened.
  }
  if (void* p = capsAlloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) {
    ++g_stats.internalAllocs;
    g_stats.internalBytes += bytes;
    return p;
  }
  ++g_stats.refusals;
  return nullptr;
#else
  void* p = ::operator new(bytes, std::nothrow);
  if (p == nullptr) {
    ++g_stats.refusals;
    return nullptr;
  }
  ++g_stats.internalAllocs;
  g_stats.internalBytes += bytes;
  return p;
#endif
}

void deallocate(void* p) noexcept {
  if (p == nullptr) return;
  if (g_backend != nullptr) {
    // The backend must still be the one that allocated p: this hook exists for
    // host tests, which install it for the whole test case.
    g_backend->free(p);
    return;
  }
#if defined(LAYOUT_MEM_HAS_CAPS)
  heap_caps_free(p);
#else
  ::operator delete(p);
#endif
}

}  // namespace layout_mem