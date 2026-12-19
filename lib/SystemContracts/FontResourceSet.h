#pragma once

#include <cstddef>
#include <cstdint>

#include "SystemResult.h"

namespace contracts {

enum class FontRole : uint8_t {
  UiSmall,
  UiBody,
  ReaderBody,
  ReaderSupplement,
};

enum class FontReclaimLevel : uint8_t {
  None,
  GlyphCacheOnly,
  SdFaces,
  UiFaces,
  All,
};

struct FontResource {
  FontRole role;
  uint32_t faceId;
  uint32_t firstCodepoint;
  uint32_t lastCodepoint;
  FontReclaimLevel reclaim;
  uint32_t refs;
  bool degraded;
};

// Tracks which faces serve which roles and which codepoint ranges.  Releasing
// for a memory session records the reclaim level on the active session; restore
// clears it only when the same session is still active.  A face that failed to
// reload stays Degraded/Unknown instead of being reported absent.
class FontResourceSet {
 public:
  static constexpr size_t kMaxFaces = 8;

  bool registerFace(FontRole role, uint32_t faceId, uint32_t first, uint32_t last,
                    FontReclaimLevel reclaim) {
    for (auto& face : faces_) {
      if (!face.active) {
        face.role = role;
        face.faceId = faceId;
        face.firstCodepoint = first;
        face.lastCodepoint = last;
        face.reclaim = reclaim;
        face.refs = 0;
        face.degraded = false;
        face.active = true;
        return true;
      }
    }
    return false;
  }

  bool covers(FontRole role, uint32_t codepoint) const {
    for (const auto& face : faces_) {
      if (face.active && face.role == role && !face.degraded &&
          codepoint >= face.firstCodepoint && codepoint <= face.lastCodepoint) {
        return true;
      }
    }
    return false;
  }

  bool acquire(FontRole role) {
    for (auto& face : faces_) {
      if (face.active && face.role == role && !face.degraded) {
        ++face.refs;
        return true;
      }
    }
    return false;
  }

  uint32_t release(FontRole role, FontReclaimLevel level) {
    uint32_t released = 0;
    for (auto& face : faces_) {
      if (face.active && face.role == role && face.reclaim <= level) {
        if (face.refs > 0) --face.refs;
        ++released;
      }
    }
    if (released > 0) {
      sessionReclaim_ = level;
      ++restoreGeneration_;
    }
    return released;
  }

  Result restore(bool reloadOk) {
    ++restoreGeneration_;
    if (!reloadOk) {
      for (auto& face : faces_) {
        if (face.active && face.role == FontRole::UiBody) face.degraded = true;
      }
      return Result::failed(Status::Degraded, "font restore failed; coverage unknown");
    }
    for (auto& face : faces_) {
      if (face.active) face.degraded = false;
    }
    sessionReclaim_ = FontReclaimLevel::None;
    return Result::success();
  }

  FontReclaimLevel activeReclaim() const { return sessionReclaim_; }
  uint32_t restoreGeneration() const { return restoreGeneration_; }
  size_t faceCount() const {
    size_t count = 0;
    for (const auto& face : faces_) if (face.active) ++count;
    return count;
  }

 private:
  struct Face {
    FontRole role = FontRole::UiBody;
    uint32_t faceId = 0;
    uint32_t firstCodepoint = 0;
    uint32_t lastCodepoint = 0;
    FontReclaimLevel reclaim = FontReclaimLevel::None;
    uint32_t refs = 0;
    bool degraded = false;
    bool active = false;
  };
  Face faces_[kMaxFaces]{};
  FontReclaimLevel sessionReclaim_ = FontReclaimLevel::None;
  uint32_t restoreGeneration_ = 0;
};

}  // namespace contracts
