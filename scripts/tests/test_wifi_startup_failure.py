"""Run production Wi-Fi entry points against a failing driver; retries must be explicit.

Two things this has to keep proving, both bought with field reports: a screen may not
drive the radio before a successful bring-up, and one touch may not start two scans.

The seam is deliberately narrow -- the two functions that issue driver commands are
extracted, and the sheet's own helpers are stubbed -- so a signature change means the
*stub* is wrong, not the tree. Worth saying plainly, because this module's first check
silently stopped matching when `showNetworkError` grew its `cause` argument in 0.8.x:
the harness went red on import and stayed red, so the screen it was written to police
ran unguarded for months. It now pins the current signatures and adds the invariant the
released defect violated -- **opening the sheet must not disconnect a link the driver
reports as live** -- plus the rule that every failure it reports is a named one.
"""
from pathlib import Path
import os
import unittest

try:
    from test_reading_ui_regressions import method, run_cpp
except ImportError:  # invoked as scripts.tests.* from the repository root
    from scripts.tests.test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]
# Overridable so the check's own teeth can be demonstrated against a mutated copy of
# the screen (`CPYOS_WIFI_SHEET=/tmp/mutant.cpp`), the same way
# test_radio_command_owner takes CPYOS_GUARD_ROOT.
SHEET = Path(os.environ.get('CPYOS_WIFI_SHEET') or ROOT / 'src/activities/network/WifiSelectionActivity.cpp')


