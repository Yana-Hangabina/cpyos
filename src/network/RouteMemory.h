#pragma once

// Who remembers which download route worked.
//
// The problem this owns: src/FontExtras.cpp held the answer in a RAM string
// (`g_preferredMirror`, FontExtras.cpp:45) and cleared it on entry
// (FontExtras.cpp:267), so *every boot paid full route discovery again* -- and after
// the 2026-12-04 probe rework that cost is one bounded 2.5 s window instead of four
// TLS handshakes, but it is still a window spent re-learning something the device
// learned two minutes ago. A route on the same AP does not change between boots.
//
// One owner for the policy: TTL, the consecutive-failure eviction, the on-disk shape
// and its fail-closed parse are all below, and no caller gets to reimplement any of
// them. The mirror *list* stays owned by CrossMuxEndpoints; this module stores an
// opaque prefix and never interprets it as a member of that list, so the two can
// change without the remembered route becoming a dangling reference.
//
// Trust note, stated because the file is attacker-writable in principle: the stored
// value wraps a URL that came from a manifest the device trusts, and every pack is
// SHA-256-verified after download. A tampered record can therefore slow a download
// down or make it fail, not change what lands on the card.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace route_memory {

// Owned by this module, not borrowed from font-extras: OTA and any later bulk
// download also want a remembered route, and a file under /.crosspoint/font_extras
// would make the network layer depend on a feature that is only one of its users.
inline constexpr const char* kStateDir = "/.crosspoint/routes";
inline constexpr const char* kFilePath = "/.crosspoint/routes/v1.txt";
// One record, tab-separated, exact arity, and a magic first field -- the same
// fail-closed convention as the FEXT1 manifest (src/FontExtrasFormat.cpp): an
// unexpected column count is a rejection, not a warning.
inline constexpr const char* kRecordMagic = "route-v1";
inline constexpr size_t kMaxRouteBytes = 47;   // "https://" + authority + "/"; prefixes are short by construction
inline constexpr size_t kMaxRecordBytes = 128;  // magic + route + two decimal fields, with slack
// A route older than this is re-probed even if it never failed: mirrors appear and
// disappear, and the cheapest defence is to ask again once a week.
inline constexpr uint32_t kTtlSeconds = 7u * 24u * 3600u;
// Consecutive failures on the remembered route before it is dropped and the whole
// list is probed again. Two, not one: a single failure is routinely a transient
// server error, and forgetting on the first one would put us back to paying the
// probe every flaky download.
inline constexpr uint16_t kForgetAfterFailures = 2;
// Times below this are "the clock was never set", not a real timestamp. Font work
// explicitly suspends SNTP (FontExtras.cpp:TimeSyncPause), so an unset clock is the
// normal case and must not read as an expired route.
inline constexpr uint32_t kEpochSanity = 1700000000u;  // 2023-09-15
// The stored value for "direct GitHub was fastest". "-" for the same reason the
// manifest uses it for an emoji pack's family: an empty field makes a column count
// ambiguous to a human reading the file, which is the only file format here.
inline constexpr const char* kDirectRoute = "-";

// Upper bound accepted for the failures field. The field is only ever written 0..2 by
// onFailure(), so anything larger is corruption, and a parse that clamps instead of
// rejecting would be reading a record this module never produced.
inline constexpr uint32_t kMaxFailuresField = 9u;

struct Memory {
  char route[kMaxRouteBytes + 1] = "-";
  uint32_t savedAt = 0;   // epoch seconds; 0 = written with no clock
  uint16_t failures = 0;  // consecutive failures *on this route*
  bool known = false;     // a record was read or written this session
};

// --- pure policy, inline so the host test compiles the shipped code -------------

// True when `now` is a real wall-clock reading rather than pre-1970 drift.
inline bool clockLooksSet(const uint32_t now) { return now >= kEpochSanity; }

// Should this record still be trusted? `clockValid` is false when the device has no
// wall clock at all, in which case the TTL cannot be evaluated and the failure count
// alone decides -- deliberately permissive: an unverifiable-but-not-failed route beats
// spending the probe budget, and a route that fails twice is gone regardless.
inline bool usable(const Memory& memory, const uint32_t now, const bool clockValid) {
  if (!memory.known) return false;
  if (memory.failures >= kForgetAfterFailures) return false;
  if (memory.savedAt == 0) return true;
  if (!clockValid) return true;
  if (now < memory.savedAt) return true;  // clock stepped backwards; not the route's fault
  return (now - memory.savedAt) <= kTtlSeconds;
}

