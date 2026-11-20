#pragma once

// Pure, host-testable parser for the PDF engine update manifest.  The device
// fetches this tiny text file, checks it is meant for the running firmware
// (appTag == the SHA-256 esptool stores at image offset 0xb0), and only then
// downloads the paired pdfmod.bin.  Keeping parsing here (no ESP/HTTP deps)
// lets a host test pin every field rule; the install itself reuses
// pdf_module::installFromSdFile, which re-validates the header + appTag before
// it erases anything, so a bad manifest can never overwrite a working engine.
//
// Line format (TAB-separated, trailing newline allowed):
//   url<TAB>size<TAB>sha256hex<TAB>appTaghex
//   - url: https:// asset location (the caller applies the gh-proxy shortlist)
//   - size: blob bytes, 512 .. 4 MiB (the pdfmod partition is 1.875 MiB)
//   - sha256hex: 64 hex chars, integrity of the downloaded blob
//   - appTaghex: 64 hex chars, SHA-256 of the firmware ELF this engine is for
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace pdf_engine {

constexpr uint64_t kMinBlobBytes = 512;
constexpr uint64_t kMaxBlobBytes = 4ull * 1024 * 1024;
constexpr size_t kMaxUrlBytes = 512;

struct Release {
  std::string url;
  uint64_t size = 0;
  std::array<uint8_t, 32> sha256{};
  std::array<uint8_t, 32> appTag{};
};

inline bool parseHexByte(const char* hex, uint8_t& out) {
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  const int hi = nib(hex[0]);
  const int lo = nib(hex[1]);
  if (hi < 0 || lo < 0) return false;
  out = static_cast<uint8_t>((hi << 4) | lo);
  return true;
}

// 64 hex chars -> 32 bytes.  Rejects any other length or a non-hex char.
inline bool parseHex32(const std::string& hex, std::array<uint8_t, 32>& out) {
  if (hex.size() != 64) return false;
  for (size_t i = 0; i < 32; ++i) {
    if (!parseHexByte(hex.data() + i * 2, out[i])) return false;
  }
  return true;
}

inline std::string hex32Lower(const std::array<uint8_t, 32>& bytes) {
  static const char* kDigits = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (const uint8_t b : bytes) {
    out.push_back(kDigits[b >> 4]);
    out.push_back(kDigits[b & 0x0F]);
  }
  return out;
}

// Accepts a single manifest line (surrounding whitespace/newline trimmed).
// Returns false on any malformed or out-of-range field, and never partially
// fills `out` on failure.
inline bool parseRelease(const std::string& text, Release& out) {
  std::string s = text;
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  size_t start = 0;
  while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
  s = s.substr(start);

  std::array<std::string, 4> fields;
  size_t n = 0;
  size_t fstart = 0;
  for (size_t i = 0; i <= s.size(); ++i) {
    if (i == s.size() || s[i] == '\t') {
      if (n >= 4) return false;  // too many fields
      fields[n++] = s.substr(fstart, i - fstart);
      fstart = i + 1;
    }
  }
  if (n != 4) return false;

  const std::string& url = fields[0];
  if (url.empty() || url.size() > kMaxUrlBytes) return false;
  if (url.rfind("https://", 0) != 0) return false;  // TLS only; the transport is wolfSSL
  // Reject control chars / embedded whitespace in the URL.
  for (const char c : url) {
    if (static_cast<unsigned char>(c) <= 0x20 || static_cast<unsigned char>(c) == 0x7F) return false;
  }

  char* end = nullptr;
  const unsigned long long size = std::strtoull(fields[1].c_str(), &end, 10);
  if (end == nullptr || *end != '\0' || size < kMinBlobBytes || size > kMaxBlobBytes) return false;

  Release cand;
  cand.url = url;
  cand.size = size;
  if (!parseHex32(fields[2], cand.sha256)) return false;
  if (!parseHex32(fields[3], cand.appTag)) return false;
  out = std::move(cand);
  return true;
}

// True when `release` is built for the running firmware image (its appTag equals
// the 32-byte ELF SHA the loader compares against).  A false here means the
// device should NOT download the blob -- it cannot be installed anyway.
inline bool isForRunningImage(const Release& release, const std::array<uint8_t, 32>& runningAppTag) {
  return release.appTag == runningAppTag;
}

}  // namespace pdf_engine
