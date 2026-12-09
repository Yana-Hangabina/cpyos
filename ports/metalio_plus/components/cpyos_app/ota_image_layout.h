#pragma once

// Layout shared by the CloudZao market upload and the on-device OTA installer.
//
// The market publishes one file per version, and the same file is used by the
// browser burner and by this device's updates/check download. A flat app image
// (0xE9 at byte 0) can only be written into an existing app slot, so a blank or
// stock device cannot be installed from the website. The release therefore
// uploads the factory image the browser writes from address 0:
//
//   0x0000 .. 0x1FFF  0xFF (the market burner starts the file at 0)
//   0x2000            bootloader        (0xE9 image header)
//   0x8000            partition table   (AA 50)
//   0xE000            otadata initial   (erased; the bootloader falls back to ota_0)
//   0x10000           application       (0xE9 header + esp_app_desc at +0x20)
//
// The device strips [0x10000:] and hands that slice to firmware_flash, which
// validates the image again and writes the inactive OTA slot.

#include <cstdint>

namespace plus_ota {

constexpr uint32_t kFactoryAppOffset = 0x10000;
constexpr uint32_t kFactoryPartitionTableOffset = 0x8000;
constexpr uint8_t kEspImageMagic = 0xE9;
constexpr uint8_t kPartitionTableMagic0 = 0xAA;
constexpr uint8_t kPartitionTableMagic1 = 0x50;
constexpr uint32_t kEspAppDescOffset = 0x20;
constexpr uint32_t kEspAppDescMagic = 0xABCD5432;  // little-endian bytes 32 54 CD AB

inline bool isFactoryImage(const uint8_t firstByte, const uint8_t partitionTableByte0,
                           const uint8_t partitionTableByte1, const uint8_t appFirstByte,
                           const uint32_t appDescMagic, const uint64_t fileSize) {
  if (firstByte == kEspImageMagic) return false;  // a flat app image, not a factory image
  if (partitionTableByte0 != kPartitionTableMagic0 || partitionTableByte1 != kPartitionTableMagic1) {
    return false;
  }
  if (appFirstByte != kEspImageMagic) return false;
  if (appDescMagic != kEspAppDescMagic) return false;
  return fileSize >= static_cast<uint64_t>(kFactoryAppOffset) + kEspAppDescOffset + sizeof(uint32_t);
}

}  // namespace plus_ota