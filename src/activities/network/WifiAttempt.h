#pragma once

#include <cstdint>
#include <cstdio>  // snprintf(), used by describeSsid()

// Why one Wi-Fi association attempt failed is not answerable from
// `WiFi.status()` alone, and the wrong answer costs the user a generic error:
//
//   * `STAClass::status()` is just the last value an *event* stored
//     (libraries/WiFi/src/STA.cpp:251), so a `WL_CONNECT_FAILED` left by an
//     earlier network is still readable while a new join is in flight.
//   * `WiFiSTAClass::begin()` returns that same stale field, and *also* returns
//     `WL_CONNECT_FAILED` when the driver refused to issue the join at all
//     (WiFiSTA.cpp:72-103). A refusal emits no event.
//
// The two cases are separable only against the disconnect-event clock, which
// `NetworkStartup` owns (see its header) because the join that must be dated is
// frequently not the Wi-Fi sheet's: the standby screen's silent candidate loop
// reads the same stored status, and a queue worker may have moved the driver in
// between. These helpers hold the decision so it can be tested without a radio.
//
// Callers pick the verdict that matters to them: the sheet ends the attempt on
// DriverRefused and on a live RejectedByAp, while standby skips only a candidate
// the driver refused outright -- it cannot see a rejection at begin() time,
// because it asks the driver to configure the station without associating.
namespace wifi_attempt {

// Mirrors wl_status_t (libraries/WiFi/src/WiFiType.h:44-52). Pinned by
// test/wifi_attempt against the installed core header.
constexpr int kStatusIdle = 0;
constexpr int kStatusNoSsidAvail = 1;
constexpr int kStatusConnected = 3;
constexpr int kStatusConnectFailed = 4;
constexpr int kStatusConnectionLost = 5;
constexpr int kStatusDisconnected = 6;
constexpr int kStatusStopped = 254;
constexpr int kStatusNoShield = 255;

struct Snapshot {
  int status = kStatusDisconnected;
  uint32_t disconnectEvents = 0;
};

enum class Verdict : uint8_t {
  Issued,         // the join reached the driver; keep waiting for an event
  DriverRefused,  // begin() failed without producing any event
  RejectedByAp,   // a disconnect event this attempt owns explains the failure
};

// `WL_CONNECTION_LOST` belongs here too: the core writes it for 802.11 reasons
// 200 (beacon timeout) and 204 (handshake timeout) (STA.cpp:151), and a status
// set is a rejection whether or not the core bothered to call it a failure.
// A network name safe to put in a serial log. An SSID is user data and this project's
// account handle has been used as one, so firmware-side diagnostics carry a length plus a
// stable prefix instead of the name: enough to tell two saved networks apart across a log
// (which is all these lines are for), useless for disclosure. Pair with
// exp/redact_log.py, which scrubs the names the core prints on its own.
inline void describeSsid(const char* ssid, char* out, size_t outLen) {
  if (out == nullptr || outLen == 0) return;
  if (ssid == nullptr || ssid[0] == '\0') {
    snprintf(out, outLen, "<none>");
    return;
  }
  uint32_t h = 2166136261u;
  size_t len = 0;
  for (const char* p = ssid; *p != '\0'; ++p) {
    ++len;
    h = (h ^ static_cast<uint8_t>(*p)) * 16777619u;
  }
  snprintf(out, outLen, "<%u-len%zu>", static_cast<unsigned>(h % 100000u), len);
}

inline bool isFailureStatus(const int status) {
  return status == kStatusConnectFailed || status == kStatusNoSsidAvail || status == kStatusConnectionLost;
}

// `eventsTracked` is false where the build cannot count STA disconnect events
// (simulator, and the Plus compat layer which logs the reason itself); the
// clock argument then means nothing, so these helpers must not invent a
// failure that the previous behaviour would not have reported.
inline Verdict classifyBegin(const Snapshot& before, const Snapshot& after, const bool eventsTracked) {
  if (!eventsTracked) return Verdict::Issued;
  if (after.disconnectEvents != before.disconnectEvents) return Verdict::RejectedByAp;
  // The value became CONNECT_FAILED while nothing produced an event, so begin()
  // is the only thing that could have written it: the driver refused.
  if (after.status == kStatusConnectFailed && before.status != kStatusConnectFailed) return Verdict::DriverRefused;
  // CONNECT_FAILED with no event *and* no change: that is the previous
  // attempt's verdict still parked in the core's field. Nothing here says the
  // new join failed, so ending it would be a guess.
  return Verdict::Issued;
}

// True when a polled failure status belongs to this attempt.
inline bool polledFailureIsLive(const Snapshot& attemptStart, const Snapshot& now, const bool eventsTracked) {
  if (!isFailureStatus(now.status)) return false;
  return !eventsTracked || now.disconnectEvents != attemptStart.disconnectEvents;
}

// ---------------------------------------------------------------------------
// A rejection is not conclusive the first time it is seen.
//
// Measured on the real access point with the radio's heap fixed (same saved
// passphrase, identical outcome for security variants 1/3/5/8): the first join ends
// in AUTH_FAIL (reason 202) and the link is up ~4.4 s later, because the
// driver/supplicant re-runs the exchange by itself -- the Arduino core's reconnect
// loop is suspended for the attempt, so that retry is not it. A sheet that ended on
// the first event sat on 「连接失败」 while the access point had already associated
// the device. So a rejection must persist before it is reported; a genuinely wrong
// password reports at this bound instead of instantly, which is the price of not
// lying in the other case.
constexpr uint32_t kRejectionConfirmMs = 6000;

inline bool rejectionIsConclusive(const uint32_t seenForMs) { return seenForMs >= kRejectionConfirmMs; }

// ---------------------------------------------------------------------------
// What the scanned access point's security type asks of the station.
//
// The driver reports wifi_auth_mode_t; these are its stable values (pinned against
// the installed IDF header by test/wifi_attempt). Two of them are not "connect
// differently" but "cannot connect on this stack":
//   * WPA2-Enterprise needs 802.1X (esp_wpa2 credentials + a UI for them); the Arduino
//     core has no such path, so a refusal that names it beats a generic failure.
//   * WEP / WPA-only are below the driver's floor -- measured: writing threshold=OPEN
//     reads back as WPA2_PSK, so these APs are refused by policy, not by the password.
// WPA3-only requires PMF; leaving `required` on for WPA2-only APs would break them, so
// the profile is per attempt, taken from the scan result.
constexpr int kAuthOpen = 0;
constexpr int kAuthWep = 1;
constexpr int kAuthWpaPsk = 2;
constexpr int kAuthWpa2Psk = 3;
constexpr int kAuthWpaWpa2Psk = 4;
constexpr int kAuthWpa2Enterprise = 5;
constexpr int kAuthWpa3Psk = 6;
constexpr int kAuthWpa2Wpa3Psk = 7;
constexpr int kAuthWapi = 8;
// OWE (9) is supported by the driver as an encrypted open network; 10 and 13-16 are
// the enterprise / DPP corner of the same enum, all needing 802.1X or DPP credentials.
constexpr int kAuthWpa3Ent192 = 10;
constexpr int kAuthDpp = 13;
constexpr int kAuthWpa3Enterprise = 14;
constexpr int kAuthWpa2Wpa3Enterprise = 15;
constexpr int kAuthWpaEnterprise = 16;

enum class SecurityProfile : uint8_t { Default, PmfRequired, Unsupported };

inline SecurityProfile securityProfileFor(const int auth) {
  switch (auth) {
    case kAuthWpa3Psk:
      return SecurityProfile::PmfRequired;
    case kAuthWpa2Enterprise:
    case kAuthWep:
    case kAuthWpaPsk:
    case kAuthWapi:
    case kAuthWpa3Ent192:
    case kAuthDpp:
    case kAuthWpa3Enterprise:
    case kAuthWpa2Wpa3Enterprise:
    case kAuthWpaEnterprise:
      return SecurityProfile::Unsupported;
    default:
      // -1 (unknown: not in the scan list) is the shipping default, not a refusal.
      return SecurityProfile::Default;
  }
}

inline const char* unsupportedSecurityName(const int auth) {
  switch (auth) {
    case kAuthWpa2Enterprise:
    case kAuthWpa3Enterprise:
    case kAuthWpa2Wpa3Enterprise:
    case kAuthWpaEnterprise:
      return "enterprise (802.1X) not supported";
    case kAuthWep:
      return "WEP not supported (below the driver's WPA2 floor)";
    case kAuthWpaPsk:
      return "WPA-only not supported (below the driver's WPA2 floor)";
    case kAuthWapi:
      return "WAPI not supported";
    case kAuthDpp:
      return "DPP not supported";
    case kAuthWpa3Ent192:
      return "WPA3-Enterprise 192-bit not supported";
    default:
      return "unsupported security";
  }
}

// ---------------------------------------------------------------------------
// What the link is doing *now*, as opposed to what the core last stored.
//
// `WiFi.status()` is one field written by whichever event came last, so on its
// own it cannot tell "this join was rejected" from "this join is three seconds
// from an address":
//
//   * the core writes `WL_IDLE_STATUS` for the whole window between association
//     and DHCP (STA.cpp:128 on STA_CONNECTED, :185 on LOST_IP) and only writes
//     `WL_CONNECTED` on GOT_IP (:183) -- so an address, not a link;
//   * `WiFiSTAClass::begin()` returns that same stored field when it succeeds
//     (WiFiSTA.cpp:85-94) and `WL_CONNECT_FAILED` when the driver refused, so one
//     value means three different things;
//   * a rejection only counts as *this* attempt's when the disconnect-event clock
//     dates it (see polledFailureIsLive).
//
// `driverReportsLink` is what `esp_wifi_sta_get_ap_info()` says, which is the only
// answer to "is the access point actually carrying us" (ESP_ERR_WIFI_NOT_CONNECT
// otherwise). With it, the wait splits into the two costs that differ -- getting
// associated, then getting an address -- and a slow lease stops ending links that
// were about to work. That is the readpico 「连接失败 / 错误:通用故障」 report filed
// while the router showed the device connected. The Plus port cannot produce it:
// its compat begin() blocks until the address is in hand.
// ---------------------------------------------------------------------------
enum class Phase : uint8_t {
  DriverDown,  // the station is not running: a bring-up is needed before any wait
  Joining,     // no link yet and nothing this attempt owns rejected it
  Associated,  // linked to the AP, address still pending
  Ready,       // address held: the network is usable
  Rejected,    // this attempt owns a failure status -- name its cause
};

inline Phase phaseFrom(const int status, const bool driverReportsLink, const bool rejectionIsLive) {
  if (status == kStatusConnected) return Phase::Ready;
  if (driverReportsLink) return Phase::Associated;
  if (status == kStatusStopped || status == kStatusNoShield) return Phase::DriverDown;
  if (isFailureStatus(status)) return rejectionIsLive ? Phase::Rejected : Phase::Joining;
  return Phase::Joining;
}

// Does this phase still deserve to be waited for, as opposed to being reported?
inline bool phaseMeansStillWaiting(const Phase phase) {
  return phase == Phase::Joining || phase == Phase::Associated;
}

// What to tell the user. The code knows this at every failure site; printing
// 「错误:通用故障」 for all of them is what made the 0.8.4 reports undiagnosable.
enum class FailureKind : uint8_t {
  General,         // nothing more specific known
  NetworkNotFound, // WL_NO_SSID_AVAIL, or 802.11 reason 3 (AP not found)
  Timeout,         // association/4-way handshake ran out of time (reason 15 and friends)
  Auth,            // 802.11 reason 2/202 (auth fail) or 203 (assoc fail): password likely wrong
  Refused,         // the driver never put the join on the air
};

// What the driver said. The order matters: a driver refusal has no reason and
// must win over the status, and WL_NO_SSID_AVAIL wins over a generic
// CONNECT_FAILED.
inline FailureKind classifyFailure(const int status, const uint8_t reason, const bool refused) {
  if (refused) return FailureKind::Refused;
  if (status == kStatusNoSsidAvail || reason == 3) return FailureKind::NetworkNotFound;
  if (reason == 2 || reason == 202 || reason == 203) return FailureKind::Auth;
  // 15 is the 4-way handshake timeout (the wrong-password case), 200 beacon
  // timeout, 204 handshake timeout; the core turns 200/204 into
  // WL_CONNECTION_LOST, which is why that status is also a timeout here.
  if (reason == 15 || reason == 200 || reason == 204) return FailureKind::Timeout;
  if (status == kStatusConnectFailed || status == kStatusConnectionLost) return FailureKind::Timeout;
  return FailureKind::General;
}

// ---------------------------------------------------------------------------
// IDF 802.11 disconnect reasons, and the Plus port's mapping of them.
//
// The port's compat layer latches the raw `wifi_event_sta_disconnected_t::reason`
// (ports/metalio_plus/components/cpyos_ui/compat/WiFi.cpp). It used to log that
// number and throw it away, and its blocked begin() answered WL_CONNECT_FAILED for
// every failure -- so a 4G/Wi-Fi Plus could not tell "wrong password" from "the AP
// is not there", which is precisely the "错误:通用故障" report the S3 targets were
// already fixed for.
//
// These live here rather than in the port so the mapping is one function with host
// coverage (test/wifi_attempt) instead of a switch nobody can reach without a
// device. Values are wifi_err_reason_t from esp_wifi_types_generic.h (IDF 6.1) and
// are pinned by the runner against that header when it is present.
constexpr uint8_t kIdfReasonAuthExpire = 2;
constexpr uint8_t kIdfReasonFourWayHandshakeTimeout = 15;
constexpr uint8_t kIdfReasonBeaconTimeout = 200;
constexpr uint8_t kIdfReasonNoApFound = 201;
constexpr uint8_t kIdfReasonAuthFail = 202;
constexpr uint8_t kIdfReasonAssocFail = 203;
constexpr uint8_t kIdfReasonHandshakeTimeout = 204;
constexpr uint8_t kIdfReasonNoApFoundCompatSecurity = 210;
constexpr uint8_t kIdfReasonNoApFoundAuthmodeThreshold = 211;
constexpr uint8_t kIdfReasonNoApFoundRssiThreshold = 212;

constexpr bool idfReasonMeansNoAp(const uint8_t reason) {
  return reason == kIdfReasonNoApFound || reason == kIdfReasonNoApFoundCompatSecurity ||
         reason == kIdfReasonNoApFoundAuthmodeThreshold || reason == kIdfReasonNoApFoundRssiThreshold;
}

// What the port's blocking begin() reports for a latched reason. wl_status_t has
// no "wrong password" member, so only "the AP was not there" gets its own value
// and everything else stays CONNECT_FAILED; classifyIdfReason() is what refines
// the rest for the message.
constexpr int statusForIdfReason(const uint8_t reason) {
  return idfReasonMeansNoAp(reason) ? kStatusNoSsidAvail : kStatusConnectFailed;
}

// The port's reason -> verdict mapping. Deliberately separate from
// classifyFailure(): that one also weighs a wl_status_t and a driver refusal, and
// its behaviour on the S3 targets must not move.
constexpr FailureKind classifyIdfReason(const uint8_t reason) {
  switch (reason) {
    case kIdfReasonAuthExpire:
    case kIdfReasonAuthFail:
    case kIdfReasonAssocFail:
      return FailureKind::Auth;  // wrong passphrase, or the AP refused the station
    case kIdfReasonFourWayHandshakeTimeout:
    case kIdfReasonHandshakeTimeout:
    case kIdfReasonBeaconTimeout:
      return FailureKind::Timeout;
    case kIdfReasonNoApFound:
    case kIdfReasonNoApFoundCompatSecurity:
    case kIdfReasonNoApFoundAuthmodeThreshold:
    case kIdfReasonNoApFoundRssiThreshold:
      return FailureKind::NetworkNotFound;
    default:
      return FailureKind::General;
  }
}

}  // namespace wifi_attempt
