#pragma once
// Host-test stub. It routes the format string through snprintf(nullptr, 0, ...) rather
// than discarding it, so -Wformat still checks every LOG_* call in RouteMemory.cpp: a
// stub that swallows its arguments would let a %s/const char* mismatch ship.
#include <cstdio>

#define ROUTE_STUB_LOG(tag, fmt, ...)                        \
  do {                                                       \
    (void)sizeof(tag);                                       \
    std::snprintf(nullptr, 0, (fmt) __VA_OPT__(,)\
                  __VA_ARGS__);                              \
  } while (false)

#define LOG_INF(...) ROUTE_STUB_LOG(__VA_ARGS__)
#define LOG_ERR(...) ROUTE_STUB_LOG(__VA_ARGS__)
#define LOG_DBG(...) ROUTE_STUB_LOG(__VA_ARGS__)
#define LOG_WRN(...) ROUTE_STUB_LOG(__VA_ARGS__)
