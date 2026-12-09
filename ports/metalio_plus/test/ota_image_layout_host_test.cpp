// Host regression for the factory-image probe shared by the CloudZao publish
// path and the on-device OTA installer. A wrong answer here either strips a flat
// app image (and fails every update) or writes a factory image into the OTA slot
// (and fails validation on device), so pin each discriminator.

#include <cstdint>
#include <cstdio>

#include "ota_image_layout.h"

namespace {
int g_checks = 0;
int g_failures = 0;

void check(const char* what, const bool got, const bool expected) {
    ++g_checks;
    if (got != expected) {
        ++g_failures;
        std::printf("FAIL: %s expected %d got %d\n", what, expected ? 1 : 0, got ? 1 : 0);
    }
}

constexpr uint64_t kSize = 0x700000;
}  // namespace

int main() {
    using plus_ota::kEspAppDescMagic;
    using plus_ota::isFactoryImage;

    // The market's factory image: 0xFF prefix, partition table at 0x8000, app at 0x10000.
    check("factory", isFactoryImage(0xFF, 0xAA, 0x50, 0xE9, kEspAppDescMagic, kSize), true);
    // A flat app image is what the old market uploads looked like; never strip it.
    check("flat app", isFactoryImage(0xE9, 0xAA, 0x50, 0xE9, kEspAppDescMagic, kSize), false);
    // No partition table: a bare app at 0x10000 is not a complete factory image.
    check("no table", isFactoryImage(0xFF, 0x00, 0x00, 0xE9, kEspAppDescMagic, kSize), false);
    check("wrong table", isFactoryImage(0xFF, 0x50, 0xAA, 0xE9, kEspAppDescMagic, kSize), false);
    // Nothing at the app offset.
    check("no app", isFactoryImage(0xFF, 0xAA, 0x50, 0xFF, kEspAppDescMagic, kSize), false);
    check("wrong app magic", isFactoryImage(0xFF, 0xAA, 0x50, 0xE9, 0x12345678, kSize), false);
    // A file that ends before esp_app_desc cannot be a factory image.
    check("too short", isFactoryImage(0xFF, 0xAA, 0x50, 0xE9, kEspAppDescMagic, 0x10020), false);
    check("exact minimum", isFactoryImage(0xFF, 0xAA, 0x50, 0xE9, kEspAppDescMagic, 0x10024), true);

    if (g_failures != 0) {
        std::printf("%d/%d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("ota_image_layout: %d checks ok\n", g_checks);
    return 0;
}