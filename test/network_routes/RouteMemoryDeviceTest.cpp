// Host regression for the persistence half of route_memory: src/network/RouteMemory.cpp
// compiled as shipped, against the SD stub in stubs/HalStorage.h.
//
// This is the file the pure header test cannot replace. The header test proves the policy
// (what is usable, for how long); this one proves the policy actually reaches the card and
// comes back -- which is the whole deliverable, because the bug being fixed is that the
// answer was only ever in RAM (g_preferredMirror, src/FontExtras.cpp:45 and :267).
//
// A reboot is simulated with reload(). reload() is a production API (the card can change
// behind this module's back), and it is also the only way to test a cache at all.
// HalStorage.h here is test/network_routes/stubs/HalStorage.h (the -I order puts stubs
// first), i.e. the same stub RouteMemory.cpp is compiled against. It is included for the
// fake filesystem's inspection surface, not for the storage API.
#include "network/RouteMemory.h"
#include <HalStorage.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

namespace rm = route_memory;

static int checks = 0;
static int failures = 0;

#define CHECK(cond)                                       \
  do {                                                    \
    ++checks;                                             \
    if (!(cond)) {                                        \
      std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
      ++failures;                                         \
    }                                                     \
  } while (false)

namespace {
const char* const kPath = rm::kFilePath;
const uint32_t kStarted = static_cast<uint32_t>(std::time(nullptr));

// What the card actually holds, read back through the module's own parser -- asserted
// structurally rather than as an exact byte string, because savedAt is a real clock
// reading and the two sides of that comparison can tick apart.
bool storedSays(const char* route, const uint32_t failCount, uint32_t& savedAtOut) {
  auto it = route_stub::files.find(kPath);
  if (it == route_stub::files.end()) return false;
  rm::Memory stored;
  if (!rm::parse(it->second.c_str(), it->second.size(), stored)) return false;
  if (std::strcmp(stored.route, route) != 0) return false;
  if (stored.failures != failCount) return false;
  savedAtOut = stored.savedAt;
  return true;
}

bool cardMatches(const char* route, const uint32_t failCount) {
  uint32_t savedAt = 0;
  if (!storedSays(route, failCount, savedAt)) return false;
  return savedAt >= kStarted && savedAt <= static_cast<uint32_t>(std::time(nullptr));
}

std::string record(const char* route, uint32_t savedAt, uint32_t failCount) {
  char text[128];
  std::snprintf(text, sizeof(text), "%s\t%s\t%u\t%u\n", rm::kRecordMagic, route, static_cast<unsigned>(savedAt),
                static_cast<unsigned>(failCount));
  return std::string(text);
}

void freshCard() {
  route_stub::reset();
  rm::reload();
}
}  // namespace

