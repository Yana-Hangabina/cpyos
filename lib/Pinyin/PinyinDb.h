#pragma once

// Lazy, session-long loader for the SD-card Pinyin database (`/pinyin.dat`).
//
// The table is about 349 KB — several times the flash the project has left — so
// it ships on the card and is read into PSRAM on first use. Load happens on the
// main task and never falls back to internal RAM: without PSRAM there is no
// correct place to put it, so the feature is simply unavailable there (the C3
// builds), exactly like the JJWXC app's PSRAM gate.

#include <Memory.h>

#include "PinyinTables.h"

namespace pinyin {

class PinyinDb {
 public:
  static PinyinDb& shared();

  // Idempotent. Returns false when the card has no resource, PSRAM cannot
  // fund it, or validation (magic / structure / CRC) fails; callers treat all
  // three as "Pinyin features unavailable" and keep their old behaviour.
  bool ensureLoaded();
  bool loaded() const { return tables_.valid(); }
  const PinyinTables& tables() const { return tables_; }
  void release();

 private:
  memory::ByteBuffer buffer_;
  PinyinTables tables_;
};

}  // namespace pinyin
