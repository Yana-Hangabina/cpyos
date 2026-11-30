#pragma once
// Host stand-in for IDF's esp_heap_caps.h, used only by the "runtime" build of
// test/layout_memory. It reports a populated PSRAM pool so the production
// runtime probe (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0) takes the
// PSRAM-first / unbounded path exactly as it does on e4plus, without any
// CROSSPOINT_LAYOUT_UNBOUNDED define. That is the property under test: the
// e4plus decision must not depend on a per-component compile-time macro.
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#ifndef MALLOC_CAP_SPIRAM
#define MALLOC_CAP_SPIRAM (1u << 10)
#endif
#ifndef MALLOC_CAP_INTERNAL
#define MALLOC_CAP_INTERNAL (1u << 11)
#endif
#ifndef MALLOC_CAP_8BIT
#define MALLOC_CAP_8BIT (1u << 2)
#endif

inline size_t heap_caps_get_total_size(const uint32_t caps) {
  return (caps & MALLOC_CAP_SPIRAM) != 0 ? 16u * 1024u * 1024u : 8u * 1024u * 1024u;
}
inline void* heap_caps_aligned_alloc(const size_t, const size_t size, const uint32_t) {
  return std::malloc(size);
}
inline void* heap_caps_malloc(const size_t size, const uint32_t) { return std::malloc(size); }
inline void* heap_caps_calloc(const size_t n, const size_t size, const uint32_t) {
  return std::calloc(n, size);
}
inline void* heap_caps_realloc(void* p, const size_t size, const uint32_t) {
  return std::realloc(p, size);
}
inline void heap_caps_free(void* p) { std::free(p); }
// A pool too small for a 5000-word block: the resource guard must bound it.
inline size_t heap_caps_get_free_size(const uint32_t) { return 64u * 1024u; }
inline size_t heap_caps_get_largest_free_block(const uint32_t) { return 4u * 1024u * 1024u; }
