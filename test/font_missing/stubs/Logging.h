#pragma once

// Host-test stub. The suite asserts that reportMissingCodepoint() still emits its
// diagnostic line, so this stub records the calls instead of discarding them.
#include <cstdio>
#include <cstring>

struct FontMissingLogEntry {
  char module[8] = {};
  char message[160] = {};
};

inline FontMissingLogEntry g_fontMissingLog[16];
inline int g_fontMissingLogCount = 0;

template <typename... Args>
inline void fontMissingTestLog(const char* module, const char* format, Args... args) {
  if (g_fontMissingLogCount >= 16) return;
  FontMissingLogEntry& entry = g_fontMissingLog[g_fontMissingLogCount++];
  std::snprintf(entry.module, sizeof(entry.module), "%s", module);
  std::snprintf(entry.message, sizeof(entry.message), format, args...);
}

#define LOG_ERR(module, ...) fontMissingTestLog(module, __VA_ARGS__)
#define LOG_INF(module, ...) fontMissingTestLog(module, __VA_ARGS__)
#define LOG_DBG(module, ...) fontMissingTestLog(module, __VA_ARGS__)
