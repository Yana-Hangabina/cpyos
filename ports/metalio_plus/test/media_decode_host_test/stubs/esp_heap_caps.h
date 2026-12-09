#pragma once
#include <cstdlib>
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
static inline void* heap_caps_malloc(size_t n, int) { return std::malloc(n); }
static inline void heap_caps_free(void* p) { std::free(p); }
