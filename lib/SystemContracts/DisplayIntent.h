#pragma once

#include <cstdint>

namespace contracts {

enum class RefreshIntent : uint8_t {
  FastPage,
  TextQuality,
  ImageQuality,
  RegionalChange,
  FullClean,
  StandbyFrame,
};

enum class DisplayWaveform : uint8_t {
  DU,
  GL16,
  GC16,
  GrayscaleClean,
};

struct DisplayPolicy {
  DisplayWaveform fastWaveform;
  DisplayWaveform textWaveform;
  DisplayWaveform imageWaveform;
  bool supportsRegionalUpdate;
  bool supportsStandbyFrame;
  uint32_t fullCleanEveryPages;
};

constexpr DisplayPolicy displayPolicyFor(bool plusBoard) {
  if (plusBoard) {
    // Plus panel qualification for standby/sleep is not complete; keep the
    // policy conservative and never advertise standby as supported.
    return DisplayPolicy{DisplayWaveform::DU, DisplayWaveform::GL16, DisplayWaveform::GC16,
                         false, false, 0};
  }
  return DisplayPolicy{DisplayWaveform::DU, DisplayWaveform::GL16, DisplayWaveform::GC16,
                       true, true, 32};
}

struct RefreshPlan {
  DisplayWaveform waveform;
  bool fullScreen;
  bool deferred;
  bool supported;
};

constexpr RefreshPlan planRefresh(RefreshIntent intent, const DisplayPolicy& policy,
                                  uint32_t pagesSinceClean, bool deviceBusy) {
  if (intent == RefreshIntent::StandbyFrame && !policy.supportsStandbyFrame) {
    return RefreshPlan{DisplayWaveform::GC16, true, false, false};
  }
  if (intent == RefreshIntent::RegionalChange && !policy.supportsRegionalUpdate) {
    return RefreshPlan{DisplayWaveform::GL16, true, false, false};
  }
  if (deviceBusy) {
    return RefreshPlan{DisplayWaveform::DU, false, true, true};
  }
  switch (intent) {
    case RefreshIntent::FastPage:
      return RefreshPlan{policy.fastWaveform, false, false, true};
    case RefreshIntent::TextQuality:
      if (policy.fullCleanEveryPages > 0 && pagesSinceClean >= policy.fullCleanEveryPages) {
        return RefreshPlan{DisplayWaveform::GC16, true, false, true};
      }
      return RefreshPlan{policy.textWaveform, false, false, true};
    case RefreshIntent::ImageQuality:
      return RefreshPlan{policy.imageWaveform, true, false, true};
    case RefreshIntent::RegionalChange:
      return RefreshPlan{DisplayWaveform::DU, false, false, true};
    case RefreshIntent::FullClean:
      return RefreshPlan{DisplayWaveform::GC16, true, false, true};
    case RefreshIntent::StandbyFrame:
      return RefreshPlan{DisplayWaveform::GC16, true, false, true};
  }
  return RefreshPlan{DisplayWaveform::GL16, true, false, false};
}

}  // namespace contracts
