#pragma once
// Host-test stub: only what src/network/CrossMuxEndpoints.h actually touches.
// It exists so the *shipped* mirror array can be compiled and inspected off-target
// instead of transcribed into the test -- a transcription is the drift this file is
// meant to catch.
#include <cstdint>
#include <string>

class CrossPointSettings {
 public:
  enum class ContentProfile : uint8_t { Global, China };
  ContentProfile contentProfile = ContentProfile::China;
  static CrossPointSettings& getInstance() {
    static CrossPointSettings instance;
    return instance;
  }
};

#define SETTINGS CrossPointSettings::getInstance()
