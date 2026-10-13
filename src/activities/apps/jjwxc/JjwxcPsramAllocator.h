#pragma once

#include <Memory.h>

#include <cstddef>
#include <memory>

#if defined(BOARD_HAS_PSRAM) && defined(CROSSPOINT_MEMORY_HAS_HEAP_CAPS)
#include <esp_heap_caps.h>
#endif

namespace jjwxc {

// STL allocator that places a container's storage in PSRAM.
//
// The catalogue containers are the reason this exists: a 1500-chapter list of
// 144-byte ChapterEntry is 216 KB, and internal RAM has only ~106 KB free after
// boot (with 45 KB of it needing to stay contiguous for display DMA). Under
// -fno-exceptions a failed allocation is not a null return but abort(), so an
// ordinary std::vector here turns a long novel into a device reboot.
//
// Only use this for containers of trivially copyable elements. A
// std::vector<std::string> would still allocate each string's buffer internally,
// which defeats the purpose.
template <typename T>
struct PsramAllocator {
  using value_type = T;

  PsramAllocator() = default;
  template <typename U>
  PsramAllocator(const PsramAllocator<U>&) noexcept {}

  T* allocate(const size_t n) {
#if defined(BOARD_HAS_PSRAM) && defined(CROSSPOINT_MEMORY_HAS_HEAP_CAPS)
    void* p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    void* p = ::operator new(n * sizeof(T), std::nothrow);
#endif
    // allocate() is not allowed to return null: std::vector would call
    // std::__throw_bad_alloc, which aborts under -fno-exceptions anyway. Callers
    // must gate growth on psramHasHeadroom() first so this stays unreachable.
    if (!p) return nullptr;
    return static_cast<T*>(p);
  }

  void deallocate(T* p, size_t) noexcept {
#if defined(BOARD_HAS_PSRAM) && defined(CROSSPOINT_MEMORY_HAS_HEAP_CAPS)
    heap_caps_free(p);
#else
    ::operator delete(p);
#endif
  }
};

template <typename T, typename U>
bool operator==(const PsramAllocator<T>&, const PsramAllocator<U>&) noexcept {
  return true;
}
template <typename T, typename U>
bool operator!=(const PsramAllocator<T>&, const PsramAllocator<U>&) noexcept {
  return false;
}

}  // namespace jjwxc
