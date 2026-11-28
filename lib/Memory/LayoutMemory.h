#pragma once

#include <cstddef>
#include <cstdint>

// Layout working-set memory.
//
// The reader's line layout used to keep the whole pending text block in the
// scarce internal heap (word handles, per-word style/boundary arrays, measured
// widths, the DP workspace and the word-text arena), and a content threshold
// (ChapterHtmlSlimParser's soft flush) existed only to bound that block. On a
// device with PSRAM the same state costs nothing that matters: ~24 B/word in a
// pool with megabytes free. Keeping it internal bought no quality -- the soft
// flush truncates the optimal line-break search at its boundary -- and spent the
// headroom Wi-Fi and image decode need.
//
// So the pool is a policy, not a per-callsite decision:
//   * PSRAM present (readpico, e4plus): PSRAM first, internal only when PSRAM
//     refuses. The content threshold is disabled, so a paragraph is laid out
//     exactly however long it is (unboundedLayoutEnabled()).
//   * No PSRAM (C3): internal, and the existing bounded window stays.
//   * Host tests: an injectable backend, so routing, refusal and fallback are
//     asserted without a device.
//
// The implementation is a single non-inline definition (LayoutMemory.cpp), not a
// header-only body. metalio_plus defines BOARD_HAS_PSRAM per component, and not
// every component that reaches this header can even see esp_heap_caps.h (main
// reaches it only through Section.h). An inline body whose availability or
// defines differed per translation unit would give the linker several different
// definitions to choose from -- the same class of silent wrong-pool bug this
// module exists to remove. One definition also means "is there PSRAM" is answered
// at runtime (heap_caps_get_total_size), never by which component compiled the
// caller.
namespace layout_mem {

// Test/bench backend. Production code leaves this null.
struct Backend {
  void* (*alloc)(size_t bytes);
  void (*free)(void* p);
};

void setBackendForTest(const Backend* backend);
const Backend* backendForTest();

struct Stats {
  size_t psramBytes = 0;
  size_t internalBytes = 0;
  size_t psramAllocs = 0;
  size_t internalAllocs = 0;
  size_t backendAllocs = 0;
  size_t backendBytes = 0;
  size_t refusals = 0;  // both pools refused
};

Stats stats();
void resetStats();

// True when the PSRAM heap is populated in this boot. Runtime, not compile time.
bool psramPoolAvailable();

// Free bytes in the pool the layout working set would use (PSRAM when present,
// internal otherwise); 0 when the build has no heap-caps API (host harnesses
// without a caps stub). Used only as a resource guard, never as a content rule.
size_t poolFreeBytes();

// The parser's soft-flush decision: true when the layout working set does not
// need the internal pool, i.e. PSRAM is available. CROSSPOINT_LAYOUT_UNBOUNDED
// is the host-test override that pins both builds.
bool unboundedLayoutEnabled();

// Nothrow. PSRAM first when the pool exists, then internal; nullptr when both
// refuse (the caller reports it).
void* allocate(size_t bytes);
void deallocate(void* p) noexcept;

// RAII block from allocate(). Move-only; nothrow everywhere.
class Buffer {
 public:
  Buffer() = default;
  explicit Buffer(const size_t bytes) : ptr_(bytes ? allocate(bytes) : nullptr), size_(ptr_ ? bytes : 0) {}
  ~Buffer() { reset(); }
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
  Buffer(Buffer&& other) noexcept : ptr_(other.ptr_), size_(other.size_) {
    other.ptr_ = nullptr;
    other.size_ = 0;
  }
  Buffer& operator=(Buffer&& other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      size_ = other.size_;
      other.ptr_ = nullptr;
      other.size_ = 0;
    }
    return *this;
  }
  void reset() noexcept {
    if (ptr_ != nullptr) deallocate(ptr_);
    ptr_ = nullptr;
    size_ = 0;
  }
  void* get() const { return ptr_; }
  size_t size() const { return size_; }
  explicit operator bool() const { return ptr_ != nullptr; }

 private:
  void* ptr_ = nullptr;
  size_t size_ = 0;
};

// STL allocator over the same policy. Containers that hold the layout working
// set use it so "which pool" is decided in one place.
template <typename T>
struct Allocator {
  using value_type = T;

  Allocator() = default;
  template <typename U>
  Allocator(const Allocator<U>&) noexcept {}

  T* allocate(const size_t n) {
    // Qualified on purpose: the member name would otherwise hide the namespace
    // function and recurse into itself.
    return static_cast<T*>(::layout_mem::allocate(n * sizeof(T)));
  }
  void deallocate(T* p, const size_t) noexcept { ::layout_mem::deallocate(p); }
};

template <typename T, typename U>
bool operator==(const Allocator<T>&, const Allocator<U>&) noexcept {
  return true;
}
template <typename T, typename U>
bool operator!=(const Allocator<T>&, const Allocator<U>&) noexcept {
  return false;
}

}  // namespace layout_mem