int main() {
  // Nothing on the card: no route, and the absence is not reported as a route.
  freshCard();
  CHECK(rm::route() == nullptr);
  char buf[rm::kMaxRouteBytes + 1] = {};
  CHECK(!rm::route(buf, sizeof(buf)));
  CHECK(buf[0] == '\0');
  CHECK(route_stub::files.empty());

  // A success writes the record and makes it readable in the same session.
  freshCard();
  CHECK(rm::noteSuccess("https://gh-proxy.org/"));
  CHECK(cardMatches("https://gh-proxy.org/", 0));
  const char* remembered = rm::route();
  CHECK(remembered != nullptr && std::strcmp(remembered, "https://gh-proxy.org/") == 0);
  CHECK(rm::route(buf, sizeof(buf)));
  CHECK(std::strcmp(buf, "https://gh-proxy.org/") == 0);
  // The directory is created by the module, not assumed from a previous feature.
  CHECK(std::find(route_stub::dirs.begin(), route_stub::dirs.end(), std::string(rm::kStateDir)) !=
        route_stub::dirs.end());

  // Same route again: RAM already says that, so no second SD write.
  {
    const int writesBefore = route_stub::writes;
    CHECK(rm::noteSuccess("https://gh-proxy.org/"));
    CHECK(route_stub::writes == writesBefore);
  }

  // A different route does write, and it clears the failure streak.
  rm::noteFailure();
  CHECK(rm::route() != nullptr);  // one failure is transient, not eviction
  CHECK(cardMatches("https://gh-proxy.org/", 1));
  CHECK(rm::noteSuccess("https://ghfast.top/"));
  CHECK(cardMatches("https://ghfast.top/", 0));

  // kForgetAfterFailures consecutive failures drop it for the rest of the session, and
  // the count is what survives to the card -- so the next boot agrees.
  freshCard();
  CHECK(rm::noteSuccess("https://gh-proxy.org/"));
  rm::noteFailure();
  CHECK(rm::route() != nullptr);
  rm::noteFailure();
  CHECK(rm::route() == nullptr);
  CHECK(cardMatches("https://gh-proxy.org/", rm::kForgetAfterFailures));
  rm::reload();  // reboot
  CHECK(rm::route() == nullptr);

  // Direct GitHub is storable, and "" from a caller means the same thing.
  freshCard();
  CHECK(rm::noteSuccess(""));
  CHECK(cardMatches("-", 0));
  const char* direct = rm::route();
  CHECK(direct != nullptr && std::strcmp(direct, "-") == 0);
  // A caller that already holds a prefix gets it back verbatim, and kDirectRoute is what
  // the file says for direct -- so the two spellings must not be treated as different.
  freshCard();
  CHECK(rm::noteSuccess(rm::kDirectRoute));
  CHECK(cardMatches("-", 0));

  // Survives a reboot with the clock unset (the normal case for font work, which
  // suspends SNTP): an unverifiable timestamp must not read as an expired one.
  freshCard();
  route_stub::files[kPath] = record("https://gh-proxy.org/", 0u, 0u);
  rm::reload();
  CHECK(rm::route() != nullptr && std::strcmp(rm::route(), "https://gh-proxy.org/") == 0);

  // TTL: an in-date record is trusted, an out-of-date one is not, and neither is deleted.
  freshCard();
  route_stub::files[kPath] = record("https://gh-proxy.org/", kStarted - (rm::kTtlSeconds / 2u), 0u);
  rm::reload();
  CHECK(rm::route() != nullptr);
  freshCard();
  route_stub::files[kPath] = record("https://gh-proxy.org/", kStarted - (rm::kTtlSeconds * 2u), 0u);
  rm::reload();
  CHECK(rm::route() == nullptr);
  CHECK(route_stub::files.count(kPath) == 1);  // eviction is a read decision, not an SD write

  // A corrupt, foreign or tampered record reads as "no memory", never as a guess.
  const char* bad[] = {
      "not a record at all",
      "route-v9\thttps://gh-proxy.org/\t1700000100\t0\n",        // format we did not write
      "route-v1\thttps://evil.example/x/\t1700000100\t0\n",      // path smuggled into the prefix
      "route-v1\thttps://gh-proxy.org:8080/\t1700000100\t0\n",   // port
      "route-v1\thttp://gh-proxy.org/\t1700000100\t0\n",         // not https
      "route-v1\thttps://gh-proxy.org/\t1700000100\t0\tex\n",    // arity
      "route-v1\thttps://gh-proxy.org/\t1700000100\t9\n",        // failure count out of range
      "route-v1\thttps://gh-proxy.org/\t1700000100\t0 x\n",      // trailing junk
  };
  for (const char* text : bad) {
    freshCard();
    route_stub::files[kPath] = text;
    rm::reload();
    if (rm::route() != nullptr) std::printf("FAIL: trusted a corrupt record: %s\n", text);
    CHECK(rm::route() == nullptr);
  }

  // An invalid prefix is refused at write time, before it can enter the RAM cache either:
  // a caller that hands a URL where a prefix belongs must not get every download this
  // session made point at it.
  freshCard();
  CHECK(!rm::noteSuccess("https://gh-proxy.org/https://raw.githubusercontent.com/o/x"));
  CHECK(route_stub::files.empty());
  CHECK(rm::route() == nullptr);
  CHECK(!rm::noteSuccess("http://gh-proxy.org/"));
  CHECK(!rm::noteSuccess("https://gh-proxy.org/path/"));
  CHECK(rm::route() == nullptr);
  // Over-long: rejected rather than truncated into a different host.
  const std::string huge = "https://" + std::string(rm::kMaxRouteBytes, 'a') + "/";
  CHECK(!rm::noteSuccess(huge.c_str()));
  CHECK(rm::route() == nullptr);

  // Storage failures degrade to "no memory on the card", they do not lose the answer this
  // session already measured, and they never leave a caller without a route to try.
  freshCard();
  route_stub::failOpenForWrite = true;
  CHECK(!rm::noteSuccess("https://gh-proxy.org/"));  // write failed...
  CHECK(rm::route() != nullptr);                      // ...but this session still knows it
  route_stub::failOpenForWrite = false;

  freshCard();
  route_stub::failMkdir = true;
  CHECK(!rm::noteSuccess("https://ghfast.top/"));
  CHECK(route_stub::files.empty());
  route_stub::failMkdir = false;

  freshCard();
  route_stub::failShortWrite = true;  // a half-written file, the power-loss case
  CHECK(!rm::noteSuccess("https://gh-proxy.org/"));
  rm::reload();
  CHECK(rm::route() == nullptr);
  route_stub::failShortWrite = false;

  // clear() forgets in both places.
  freshCard();
  CHECK(rm::noteSuccess("https://gh-proxy.org/"));
  rm::clear();
  CHECK(rm::route() == nullptr);
  CHECK(route_stub::files.empty());
  rm::reload();
  CHECK(rm::route() == nullptr);
  // clear() with no file is not an error, and a noteSuccess after it writes again.
  rm::clear();
  CHECK(rm::noteSuccess("-"));

  // load() is idempotent: the card is read once per session, not once per download.
  freshCard();
  CHECK(rm::noteSuccess("https://gh-proxy.org/"));
  const int readsBefore = route_stub::reads;
  for (int i = 0; i < 5; ++i) {
    CHECK(rm::route() != nullptr);
    rm::load();
  }
  CHECK(route_stub::reads == readsBefore);

  if (failures == 0) {
    std::printf("route memory: %d checks passed\n", checks);
    return 0;
  }
  std::printf("route memory: %d checks, %d failures\n", checks, failures);
  return 1;
}
