#include "PinyinDb.h"

#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstdint>

namespace pinyin {

namespace {

constexpr const char* kTag = "PINYIN";
// Sanity bounds on the resource, not expectations: a smaller file cannot be a
// database, and a larger one is not something this build ever wrote.
constexpr size_t kMinBytes = 4 * 1024;
constexpr size_t kMaxBytes = 2 * 1024 * 1024;
constexpr size_t kChunkBytes = 16 * 1024;
// Other PSRAM users (fonts, JJWXC containers) keep working while this loads.
constexpr size_t kContiguousReserve = 64 * 1024;

}  // namespace

PinyinDb& PinyinDb::shared() {
  static PinyinDb instance;
  return instance;
}

bool PinyinDb::ensureLoaded() {
  if (tables_.valid()) return true;
  if (!Storage.exists(PINYIN_DB_PATH)) return false;  // the common case: no resource installed

  HalFile file;
  if (!Storage.openFileForRead(kTag, PINYIN_DB_PATH, file)) {
    LOG_ERR(kTag, "cannot open %s", PINYIN_DB_PATH);
    return false;
  }
  const uint64_t fileSize = file.fileSize64();
  if (fileSize < kMinBytes || fileSize > kMaxBytes) {
    LOG_ERR(kTag, "%s has implausible size %llu", PINYIN_DB_PATH, static_cast<unsigned long long>(fileSize));
    return false;
  }
  const size_t bytes = static_cast<size_t>(fileSize);
  if (!memory::psramHasHeadroom(bytes, bytes, kContiguousReserve)) {
    LOG_ERR(kTag, "no PSRAM headroom for %u bytes", static_cast<unsigned>(bytes));
    return false;
  }

  memory::ByteBuffer buffer = memory::makePsramByteBufferUninitializedNoThrow(bytes);
  if (!buffer) {
    LOG_ERR(kTag, "PSRAM allocation of %u bytes failed", static_cast<unsigned>(bytes));
    return false;
  }
  size_t total = 0;
  while (total < bytes) {
    const size_t want = std::min(kChunkBytes, bytes - total);
    const int got = file.read(buffer.get() + total, want);
    if (got <= 0) {
      LOG_ERR(kTag, "short read at %u of %u", static_cast<unsigned>(total), static_cast<unsigned>(bytes));
      return false;
    }
    total += static_cast<size_t>(got);
  }

  buffer_ = std::move(buffer);
  const PydbValidity validity = tables_.adopt(buffer_.get(), bytes);
  if (validity != PydbValidity::Ok) {
    LOG_ERR(kTag, "%s rejected: %s", PINYIN_DB_PATH, pydbValidityName(validity));
    release();
    return false;
  }
  LOG_INF(kTag, "loaded %s: %u bytes, %u syllables", PINYIN_DB_PATH, static_cast<unsigned>(bytes),
          static_cast<unsigned>(tables_.syllableCount()));
  return true;
}

void PinyinDb::release() {
  tables_ = PinyinTables{};
  buffer_.reset();
}

}  // namespace pinyin
