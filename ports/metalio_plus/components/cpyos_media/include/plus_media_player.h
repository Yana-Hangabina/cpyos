#pragma once

// Background audio player for the Metalio E-INK4 Plus.
//
// One worker decodes a file on the SD card, resamples it to the BH1098's fixed
// 16 kHz mono link and feeds the shared output engine in plus_audio. The UI
// only calls play/stop/pause and polls the atomics; opening the file and the
// BH1098 handshake happen on the worker, never on the UI task.

#include <cstddef>
#include <cstdint>

#include "plus_media_decoder.h"

namespace plus_media {

enum class State : uint8_t { Idle = 0, Loading, Playing, Paused, Ended, Error };

// path is an SD path such as "/music/track.mp3". volume is 0..100 and becomes
// the media level; UI cues keep their own level.
bool play(const char* path, int volume);

// Stops and waits for the worker (bounded); safe to call when idle.
void stop();

// Pause/resume; pausing flushes queued PCM so the speaker goes quiet now.
void togglePause();
void setPaused(bool paused);
bool paused();

State state();
bool active();  // Loading, Playing or Paused

uint32_t positionFrames();  // 16 kHz output frames
uint32_t totalFrames();     // 0 when the container has no duration
uint32_t positionSeconds();
uint32_t durationSeconds();
Codec codec();
// Native rate/channels of the file being decoded (0 until the decoder has
// seen its first frame). Display only.
uint32_t sampleRate();
uint8_t channels();

// Seek by seconds (WAV today). Returns false for unsupported containers or
// while the worker is not in Playing/Paused.
bool seekSeconds(uint32_t seconds);
bool seekable();

void lastError(char* out, size_t cap);
void currentPath(char* out, size_t cap);

// Stops playback before the power manager cuts the rails.
void prepareForSleep();

}  // namespace plus_media