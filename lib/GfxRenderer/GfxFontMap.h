#pragma once

// The renderer's font registry (fontMap / ttfFonts_ / sdCardFonts_ / ...) is
// bookkeeping: integer ids to face pointers and small routing tables. It holds
// no pixel data and nothing DMA touches, yet every node used to land in the
// ~90 KB internal heap -- the same pool the resident Wi-Fi driver, the TLS
// handshake and the panel's 45 KB contiguous DMA block compete for. On readpico
// the registry is ~2 KB across the aliases the system pack binds (7 UI roles +
// reader sizes + emoji + SD font), and at the Wi-Fi sheet's join the radio comes
// within 1.2 KB of its 12,288-byte target after the scan list; that is the
// margin the registry was eating, and the reason the join used to reclaim the
// UI faces (visible tofu) instead of just asking for a little more room.
//
// So the nodes move to PSRAM with the glyph arenas. std::map never reads a node
// while caches are off (its users are the render task and the font setup, and
// flash-writing jobs already cannot run PSRAM-stack work), so this adds no new
// cache-disabled window. Boards without PSRAM (C3) and the host/simulator get
// std::allocator unchanged -- the alias is literally std::map<K,V> there, which
// is also why the host unit tests keep compiling against their plain maps.

#include <cstddef>
#include <map>
#include <memory>
#include <utility>

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && defined(__has_include)
#if __has_include(<esp_heap_caps.h>)
#include <esp_heap_caps.h>
#define GFX_FONT_MAP_PSRAM 1
#endif
#endif

#ifdef GFX_FONT_MAP_PSRAM
template <typename T>
struct GfxFontMapAllocator {
  using value_type = T;

  GfxFontMapAllocator() = default;
  template <typename U>
  GfxFontMapAllocator(const GfxFontMapAllocator<U>&) noexcept {}

  T* allocate(const std::size_t n) {
    void* p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    // Like the jjwxc containers: std::map cannot take a null here (it would
    // hand it to std::__throw_bad_alloc, which aborts under -fno-exceptions),
    // and internal OOM aborts the same way, so the failure shape is unchanged.
    return static_cast<T*>(p);
  }
  void deallocate(T* p, std::size_t) noexcept { heap_caps_free(p); }

  template <typename U>
  bool operator==(const GfxFontMapAllocator<U>&) const noexcept {
    return true;
  }
  template <typename U>
  bool operator!=(const GfxFontMapAllocator<U>&) const noexcept {
    return false;
  }
};
#else
template <typename T>
using GfxFontMapAllocator = std::allocator<T>;
#endif

template <typename K, typename V>
using GfxFontMap = std::map<K, V, std::less<K>, GfxFontMapAllocator<std::pair<const K, V>>>;
