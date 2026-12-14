#pragma once

// Host build: the firmware logger is not linked, so the tags collapse to
// nothing. Keep the variadic shape so call sites compile unchanged.
inline void testLogSink(const char*, const char*, ...) {}
#define LOG_ERR(...) testLogSink(__VA_ARGS__)
#define LOG_INF(...) testLogSink(__VA_ARGS__)
#define LOG_DBG(...) testLogSink(__VA_ARGS__)
#define LOG_WRN(...) testLogSink(__VA_ARGS__)