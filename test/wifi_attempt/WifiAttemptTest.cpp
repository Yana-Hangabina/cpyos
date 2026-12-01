// Host regression for src/activities/network/WifiAttempt.h.
//
// The behaviour this pins is the one that produced "错误:通用故障" for a join
// that had not actually failed: WL_CONNECT_FAILED is a *stored* field in the
// Arduino core, so a previous network's rejection is still readable while a new
// association is in flight, and WiFi.begin() reports both "the driver refused"
// and "some earlier attempt failed" with the same value.
#include <cstdio>
#include <cstdint>

#include "WifiAttempt.h"

namespace {

int checks = 0;
int failures = 0;

void check(bool ok, const char* what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what);
  }
}

using wifi_attempt::Snapshot;
using wifi_attempt::Verdict;

void testBeginRefusal() {
  const Snapshot before{wifi_attempt::kStatusDisconnected, 4};
  const Snapshot refused{wifi_attempt::kStatusConnectFailed, 4};
  check(wifi_attempt::classifyBegin(before, refused, true) == Verdict::DriverRefused,
        "a CONNECT_FAILED with no event is the driver refusing this join");

  const Snapshot rejected{wifi_attempt::kStatusConnectFailed, 5};
  check(wifi_attempt::classifyBegin(before, rejected, true) == Verdict::RejectedByAp,
        "an event this attempt owns outranks the refusal reading");
}

void testStaleFailureIsNotAFailure() {
  // The trap: the previous network auth-failed, so the core still reports 4.
  const Snapshot staleBefore{wifi_attempt::kStatusConnectFailed, 7};
  const Snapshot staleAfter{wifi_attempt::kStatusConnectFailed, 7};
  check(wifi_attempt::classifyBegin(staleBefore, staleAfter, true) == Verdict::Issued,
        "a parked CONNECT_FAILED must not end the new attempt");

  const Snapshot clean{wifi_attempt::kStatusDisconnected, 7};
  check(wifi_attempt::classifyBegin(clean, staleAfter, true) == Verdict::DriverRefused,
        "the same value is a real refusal when the attempt started clean");
}

void testIssuedPaths() {
  const Snapshot before{wifi_attempt::kStatusDisconnected, 2};
  const Snapshot accepted{wifi_attempt::kStatusDisconnected, 2};
  check(wifi_attempt::classifyBegin(before, accepted, true) == Verdict::Issued,
        "a normal begin() leaves the status at DISCONNECTED");

  const Snapshot connecting{wifi_attempt::kStatusNoSsidAvail, 3};
  check(wifi_attempt::classifyBegin(before, connecting, true) == Verdict::RejectedByAp,
        "an event during begin is reported even when the status is not 4");

  // Untracked builds (simulator, Plus compat layer) must keep the old behaviour
  // of never failing early, because the clock argument is always zero there.
  const Snapshot refused{wifi_attempt::kStatusConnectFailed, 0};
  const Snapshot zero{wifi_attempt::kStatusDisconnected, 0};
  check(wifi_attempt::classifyBegin(zero, refused, false) == Verdict::Issued,
        "without an event clock, begin() alone cannot prove a refusal");
}

void testPolledFailure() {
  const Snapshot attemptStart{wifi_attempt::kStatusDisconnected, 9};
  const Snapshot live{wifi_attempt::kStatusConnectFailed, 10};
  check(wifi_attempt::polledFailureIsLive(attemptStart, live, true), "an event makes the polled failure live");

  const Snapshot liveNoSsid{wifi_attempt::kStatusNoSsidAvail, 10};
  check(wifi_attempt::polledFailureIsLive(attemptStart, liveNoSsid, true), "NO_SSID_AVAIL is a failure status too");

  const Snapshot parked{wifi_attempt::kStatusConnectFailed, 9};
  const Snapshot start{wifi_attempt::kStatusConnectFailed, 9};
  check(!wifi_attempt::polledFailureIsLive(start, parked, true),
        "a status the attempt started with, with no new event, is not this attempt's verdict");

  check(!wifi_attempt::polledFailureIsLive(attemptStart, Snapshot{wifi_attempt::kStatusDisconnected, 9}, true),
        "DISCONNECTED is never a failure");
  check(!wifi_attempt::polledFailureIsLive(attemptStart, Snapshot{wifi_attempt::kStatusConnected, 9}, true),
        "CONNECTED is never a failure");

  check(wifi_attempt::polledFailureIsLive(attemptStart, parked, false),
        "without an event clock the previous behaviour stands");
}

void testStatusNumbersMatchTheCore() {
  // These are the values wl_status_t actually has; a silent change upstream
  // would make every rule above compare the wrong numbers.
  check(wifi_attempt::kStatusNoSsidAvail == 1, "WL_NO_SSID_AVAIL is 1");
  check(wifi_attempt::kStatusConnectFailed == 4, "WL_CONNECT_FAILED is 4");
  check(wifi_attempt::kStatusDisconnected == 6, "WL_DISCONNECTED is 6");
}

