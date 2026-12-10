// Host regression for the CloudZao update-version policy. The device suffix
// "-e4p" is not a prerelease: a same-core stable must beat the test build it
// replaces, or a test device can never be updated to the stable release.

#include <cstdio>

#include "ota_version.h"

namespace {
int g_checks = 0;
int g_failures = 0;

void check(const char* remote, const char* local, bool expected) {
    ++g_checks;
    const bool got = plus_ota::versionIsNewer(remote, local);
    if (got != expected) {
        ++g_failures;
        std::printf("FAIL: remote=%s local=%s expected %d got %d\n", remote, local,
                    expected ? 1 : 0, got ? 1 : 0);
    }
}
}  // namespace

int main() {
    // The tag suffix is compared as a device identity, not as a prerelease.
    check("0.8.9-e4p", "0.8.9-plus-test2-e4p", true);
    check("0.8.9-plus-test2-e4p", "0.8.9-e4p", false);
    // A higher core always wins, with or without the test infix.
    check("0.8.10-e4p", "0.8.9-plus-test2-e4p", true);
    check("0.8.10-e4p", "0.8.10-e4p", false);
    check("0.8.9-e4p", "0.8.8-e4p", true);
    check("0.8.8-e4p", "0.8.9-e4p", false);
    // Test builds order among themselves by the remaining prerelease text.
    check("0.8.9-plus-test3-e4p", "0.8.9-plus-test2-e4p", true);
    check("0.8.9-plus-test2-e4p", "0.8.9-plus-test3-e4p", false);
    // Unparseable input never advertises an update.
    check("garbage", "0.8.9-e4p", false);

    if (g_failures != 0) {
        std::printf("%d/%d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("ota_version: %d checks ok\n", g_checks);
    return 0;
}