// A successful download through `route` ("-" for direct). Resets the failure count:
// the counter means *consecutive*, which is what distinguishes a flaky moment from a
// dead mirror. Saves only when something actually changed, so an install of four packs
// costs one small SD write rather than four.
//
// The timestamp is only rewritten when this call has a clock. Overwriting a real
// "when did we learn this" with 0 because SNTP happens to be paused would throw the
// TTL away for good; keeping the older stamp is the conservative reading -- and if the
// clock never arrives, usable() falls back to the failure counter, which is the half of
// the policy that does not need a clock at all.
inline Memory onSuccess(const Memory& current, const char* route, const uint32_t now, bool& changed) {
  Memory next;
  next.known = true;
  next.failures = 0;
  next.savedAt = clockLooksSet(now) ? now : current.savedAt;
  const char* want = (route == nullptr || *route == '\0') ? kDirectRoute : route;
  size_t i = 0;
  for (; i < kMaxRouteBytes && want[i] != '\0'; ++i) next.route[i] = want[i];
  next.route[i] = '\0';
  changed = (!current.known || current.failures != 0 || current.savedAt != next.savedAt ||
             std::strncmp(current.route, next.route, sizeof(next.route)) != 0);
  return next;
}

// One failed attempt on the remembered route. Saturates instead of wrapping, because a
// uint16_t that rolls over would resurrect a route the policy has already given up on.
inline Memory onFailure(const Memory& current) {
  Memory next = current;
  if (next.failures < kForgetAfterFailures) ++next.failures;
  return next;
}

// Emit the on-disk record. Returns false (and writes nothing) when the route does not
// fit or the memory is not `known` -- a half-written record is worse than no record.
//
// Both this and parse() are inline for the same reason as the comparator in
// DownloadProbe.h: the .cpp that writes the SD card cannot be compiled off-target, and
// a transcription of the format in the test would let the writer and the reader drift
// together while both stayed green.
inline bool routeLooksValid(const char* route) {
  if (route == nullptr || route[0] == '\0') return false;
  if (std::strcmp(route, kDirectRoute) == 0) return true;
  static const char kScheme[] = "https://";
  const size_t scheme = sizeof(kScheme) - 1;
  if (std::strncmp(route, kScheme, scheme) != 0) return false;
  const size_t length = std::strlen(route);
  if (length > kMaxRouteBytes) return false;
  // https://authority/  -- exactly one trailing slash, and nothing in the authority
  // that could smuggle a path, a port or a userinfo section into the prefix.
  if (route[length - 1] != '/') return false;
  size_t seen = 0;
  for (size_t i = scheme; i + 1 < length; ++i) {
    const char c = route[i];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                    c == '-';
    if (!ok) return false;
    ++seen;
  }
  return seen > 0;
}

inline size_t writeDecimal(const uint32_t value, char* dst) {
  char tmp[12];
  size_t n = 0;
  uint32_t rest = value;
  do {
    tmp[n++] = static_cast<char>('0' + (rest % 10u));
    rest /= 10u;
  } while (rest != 0u);
  size_t out = 0;
  while (n > 0) dst[out++] = tmp[--n];
  dst[out] = '\0';
  return out;
}

// Reads a decimal field; false on anything but digits (so "12x" and "" both reject) and
// on overflow past `max`, which keeps a corrupt file from becoming 4 billion failures.
inline bool readDecimal(const char* text, const size_t len, const uint32_t max, uint32_t& out) {
  if (len == 0) return false;
  uint32_t value = 0;
  for (size_t i = 0; i < len; ++i) {
    if (text[i] < '0' || text[i] > '9') return false;
    const uint32_t digit = static_cast<uint32_t>(text[i] - '0');
    if (value > (max - digit) / 10u) return false;
    value = value * 10u + digit;
  }
  out = value;
  return true;
}

inline bool serialize(const Memory& memory, char* out, const size_t cap) {
  if (out == nullptr || cap == 0 || !memory.known) return false;
  if (!routeLooksValid(memory.route)) return false;
  const size_t magicLen = std::strlen(kRecordMagic);
  const size_t routeLen = std::strlen(memory.route);
  char savedAt[12] = {};
  char failures[12] = {};
  const size_t savedLen = writeDecimal(memory.savedAt, savedAt);
  const size_t failLen = writeDecimal(memory.failures, failures);
  const size_t total = magicLen + 1 + routeLen + 1 + savedLen + 1 + failLen;
  if (total + 1 > cap || total > kMaxRecordBytes) return false;
  size_t at = 0;
  std::memcpy(out + at, kRecordMagic, magicLen);
  at += magicLen;
  out[at++] = '\t';
  std::memcpy(out + at, memory.route, routeLen);
  at += routeLen;
  out[at++] = '\t';
  std::memcpy(out + at, savedAt, savedLen);
  at += savedLen;
  out[at++] = '\t';
  std::memcpy(out + at, failures, failLen);
  at += failLen;
  out[at] = '\n';  // a line, so a terminal/cat reader cannot merge it with the next write
  if (at + 1 < cap) out[at + 1] = '\0';
  return true;
}