class WifiStartupFailureTest(unittest.TestCase):
    def test_bring_up_owns_the_driver_and_never_breaks_a_live_link(self):
        source = SHEET.read_text()
        methods = '\n'.join(method(source, signature) for signature in (
            'void WifiSelectionActivity::startWifiScan(',
            'void WifiSelectionActivity::attemptConnection()',
            'void WifiSelectionActivity::onScanEvent('))
        # `index()` would raise on a rename, which is the point: a signature that
        # quietly moved must fail loudly instead of extracting the wrong span.
        self.assertIn('void WifiSelectionActivity::showNetworkError(const char* cause)', source)
        run_cpp(r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "WifiAttempt.h"
#define LOG_ERR(...) ((void)0)
#define LOG_INF(...) ((void)0)
#define LOG_DBG(...) ((void)0)
constexpr int WIFI_STA = 1;
constexpr int WIFI_ALL_CHANNEL_SCAN = 0, WIFI_CONNECT_AP_BY_SIGNAL = 0;
unsigned long millis() { return 7; }
void delay(int) {}
bool readStationMac(uint8_t (&)[6]) { return false; }
namespace fui { struct ActionEvent {}; }
enum class WifiSelectionState { SCANNING, NETWORK_ERROR, NETWORK_LIST, AUTO_CONNECTING, CONNECTING, CONNECTION_FAILED };
enum class StrId { None };
namespace NetworkStartup {
bool setModeOk = false;
bool linkLive = false;
int modeCalls = 0, disconnects = 0, suspendCalls = 0, resumeCalls = 0, quietWaits = 0, joins = 0;
bool scanOk = true;
int scans = 0;
bool setMode(int, int) { ++modeCalls; return setModeOk; }
bool suspendCoreReconnect() { ++suspendCalls; return true; }
void resumeCoreReconnect() { ++resumeCalls; }
bool stationAssociated() { return linkLive; }
void dropAssociation() { ++disconnects; }
bool scanStationAsync() { ++scans; return scanOk; }
bool waitForRadioQuiet(int) { ++quietWaits; return true; }
int joinStation(const char*, const char* = nullptr, bool = true) { ++joins; return 6; }
bool canAffiliate(bool = true) { return true; }
bool tracksRadioEvents() { return true; }
void logMemory(const char*) {}
wifi_attempt::Snapshot radioSnapshot() { return wifi_attempt::Snapshot{}; }
}
unsigned char lastDisconnectReason() { return 0; }
wifi_attempt::Snapshot readAttemptSnapshot() { return wifi_attempt::Snapshot{}; }
struct WifiNetworkInfo {
 std::string ssid;
 int8_t auth = -1;
 bool isHiddenPlaceholder = false;
};
namespace NetworkStartup {
void setJoinPmfRequired(bool) {}
}
struct {
 void persistent(bool) {}
 void setScanMethod(int) {}
 void setSortMethod(int) {}
 void setHostname(const char*) {}
} WiFi;
class WifiSelectionActivity {
 public:
 int renderer = 0, realNetworkCount = 0;
 bool autoConnecting = true, manualNetworkListRequested = false, selectedRequiresPassword = false;
 bool beginRefused_ = false, waitingForAddress_ = false, coreReconnectSuspended_ = false;
 bool scanRetryUsed_ = false, hadFailure_ = false;
 unsigned long connectionStartTime = 0, scanStartedAtMs_ = 0, autoConnectStartedAtMs_ = 0;
 unsigned long addressWaitStartMs_ = 0, rejectionSinceMs_ = 0;
 std::string connectedIP, connectionError, selectedSSID, enteredPassword, failureCause_;
 std::vector<WifiNetworkInfo> networks;
 std::vector<int> networkStatuses, networkRowItems;
 wifi_attempt::Snapshot attemptStart_;
 struct { void reset() {} } listNav;
 struct { void clearTapFlash() {} } app;
 WifiSelectionState state = WifiSelectionState::NETWORK_LIST;
 void closeRouting() { ++routingCloses; }
 int routingCloses = 0;
 void requestUpdate() {}
 void showNetworkError(const char* cause) { failureCause_ = cause; state = WifiSelectionState::NETWORK_ERROR;
                                            autoConnecting = false; ++errorSheets; }
 int errorSheets = 0;
 void recordFailure(wifi_attempt::FailureKind, const char*) {}
 void startWifiScan(bool autoScan = false);
 void attemptConnection();
 static void onScanEvent(const fui::ActionEvent&, void*);
};
''' + methods + r'''
int main() {
 WifiSelectionActivity activity;

 // 1. A refused bring-up must not reach the driver at all -- no drop, no scan,
 //    and no suspension of a retry loop that has nothing to race.
 NetworkStartup::setModeOk = false;
 NetworkStartup::linkLive = false;
 activity.startWifiScan(true);
 assert(activity.state == WifiSelectionState::NETWORK_ERROR);
 assert(activity.failureCause_ == "station init");
 assert(NetworkStartup::disconnects == 0 && NetworkStartup::scans == 0);
 assert(NetworkStartup::suspendCalls == 0);

 // 2. Same rule on the connect path: no join behind a failed bring-up.
 activity.attemptConnection();
 assert(activity.failureCause_ == "station init (connect)");
 assert(NetworkStartup::joins == 0);

 // 3. The released defect: the sheet used to disconnect unconditionally before
 //    scanning, so a device the access point was carrying lost its link to "prove"
 //    it could connect. With a live link the drop must not happen.
 NetworkStartup::setModeOk = true;
 NetworkStartup::linkLive = true;
 NetworkStartup::scanOk = true;
 activity.startWifiScan();
 assert(activity.state == WifiSelectionState::SCANNING);
 assert(NetworkStartup::disconnects == 0);
 assert(NetworkStartup::suspendCalls == 1);
 assert(NetworkStartup::scans == 1);

 // 4. Nothing to lose: with no link the drop is still the cheap, correct thing.
 NetworkStartup::linkLive = false;
 activity.startWifiScan();
 assert(NetworkStartup::disconnects == 1);
 assert(NetworkStartup::scans == 2);

 // 5. Three bounded asks before the driver is blamed, and the cause is named --
 //    the old path asked twice in 300 ms and left 「错误:通用故障」 on screen.
 NetworkStartup::scanOk = false;
 activity.startWifiScan();
 assert(NetworkStartup::scans == 5);
 assert(NetworkStartup::quietWaits == 3);
 assert(activity.failureCause_ == "scan start refused");

 // 6. One join per attempt, and a status that says "issued" is not read as refusal.
 NetworkStartup::scanOk = true;
 activity.attemptConnection();
 assert(NetworkStartup::joins == 1);
 assert(!activity.beginRefused_);
 assert(activity.state == WifiSelectionState::CONNECTING);

 // 7. One touch, one scan (the stale/double touch guard the harness always had).
 activity.state = WifiSelectionState::NETWORK_ERROR;
 int before = NetworkStartup::scans;
 WifiSelectionActivity::onScanEvent({}, &activity);
 assert(NetworkStartup::scans == before + 1);
 WifiSelectionActivity::onScanEvent({}, &activity);
 assert(NetworkStartup::scans == before + 1);
 return 0;
}
''', include_dirs=(ROOT / 'src/activities/network',))

    def test_failed_ap_init_does_not_start_services(self):
        source = (ROOT / 'src/activities/network/CrossPointWebServerActivity.cpp').read_text()
        body = method(source, 'void CrossPointWebServerActivity::startAccessPoint()')
        run_cpp(r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)
constexpr int WIFI_AP = 2, AP_CHANNEL = 1, AP_MAX_CONNECTIONS = 4, DNS_PORT = 53;
const char* AP_PASSWORD = "";
const char* AP_SSID = "reader";
const char* AP_HOSTNAME = "reader";
int apCalls = 0, mdnsCalls = 0, dnsCalls = 0, webCalls = 0;
namespace NetworkStartup {
bool success = false;
bool setMode(int, int) { return success; }
}
void delay(int) {}
struct IPAddress { int operator[](int) const { return 1; } };
struct {
 bool success = true;
 bool softAP(const char*, const char*, int, bool, int) { ++apCalls; return success; }
 IPAddress softAPIP() { return {}; }
} WiFi;
namespace DNSReplyCode { constexpr int NoError = 0; }
struct DNSServer {
 void setErrorReplyCode(int) {}
 void start(int, const char*, IPAddress) { ++dnsCalls; }
};
DNSServer* dnsServer = nullptr;
void stopDnsServer() { delete dnsServer; dnsServer = nullptr; }
void restartMdns(const char*, const char*) { ++mdnsCalls; }
class CrossPointWebServerActivity {
 public:
 int renderer = 0, homeCalls = 0;
 std::string connectedIP, connectedSSID;
 void onGoHome() { ++homeCalls; }
 void startWebServer() { ++webCalls; }
 void startAccessPoint();
};
''' + body + r'''
int main() {
 CrossPointWebServerActivity activity;
 activity.startAccessPoint();
 assert(activity.homeCalls == 1 && apCalls == 0);
 assert(mdnsCalls == 0 && dnsCalls == 0 && webCalls == 0);
 NetworkStartup::success = true;
 WiFi.success = false;
 activity.startAccessPoint();
 assert(activity.homeCalls == 2 && apCalls == 1);
 assert(mdnsCalls == 0 && dnsCalls == 0 && webCalls == 0);
 WiFi.success = true;
 activity.startAccessPoint();
 assert(activity.homeCalls == 2 && apCalls == 2);
 assert(mdnsCalls == 1 && dnsCalls == 1 && webCalls == 1);
 stopDnsServer();
}
''')


if __name__ == '__main__':
    unittest.main()
