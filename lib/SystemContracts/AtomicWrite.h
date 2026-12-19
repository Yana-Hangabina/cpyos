#pragma once

#include <cstdint>

#include "SystemResult.h"

namespace contracts {

enum class AtomicWriteStage : uint8_t {
  WriteTemp,
  VerifyTemp,
  BackupExisting,
  ReplaceFinal,
  VerifyFinal,
  Cleanup,
};

// Filesystem operations supplied by the storage adapter.  The contract below
// owns the order and rollback; adapters only perform one primitive each.
struct AtomicWriteOps {
  virtual ~AtomicWriteOps() = default;
  virtual bool hasExisting() = 0;
  virtual bool writeTemp() = 0;
  virtual bool verifyTemp() = 0;
  virtual bool backupExisting() = 0;
  virtual bool replaceFinal() = 0;
  virtual bool verifyFinal() = 0;
  virtual bool restoreBackup() = 0;
  virtual void discardTemp() = 0;
};

// Temporary file + verification + backup + atomic rename.  A failure before the
// final replace leaves the previous data readable; a failed replace restores
// the backup.  Index/cache rebuilds may discard their output, never user data.
inline Result executeAtomicWrite(AtomicWriteOps& ops, AtomicWriteStage* failedAt = nullptr) {
  const bool hadExisting = ops.hasExisting();
  auto fail = [&](AtomicWriteStage stage, const char* why) {
    if (failedAt != nullptr) *failedAt = stage;
    ops.discardTemp();
    return Result::failed(Status::Corrupted, why);
  };

  if (!ops.writeTemp()) return fail(AtomicWriteStage::WriteTemp, "temp write failed");
  if (!ops.verifyTemp()) return fail(AtomicWriteStage::VerifyTemp, "temp verification failed");

  bool backedUp = false;
  if (hadExisting) {
    if (!ops.backupExisting()) {
      if (failedAt != nullptr) *failedAt = AtomicWriteStage::BackupExisting;
      ops.discardTemp();
      return Result::failed(Status::PermissionDenied, "backup failed; previous data untouched");
    }
    backedUp = true;
  }
  if (!ops.replaceFinal()) {
    if (failedAt != nullptr) *failedAt = AtomicWriteStage::ReplaceFinal;
    ops.discardTemp();
    if (backedUp && !ops.restoreBackup()) {
      return Result::failed(Status::Unknown, "replace failed and backup restore failed");
    }
    return Result::failed(Status::Corrupted, "replace failed; previous data restored");
  }
  if (!ops.verifyFinal()) {
    if (failedAt != nullptr) *failedAt = AtomicWriteStage::VerifyFinal;
    ops.discardTemp();
    if (backedUp && !ops.restoreBackup()) {
      return Result::failed(Status::Unknown, "final verification failed and backup restore failed");
    }
    return Result::failed(Status::Corrupted, "final verification failed; previous data restored");
  }
  return Result::success();
}

}  // namespace contracts
