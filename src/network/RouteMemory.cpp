#include "RouteMemory.h"

// clang-format off
// <HalStorage.h> is the Arduino/SdFat chain, and its macros collide with other
// headers that reach it first -- the same ordering hazard network/DownloadProbe.cpp
// and OtaUpdater.cpp pin with a comment of their own. Keep it above Logging.h.
#include <HalStorage.h>
#include <Logging.h>
// clang-format on

#include <ctime>

namespace route_memory {
namespace {

// One static POD, no allocator: ESP32-C3 compiles this shared file with ~380KB of RAM
// and no PSRAM, and the entire state is 48 route bytes plus two counters. Nothing here
// allocates on the heap at all, so there is nothing to leak across activity lifetimes.
Memory g_memory;
bool g_loaded = false;

// A real wall clock or 0. Font work deliberately suspends SNTP (see TimeSyncPause in
// src/FontExtras.cpp), so "no clock" is the normal case, not an error: 0 means the
// record carries no timestamp and the TTL is simply not evaluated.
uint32_t nowEpoch() {
  const time_t now = time(nullptr);
  if (now < static_cast<time_t>(kEpochSanity)) return 0u;
  return static_cast<uint32_t>(now);
}

bool readRecord(Memory& out) {
  std::string text;
  if (!Storage.readFileToString("ROUTE", kFilePath, kMaxRecordBytes + 1, text)) return false;
  return parse(text.data(), text.size(), out);
}

// Written straight over the previous record rather than tmp+rename, and that is a
// decision rather than an omission: this value's worst-case corruption is one extra
// probe, because parse() fails closed and an unreadable record means "no memory". A
// staged rename would need a temp path, a directory guarantee and the publish helper,
// and would buy a guarantee this module does not need. The installed-pack ledger in
// src/FontExtras.cpp *is* rename-published; that one cannot be re-derived.
bool writeRecord(const Memory& memory) {
  char record[kMaxRecordBytes + 1] = {};
  if (!serialize(memory, record, sizeof(record))) return false;
  if (!Storage.ensureDirectoryExists(kStateDir)) {
    LOG_ERR("ROUTE", "cannot create %s", kStateDir);
    return false;
  }
  const size_t length = std::strlen(record);
  HalFile file;
  if (!Storage.openFileForWrite("ROUTE", kFilePath, file)) {
    LOG_ERR("ROUTE", "cannot open %s for write", kFilePath);
    return false;
  }
  const size_t written = file.write(reinterpret_cast<const uint8_t*>(record), length);
  file.close();
  if (written != length) {
    LOG_ERR("ROUTE", "short write to %s (%u of %u)", kFilePath, static_cast<unsigned>(written),
            static_cast<unsigned>(length));
    return false;
  }
  LOG_INF("ROUTE", "remembered %s (failures %u)", memory.route, static_cast<unsigned>(memory.failures));
  return true;
}

}  // namespace

void load() {
  if (g_loaded) return;
  g_loaded = true;
  Memory disk;
  if (readRecord(disk)) {
    g_memory = disk;
    LOG_INF("ROUTE", "loaded remembered route %s", g_memory.route);
  } else {
    g_memory = Memory{};
  }
}

void reload() {
  g_loaded = false;
  g_memory = Memory{};
  load();
}

const char* route() {
  load();
  if (!usable(g_memory, nowEpoch(), clockLooksSet(nowEpoch()))) return nullptr;
  return g_memory.route;
}

bool route(char* out, const size_t cap) {
  if (out == nullptr || cap == 0) return false;
  out[0] = '\0';
  const char* remembered = route();
  if (remembered == nullptr) return false;
  const size_t length = std::strlen(remembered);
  if (length >= cap) return false;
  std::memcpy(out, remembered, length + 1);
  return true;
}

bool noteSuccess(const char* routePrefix) {
  load();
  // Validated before the cache is touched, not only before the card is: a caller that
  // hands a full URL where a prefix belongs must not get every remaining download of this
  // session routed through it just because serialize() would have refused the file.
  const char* wanted = (routePrefix == nullptr || routePrefix[0] == '\0') ? kDirectRoute : routePrefix;
  if (!routeLooksValid(wanted)) {
    LOG_ERR("ROUTE", "refused to remember %s: not a bare https://host/ prefix", wanted);
    return false;
  }
  bool changed = false;
  const Memory next = onSuccess(g_memory, wanted, nowEpoch(), changed);
  g_memory = next;
  if (!changed) return true;  // same route, already counted clean: no SD traffic
  return writeRecord(g_memory);
}

void noteFailure() {
  load();
  // Nothing remembered means nothing to count. Writing a failures=1 record with no route
  // would be a file this module's own parser rejects anyway.
  if (!g_memory.known) return;
  g_memory = onFailure(g_memory);
  // The count is written *before* the RAM record is dropped, including the write that
  // evicts. Persisting the evicting failure is the whole point: a card that says
  // "this route failed twice" must still say that after a reboot, or every boot pays two
  // more attempts on a mirror that is simply gone.
  if (!writeRecord(g_memory)) {
    LOG_ERR("ROUTE", "failure count for %s not persisted", g_memory.route);
  }
  if (!usable(g_memory, nowEpoch(), clockLooksSet(nowEpoch()))) {
    LOG_ERR("ROUTE", "forgetting %s after %u consecutive failures", g_memory.route,
            static_cast<unsigned>(g_memory.failures));
    // RAM only: the file already carries the verdict, and deleting it is another SD write
    // on a path that is failing. The next route() in this session returns nullptr, so the
    // rest of this boot re-probes.
    g_memory = Memory{};
  }
}

void clear() {
  g_loaded = true;
  g_memory = Memory{};
  if (Storage.exists(kFilePath)) Storage.remove(kFilePath);
}

}  // namespace route_memory
