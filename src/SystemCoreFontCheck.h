#pragma once

#include <cstdint>

// What an installed reading-core file means, decided apart from any storage.
//
// The shipped behaviour was: compare the SD file's size to the carrier, then trust a
// sidecar CRC, and otherwise conclude "no core". Two real failures came from that.
// (1) The sidecar write was never checked, so a good face with a lost marker read as
// absent -- the reader fell back to the embedded UI subset and drew tofu for
// characters the partition actually carried. (2) The downloadable 8,105 pack and this
// build's smaller carrier share one family name and one path, so "size differs" meant
// "re-inflate over the user's download". Deciding the two cases apart, and refusing to
// write on the second one, is the whole point of this header.
//
// Kept free of HAL/ESP includes so a host test can enumerate every combination;
// src/SystemCoreFont.cpp maps storage results onto Facts and acts on the Verdict.
namespace system_core_font {

enum class Verdict : uint8_t {
  Ready,           // marker agrees with the carrier: use it, write nothing
  RepairMarker,    // the bytes are the carrier's, the marker was lost: rewrite it, use it
  NotInstalled,    // no file, or no card: inflate and install the carrier
  ForeignSize,     // a different-length face: the user's wider download -- never overwrite
  ForeignContent,  // same length, different CRC: not ours -- never overwrite
  Unreadable,      // the content check could not run: refuse to certify either way
};

struct Facts {
  bool storageReady = false;
  bool fileExists = false;
  bool sizeMatches = false;    // SD file length == carrier rawSize
  bool markerPresent = false;  // the .core-crc sidecar parsed
  bool markerMatches = false;  // ... and equals the carrier rawCrc
  bool contentReadable = false;
  bool contentMatches = false;  // streamed CRC-32 of the file == carrier rawCrc
};

constexpr Verdict classify(const Facts& facts) {
  if (!facts.storageReady || !facts.fileExists) return Verdict::NotInstalled;
  if (!facts.sizeMatches) return Verdict::ForeignSize;
  if (facts.markerPresent && facts.markerMatches) return Verdict::Ready;
  // A missing or stale marker proves nothing about the bytes, and proving them costs
  // one streamed CRC. That is the cheap direction to be wrong in: repairing a marker
  // is free, discarding a working font is what users report as "still missing".
  if (!facts.contentReadable) return Verdict::Unreadable;
  if (!facts.contentMatches) return Verdict::ForeignContent;
  return Verdict::RepairMarker;
}

// True when the carrier may be written over what is on the card. Foreign faces are
// left alone: keeping a wider download working beats restoring a narrower one.
//
// The earlier comment here claimed the font-extra path "already registers that family on
// its own", which is only true for a face installed *through* FontExtras. A face that got
// onto the card another way -- released by a firmware build with a wider tier, restored from
// a backup, copied by hand -- is in neither the installed list nor the carrier verdict, so
// refusing to overwrite it used to also mean refusing to read it, and the device drew tofu
// while holding a better font than the one it wanted. facePresent() below is what closes
// that hole: never overwrite, but always use.
constexpr bool mayInstall(Verdict verdict) {
  return verdict == Verdict::NotInstalled || verdict == Verdict::Unreadable;
}

constexpr bool usable(Verdict verdict) {
  return verdict == Verdict::Ready || verdict == Verdict::RepairMarker;
}

// True when the card holds a readable core face under /fonts/CPYOSCJKCore, whether or not
// it is this build's carrier. This is the gate for *registering* it as a supplement; the
// gate for writing it is mayInstall(). The two sets are disjoint by construction: a verdict
// never both installs and reports a face it refuses to overwrite.
constexpr bool facePresent(Verdict verdict) {
  return verdict == Verdict::Ready || verdict == Verdict::RepairMarker ||
         verdict == Verdict::ForeignSize || verdict == Verdict::ForeignContent;
}

}  // namespace system_core_font
