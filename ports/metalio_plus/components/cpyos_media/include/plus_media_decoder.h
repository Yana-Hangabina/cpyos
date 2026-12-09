#pragma once

// Audio file decoders for the Metalio E-INK4 Plus.
//
// Everything here outputs 16 kHz mono int16 because the BH1098 mode-1 link is
// fixed at that rate (plus_audio_sample_rate()). Container/demux and decode run
// on the caller's worker task; no decoder touches the I2S path directly.

#include <cstddef>
#include <cstdint>

namespace plus_media {

enum class Codec : uint8_t { Unknown = 0, Wav, Opus, Mp3 };

// Embedded cover art, as stored in the file (JPEG or PNG bytes, not a bitmap).
// The payload lives in PSRAM; call reset() (or let it go out of scope) before
// the page closes. One picture at a time is all the player UI needs.
class CoverArt {
 public:
  CoverArt() = default;
  ~CoverArt() { reset(); }
  CoverArt(const CoverArt&) = delete;
  CoverArt& operator=(const CoverArt&) = delete;

  void reset();

  uint8_t* data = nullptr;
  size_t size = 0;
  bool jpeg = false;
  bool png = false;

  bool valid() const { return data != nullptr && size > 0; }
};

struct TrackInfo {
  Codec codec = Codec::Unknown;
  uint32_t sampleRate = 0;  // native rate as stored in the file
  uint8_t channels = 0;     // native channel count
  uint32_t totalFrames = 0; // 16 kHz mono output frames (0 when unknown)
};

class Decoder {
 public:
  virtual ~Decoder() = default;

  // Fill up to maxFrames 16 kHz mono samples. Returns >0 frames, 0 at EOF, or
  // a negative value on a decode/file error.
  virtual int read(int16_t* out, int maxFrames) = 0;

  virtual uint32_t positionFrames() const = 0;
  virtual uint32_t totalFrames() const = 0;
  virtual const TrackInfo& info() const = 0;

  // Absolute seek in 16 kHz output frames. Only WAV implements it today.
  virtual bool seek(uint32_t frame) {
    (void)frame;
    return false;
  }
  virtual bool seekable() const { return false; }
};

// path is an SD path such as "/music/track.mp3" (a leading "/sdcard" is also
// accepted). Returns nullptr and fills `error` when the file is missing or the
// container/codec is unsupported.
Decoder* openDecoder(const char* path, char* error, size_t errorCap);

// Extracts embedded cover art: MP3 ID3v2.3/2.4 APIC, OGG-Opus
// METADATA_BLOCK_PICTURE. WAV has no standard slot, so it never has one here.
// Returns false (and leaves `out` empty) when there is no picture, it is not
// JPEG/PNG, or it exceeds 2 MiB. Runs on the caller's task; the file is read
// from SD, so call it after the decoder worker has opened its own handle.
bool readCover(const char* path, CoverArt& out);

}  // namespace plus_media