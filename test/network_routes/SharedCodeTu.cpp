// A translation unit whose only purpose is to be *compiled* by every target family.
//
// The pure halves of this change are inline in their headers -- that is what lets the host
// test exercise the shipped code instead of a copy -- and the cost of inline-in-header is
// that nothing compiles them until something calls them. On a target whose real build this
// is not part of, an unused inline body is dead text: a signedness slip in `char c <= 0x20`,
// a size_t/uint32 width assumption, or a static_assert that only fails on the shipping
// compiler would go unnoticed until a full firmware build. This file forces every inline
// body and every static_assert in those headers to be instantiated, so a cheap
// -fsyntax-only pass catches it per target.
//
// Included by test/network_routes/run_download_probe_compile_test.sh. Never built into an
// image; it has no main() and exports no symbols anything links against.
#include "network/CrossMuxEndpoints.h"
#include "network/DownloadProbe.h"
#include "network/RouteMemory.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace shared_code_tu {

// Written to, never read: keeps every call below live without an unused-variable warning.
int sink = 0;

void instantiate() {
  // CrossMuxEndpoints: the mirror array, its constexpr well-formedness check and the
  // static_asserts in that header are only real if the header is compiled here.
  sink += static_cast<int>(CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT);
  sink += CrossMuxEndpoints::mirrorsWellFormed() ? 1 : 0;

  // DownloadProbe.h: the ordering rule and the URL parse.
  download_probe::Timing timings[2] = {{true, 10u, 0u, 0u}, {true, 20u, 500u, 1000u}};
  sink += static_cast<int>(download_probe::bestTimingIndex(timings, 2));
  sink += static_cast<int>(download_probe::bestTimingIndex(
      std::vector<download_probe::Timing>{{true, 1u, 0u, 0u}}));
  std::vector<download_probe::Measurement> measurements(2);
  measurements[0].ok = true;
  measurements[0].bytesPerSecond = 10u;
  sink += static_cast<int>(download_probe::bestIndex(measurements));
  char host[download_probe::kMaxProbeHostBytes + 1] = {};
  uint16_t port = 0;
  sink += download_probe::probeTarget("https://gh-proxy.org/https://raw.example/o/r/x.ttf", host, sizeof(host),
                                      port)
              ? 1
              : 0;
  sink += port;
  sink += host[0];

  // RouteMemory.h: the policy, the writer and the reader.
  route_memory::Memory memory;
  bool changed = false;
  memory = route_memory::onSuccess(memory, "https://gh-proxy.org/", 1700000100u, changed);
  sink += changed ? 1 : 0;
  memory = route_memory::onFailure(memory);
  sink += memory.failures;
  char record[route_memory::kMaxRecordBytes + 1] = {};
  sink += route_memory::serialize(memory, record, sizeof(record)) ? 1 : 0;
  route_memory::Memory back;
  sink += route_memory::parse(record, std::strlen(record), back) ? 1 : 0;
  sink += route_memory::usable(back, 1700000200u, route_memory::clockLooksSet(1700000200u)) ? 1 : 0;
  sink += route_memory::routeLooksValid(record) ? 1 : 0;

  // DownloadRoutes.h's contract is exercised by the real host test; this only proves the
  // declarations are well-formed for this target.
  std::vector<download_routes::Candidate> candidates = download_routes::buildGithubShortlist(
      "https://raw.example/o/r/x.ttf", "-", CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS,
      CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT, 3, 8000);
  sink += static_cast<int>(candidates.size());
}

}  // namespace shared_code_tu
