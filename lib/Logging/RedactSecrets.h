#pragma once

#include <cctype>
#include <cstddef>
#include <cstring>

// One rule, one owner: a log line that carries a credential must not leave the
// device. Two behaviours, one keyword list:
//
//   credentialBearing()  the line is dropped by logPrintf, so the USB console,
//                        the RTC ring and the SD mirror all lose it at once.
//   maskValues()         used by the Metalio SD mirror for the ESP_LOG stream
//                        (which does not pass through logPrintf); it keeps the
//                        line so the card copy stays readable, and stars the
//                        value out.
//
// The match is "keyword immediately followed by '=' or ':'" rather than the bare
// word. `cookies=7` is a useful count (the 's' breaks the match), a bare "token"
// in prose is not a secret, and a false drop costs one diagnostic line while a
// miss leaks a password.
//
// Why the serial path needed this at all: the SD copy used to be the only sink
// that redacted, so the console could still print `loginpass=`, `token=` and
// cookie headers. The shared HTTP debug lines carry exactly those.
namespace log_redact {

inline const char* const kKeys[] = {
    "sid",       "token",          "loginname", "loginpass", "password",    "passwd",
    "pwd",       "checkdevicecode", "authkey",  "cookie",    "set-cookie",  "authorization",
    "secret",    "api_key",        "apikey",    "signature",   "ssid",
};

inline bool iequalsAt(const char* s, const char* keyword) {
  while (*keyword) {
    if (*s == '\0') return false;
    const auto a = static_cast<unsigned char>(*s);
    const auto b = static_cast<unsigned char>(*keyword);
    if (std::tolower(a) != std::tolower(b)) return false;
    ++s;
    ++keyword;
  }
  return true;
}

inline bool boundaryBefore(const char* line, const char* at) {
  if (at == line) return true;
  const auto prev = static_cast<unsigned char>(*(at - 1));
  return !(std::isalnum(prev) || prev == '_');
}

inline bool credentialBearing(const char* line) {
  if (line == nullptr) return false;
  if (std::strstr(line, "PRIVATE KEY") != nullptr) return true;
  for (const char* p = line; *p; ++p) {
    if (!boundaryBefore(line, p)) continue;
    for (const char* key : kKeys) {
      if (!iequalsAt(p, key)) continue;
      const char* q = p + std::strlen(key);
      while (*q == ' ' || *q == '\t') ++q;
      if (*q == '=' || *q == ':') return true;
    }
  }
  return false;
}

// Star out the value after `key=` (and after `key: `), leaving the rest of the
// line intact. Values end at the usual separators so a query string keeps its
// other parameters.
inline void maskValues(char* line) {
  if (line == nullptr) return;
  char* p = line;
  while (*p) {
    bool matched = false;
    if (boundaryBefore(line, p)) {
      for (const char* key : kKeys) {
        if (!iequalsAt(p, key)) continue;
        char* after = p + std::strlen(key);
        while (*after == ' ' || *after == '"' || *after == '\'') ++after;
        if (*after != '=' && *after != ':') continue;
        char* v = after + 1;
        while (*v == ' ' || *v == '"' || *v == '\'') ++v;
        char* end = v;
        while (*end && *end != '&' && *end != ' ' && *end != '\t' && *end != '"' && *end != '\'' &&
               *end != ';' && *end != '\r' && *end != '\n') {
          ++end;
        }
        for (char* q = v; q < end; ++q) *q = '*';
        p = end;
        matched = true;
        break;
      }
    }
    if (!matched && *p) ++p;
    if (matched && *p == '\0') break;
  }
}

}  // namespace log_redact