// Parse it back, fail-closed: exact arity, known magic, decimal fields, and a route
// that is either "-" or a bare "https://authority/" with no path, userinfo or
// whitespace. Anything else yields known=false, i.e. "re-probe", never "guess".
inline bool parse(const char* text, const size_t len, Memory& out) {
  out = Memory{};
  if (text == nullptr || len == 0 || len > kMaxRecordBytes) return false;
  // The record is one line: a trailing newline is allowed, anything after it is not.
  const size_t end = (text[len - 1] == '\n') ? (len - 1) : len;
  for (size_t i = end; i < len; ++i) {
    if (text[i] != '\n') return false;
  }
  size_t bounds[4] = {0, 0, 0, 0};
  size_t fields = 1;
  for (size_t i = 0; i < end; ++i) {
    const char c = text[i];
    if (c == '\t') {
      if (fields >= 4) return false;
      bounds[fields++] = i + 1;
      continue;
    }
    if (c <= 0x20 || c == 0x7F) return false;
  }
  if (fields != 4) return false;
  const size_t ends[4] = {
      (bounds[1] == 0) ? end : bounds[1] - 1,
      (bounds[2] == 0) ? end : bounds[2] - 1,
      (bounds[3] == 0) ? end : bounds[3] - 1,
      end,
  };
  const size_t magicLen = std::strlen(kRecordMagic);
  if (ends[0] - bounds[0] != magicLen || std::strncmp(text + bounds[0], kRecordMagic, magicLen) != 0) return false;
  const size_t routeLen = ends[1] - bounds[1];
  if (routeLen == 0 || routeLen > kMaxRouteBytes) return false;
  char route[kMaxRouteBytes + 1] = {};
  std::memcpy(route, text + bounds[1], routeLen);
  route[routeLen] = '\0';
  if (!routeLooksValid(route)) return false;
  uint32_t savedAt = 0;
  uint32_t failures = 0;
  if (!readDecimal(text + bounds[2], ends[2] - bounds[2], UINT32_MAX, savedAt)) return false;
  if (!readDecimal(text + bounds[3], ends[3] - bounds[3], kMaxFailuresField, failures)) return false;
  if (savedAt != 0 && !clockLooksSet(savedAt)) savedAt = 0;  // written before the clock was set
  std::memcpy(out.route, route, routeLen + 1);
  out.savedAt = savedAt;
  out.failures = static_cast<uint16_t>(failures);
  out.known = true;
  return true;
}

// --- device layer --------------------------------------------------------------
//
// Threading and media, both load-bearing:
//   * load()/save() touch the SD card. Call them on a task that is allowed to write
//     SD -- the font worker is the intended caller. Never from a PSRAM-stack task,
//     because writing flash suspends the cache that the task's own stack lives in.
//   * Nothing here allocates: the record is one static POD.

// Reads the file once per session and caches it. Idempotent and cheap after the first
// call, which is what lets route() be "load on read" without a caller protocol.
void load();

// Drops the cache and reads again. The public counterpart to load(), needed for two
// real cases: the card changed behind this module's back (remount, or a repair over
// USB), and -- the reason it is in the header rather than only in the test -- a
// one-shot cache with no way back is a module whose persistence cannot be exercised.
void reload();

// The remembered route to try first, or nullptr when there is nothing usable (never
// loaded, evicted by failures, or past its TTL). On an eviction the record is dropped
// from RAM so the rest of the session re-probes; the file is left alone -- a stale
// file costs one read, deleting it costs an SD write on a path that is often failing.
const char* route();

// Same answer as route(), copied into the caller's buffer; false when nothing usable.
bool route(char* out, size_t cap);

// Record that `routePrefix` ("-" or "" for direct) just worked. Updates RAM and, when
// the record changed, writes the file. Returns false if the write failed -- the RAM
// state is still updated, because a card that refuses a 100-byte file should not make
// this session re-probe on every download.
bool noteSuccess(const char* routePrefix);

// Record a failure of the remembered route; evicts once kForgetAfterFailures is reached.
void noteFailure();

// Forget completely (RAM and file). Used by the manifest-override path, where the
// previous network's answer is definitely not this network's answer.
void clear();

}  // namespace route_memory