void testFailureClassification() {
  using K = wifi_attempt::FailureKind;
  // A refusal has no reason code and must win over the status it parked.
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusConnectFailed, 0, true) == K::Refused,
        "a refused join is reported as refused");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusNoSsidAvail, 3, false) == K::NetworkNotFound,
        "reason 3 is 'network not found'");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusConnectFailed, 2, false) == K::Auth,
        "reason 2 is an authentication failure");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusConnectFailed, 202, false) == K::Auth,
        "reason 202 is an authentication failure");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusConnectFailed, 203, false) == K::Auth,
        "reason 203 is an association failure");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusConnectFailed, 15, false) == K::Timeout,
        "reason 15 (4-way handshake timeout) is a timeout");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusConnectFailed, 0, false) == K::Timeout,
        "CONNECT_FAILED with no reason is a timeout, not a generic error");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusDisconnected, 0, false) == K::General,
        "no failure status and no reason stays generic");
}

void testPortReasonMapping() {
  using K = wifi_attempt::FailureKind;
  // The Plus port latches the raw 802.11 reason and used to throw it away, so a
  // rejected association could only report "connect failed". These are the four
  // verdicts the user actually needs to be able to tell apart.
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonAuthFail) == K::Auth,
        "reason 202 (auth fail) is the wrong-password family");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonAssocFail) == K::Auth,
        "reason 203 (association fail) is also an auth/assoc refusal");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonAuthExpire) == K::Auth,
        "reason 2 (auth expired) is the wrong-password family");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonNoApFound) == K::NetworkNotFound,
        "reason 201 means the AP is not there");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonNoApFoundCompatSecurity) == K::NetworkNotFound,
        "reason 210 (no AP with compatible security) is still 'not found', not 'wrong password'");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonNoApFoundAuthmodeThreshold) == K::NetworkNotFound,
        "reason 211 is an authmode-threshold miss");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonNoApFoundRssiThreshold) == K::NetworkNotFound,
        "reason 212 is an RSSI-threshold miss");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonFourWayHandshakeTimeout) == K::Timeout,
        "reason 15 is the 4-way handshake timing out");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonHandshakeTimeout) == K::Timeout,
        "reason 204 is the handshake timing out");
  check(wifi_attempt::classifyIdfReason(wifi_attempt::kIdfReasonBeaconTimeout) == K::Timeout,
        "reason 200 is the beacon disappearing");
  check(wifi_attempt::classifyIdfReason(0) == K::General, "no reason stays generic");
  check(wifi_attempt::classifyIdfReason(1) == K::General, "an unspecified reason stays generic");

  // What the port's blocking begin() reports for the same reasons: only "AP not
  // found" has its own wl_status_t, everything else is CONNECT_FAILED and gets
  // refined by classifyIdfReason().
  check(wifi_attempt::statusForIdfReason(wifi_attempt::kIdfReasonNoApFound) == wifi_attempt::kStatusNoSsidAvail,
        "no-AP reasons map to WL_NO_SSID_AVAIL");
  check(wifi_attempt::statusForIdfReason(wifi_attempt::kIdfReasonNoApFoundRssiThreshold) ==
            wifi_attempt::kStatusNoSsidAvail,
        "every no-AP variant maps to WL_NO_SSID_AVAIL");
  check(wifi_attempt::statusForIdfReason(wifi_attempt::kIdfReasonAuthFail) == wifi_attempt::kStatusConnectFailed,
        "a wrong passphrase stays WL_CONNECT_FAILED (the enum has no auth value)");
  check(wifi_attempt::statusForIdfReason(wifi_attempt::kIdfReasonFourWayHandshakeTimeout) ==
            wifi_attempt::kStatusConnectFailed,
        "a handshake timeout stays WL_CONNECT_FAILED");
  check(wifi_attempt::statusForIdfReason(0) == wifi_attempt::kStatusConnectFailed,
        "no latched reason is not reported as 'AP not found'");

  // A refusal still outranks the reason, and the two mappings must not drift into
  // each other's territory: the port's status feeds the shared classifier.
  check(wifi_attempt::classifyFailure(wifi_attempt::statusForIdfReason(wifi_attempt::kIdfReasonNoApFound),
                                      wifi_attempt::kIdfReasonNoApFound, false) == K::NetworkNotFound,
        "the port's status and reason agree in the shared classifier");
  check(wifi_attempt::classifyFailure(wifi_attempt::statusForIdfReason(wifi_attempt::kIdfReasonAuthFail),
                                      wifi_attempt::kIdfReasonAuthFail, false) == K::Auth,
        "a latched auth failure survives the shared classifier");
}

}  // namespace

int main() {
  testBeginRefusal();
  testStaleFailureIsNotAFailure();
  testIssuedPaths();
  testPolledFailure();
  testStatusNumbersMatchTheCore();
  testFailureClassification();
  testPortReasonMapping();
  std::printf("wifi_attempt: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
