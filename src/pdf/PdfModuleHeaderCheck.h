#pragma once

// Pre-erase validation of a pdfmod image's header geometry.
//
// Why this exists on its own, when the loader already verifies CRCs: the loader's check
// happens AFTER the partition has been erased.  A truncated or spliced file with an intact
// 80-byte header therefore used to pass inspection, erase the one working engine, and then
// be rejected on load -- leaving the reader with no PDF capability and this board has no
// BOOT/RESET button, so recovery means a full web flash.  Anything that can be caught
// before the erase must be caught before the erase.
//
// The rules mirror what `scripts/build_pdf_module.py` actually emits (see
// docs/engineering/pdf-xip.md, "Module layout"), so a valid image cannot be refused by an
// over-strict predicate: sections are 64 KiB aligned, laid out in order, and the file ends
// at `dataOffset + dataSize`.  The test suite asserts this against the real, current
// `build/pdfmod.bin` rather than only against hand-written vectors.
//
// Pure: no ESP, no filesystem. Compiled by the app, the module loader and the host test.
#include <cstddef>
#include <cstdint>

#include "PdfModuleApi.h"

namespace pdf_header {

enum class Status : uint8_t {
  Ok,
  BadMagic,
  BadVersion,
  AbiMismatch,
  CodeOffsetWrong,
  CodeEmpty,
  SectionsOverlap,   // rodata/data do not start after the section before them
  FileTooSmall,      // declared sections do not fit in the bytes we have
  PartitionTooSmall, // the image does not fit in the pdfmod partition
  EntryOutsideCode,
  BssTooLarge,
};

// `fileBytes`  -- size of the image being inspected
// `partitionBytes` -- size of the pdfmod partition, 0 when unknown (skip that check)
// `expectAbi`  -- the ABI the running app was built for
inline Status check(const PdfModuleHeader& h, const uint64_t fileBytes, const uint64_t partitionBytes,
                    const uint32_t expectAbi) {
  if (h.magic != kPdfModuleMagic) return Status::BadMagic;
  if (h.version != kPdfModuleVersion) return Status::BadVersion;
  if (h.abi != expectAbi) return Status::AbiMismatch;
  // Code always follows the 64 KiB header sector, and .rodata/.data are aligned above it:
  // the loader maps these offsets directly, so an unexpected offset is a corrupt image.
  if (h.codeOffset != kPdfModuleHeaderBytes) return Status::CodeOffsetWrong;
  if (h.codeSize == 0) return Status::CodeEmpty;
  const uint64_t codeEnd = static_cast<uint64_t>(h.codeOffset) + h.codeSize;
  if (static_cast<uint64_t>(h.rodataOffset) < codeEnd) return Status::SectionsOverlap;
  const uint64_t rodataEnd = static_cast<uint64_t>(h.rodataOffset) + h.rodataSize;
  if (static_cast<uint64_t>(h.dataOffset) < rodataEnd) return Status::SectionsOverlap;
  if (h.entryOffset >= h.codeSize) return Status::EntryOutsideCode;
  // .bss lives in PSRAM, not in the file, but the loader memsets `bssSize` bytes at
  // kPdfModuleDataBssGap -- an absurd value is a corrupted header, and PSRAM is ~8 MB.
  if (h.bssSize > 4ull * 1024 * 1024) return Status::BssTooLarge;
  const uint64_t total = static_cast<uint64_t>(h.dataOffset) + h.dataSize;
  if (total > fileBytes) return Status::FileTooSmall;
  if (partitionBytes != 0 && total > partitionBytes) return Status::PartitionTooSmall;
  return Status::Ok;
}

// Human-readable reason, for the log line and the install dialog.
inline const char* reason(const Status status) {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::BadMagic: return "not a CPYOS PDF engine image";
    case Status::BadVersion: return "image format not supported";
    case Status::AbiMismatch: return "engine ABI does not match this firmware";
    case Status::CodeOffsetWrong: return "code section offset is wrong";
    case Status::CodeEmpty: return "code section is empty";
    case Status::SectionsOverlap: return "sections overlap";
    case Status::FileTooSmall: return "file is truncated";
    case Status::PartitionTooSmall: return "image is larger than the engine partition";
    case Status::EntryOutsideCode: return "entry point is outside the code section";
    case Status::BssTooLarge: return "zero-data size is absurd";
  }
  return "invalid image";
}

}  // namespace pdf_header
