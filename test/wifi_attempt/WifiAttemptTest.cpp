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

void testRejectionNeedsToPersist() {
  // Measured on the real AP: the first join ends in AUTH_FAIL and the driver's own
  // retry has the link up ~4.4 s later. A sheet that reports the first event sits on
  // 「连接失败」 for a device the access point has already associated.
  check(!wifi_attempt::rejectionIsConclusive(0), "a rejection seen for 0 ms is not a verdict");
  check(!wifi_attempt::rejectionIsConclusive(4400), "the measured 4.4 s retry window is still waiting");
  check(!wifi_attempt::rejectionIsConclusive(wifi_attempt::kRejectionConfirmMs - 1),
        "the last millisecond before the bound is still waiting");
  check(wifi_attempt::rejectionIsConclusive(wifi_attempt::kRejectionConfirmMs),
        "at the bound the rejection is reported");
}

void testSecurityProfiles() {
  using P = wifi_attempt::SecurityProfile;
  check(wifi_attempt::securityProfileFor(wifi_attempt::kAuthWpa3Psk) == P::PmfRequired,
        "WPA3-only requires PMF");
  check(wifi_attempt::securityProfileFor(wifi_attempt::kAuthWpa2Psk) == P::Default,
        "WPA2 does not require PMF (requiring it would refuse WPA2-only APs)");
  check(wifi_attempt::securityProfileFor(wifi_attempt::kAuthWpa2Wpa3Psk) == P::Default,
        "the transition network stays on the default profile");
  check(wifi_attempt::securityProfileFor(wifi_attempt::kAuthWpa2Enterprise) == P::Unsupported,
        "enterprise is named unsupported instead of failing as a generic error");
  check(wifi_attempt::securityProfileFor(wifi_attempt::kAuthWep) == P::Unsupported,
        "WEP is below the driver's floor");
  check(wifi_attempt::securityProfileFor(wifi_attempt::kAuthWpaPsk) == P::Unsupported,
        "WPA-only is below the driver's floor");
  check(wifi_attempt::securityProfileFor(-1) == P::Default,
        "an SSID with no scan result keeps the shipping default");
}

void testStatusNumbersMatchTheCore() {
  // These are the values wl_status_t actually has; a silent change upstream
  // would make every rule above compare the wrong numbers.
  check(wifi_attempt::kStatusIdle == 0, "WL_IDLE_STATUS is 0");
  check(wifi_attempt::kStatusNoSsidAvail == 1, "WL_NO_SSID_AVAIL is 1");
  check(wifi_attempt::kStatusConnected == 3, "WL_CONNECTED is 3");
  check(wifi_attempt::kStatusConnectFailed == 4, "WL_CONNECT_FAILED is 4");
  check(wifi_attempt::kStatusConnectionLost == 5, "WL_CONNECTION_LOST is 5");
  check(wifi_attempt::kStatusDisconnected == 6, "WL_DISCONNECTED is 6");
  check(wifi_attempt::kStatusStopped == 254, "WL_STOPPED is 254");
  check(wifi_attempt::kStatusNoShield == 255, "WL_NO_SHIELD is 255");
}

void testLinkPhase() {
  using P = wifi_attempt::Phase;
  // The shape of the field report: the core only writes WL_CONNECTED on GOT_IP and
  // sits on WL_IDLE_STATUS between association and an address (STA.cpp:128/:183), so
  // a caller that reads one field cannot tell "still working on it" from "rejected",
  // and times the whole thing with one short deadline.
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusConnected, true, false) == P::Ready,
        "an address is Ready whatever the driver says");
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusIdle, true, false) == P::Associated,
        "a link without an address is progress, not a failure");
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusDisconnected, true, false) == P::Associated,
        "what the driver reports outranks what the core last stored");

  // WiFiSTAClass::begin() returns STA.status() -- and the field can hold
  // WL_IDLE_STATUS from the moment the join is *issued*, long before anything is
  // associated. So the status alone must never be read as a link.
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusIdle, false, false) == P::Joining,
        "WL_IDLE_STATUS without a driver link is still joining");
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusDisconnected, false, false) == P::Joining,
        "no link and no verdict is a wait, not a failure");

  // Rejections: only when the disconnect-event clock dates them to this attempt.
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusConnectFailed, false, false) == P::Joining,
        "a parked CONNECT_FAILED with no new event does not end this attempt");
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusConnectFailed, false, true) == P::Rejected,
        "a failure this attempt owns is a rejection");
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusNoSsidAvail, false, true) == P::Rejected,
        "NO_SSID_AVAIL this attempt owns is a rejection");
  // The value the sheet used to be blind to: the core turns 802.11 reasons 200 and
  // 204 into WL_CONNECTION_LOST, which is neither of the two values it checked.
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusConnectionLost, false, true) == P::Rejected,
        "WL_CONNECTION_LOST is a rejection, not an invisible wait");

  // A stopped station is a different problem from a rejected join, and the message
  // the user gets must not blame their network for it.
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusStopped, false, true) == P::DriverDown,
        "a stopped station reads as down even with a live rejection parked");
  check(wifi_attempt::phaseFrom(wifi_attempt::kStatusNoShield, false, false) == P::DriverDown,
        "no shield reads as down");

  check(wifi_attempt::phaseMeansStillWaiting(P::Joining) && wifi_attempt::phaseMeansStillWaiting(P::Associated),
        "both halves of the wait are waits");
  check(!wifi_attempt::phaseMeansStillWaiting(P::Rejected) && !wifi_attempt::phaseMeansStillWaiting(P::Ready),
        "an answer is not a wait");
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
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusConnectionLost, 0, false) == K::Timeout,
        "CONNECTION_LOST with no reason is a timeout, not a generic error");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusDisconnected, 204, false) == K::Timeout,
        "reason 204 is a timeout even while the stored status says disconnected");
  check(wifi_attempt::classifyFailure(wifi_attempt::kStatusDisconnected, 200, false) == K::Timeout,
        "reason 200 (beacon timeout) is a timeout");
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
  testRejectionNeedsToPersist();
  testSecurityProfiles();
  testStatusNumbersMatchTheCore();
  testLinkPhase();
  testFailureClassification();
  testPortReasonMapping();
  std::printf("wifi_attempt: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
