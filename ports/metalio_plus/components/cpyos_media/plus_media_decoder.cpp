#include "plus_media_decoder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include <opus_decoder.h>
#include <opus_resampler.h>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#include "minimp3.h"

namespace plus_media {
namespace {

constexpr int kOutRate = 16000;
constexpr int kFifoFrames = 4096;
constexpr int kNativeChunk = 2048; /* native frames per refill */
constexpr size_t kPageCap = 16384;

void setError(char* error, size_t cap, const char* text) {
  if (error != nullptr && cap > 0) std::snprintf(error, cap, "%s", text);
}

uint32_t rd32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t rd16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
uint64_t rd64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}

/* Device paths from the file browser are FULL logical paths (up to the 500-char
 * name buffer), so the mount-prefixed form must fit comfortably: a silently
 * truncated path used to surface as "file not found" on a file that existed. */
constexpr size_t kPathCap = 768;

FILE* openSd(const char* path, char* error = nullptr, size_t errorCap = 0) {
  /* Host tests pass a real path; the device paths are relative to the FATFS
   * mount. Trying the path as-is first keeps the host decoder test honest. */
  FILE* direct = std::fopen(path, "rb");
  if (direct != nullptr) return direct;

  char full[kPathCap];
  int written = 0;
  if (std::strncmp(path, "/sdcard/", 8) == 0) {
    written = std::snprintf(full, sizeof(full), "%s", path);
  } else if (path[0] == '/') {
    written = std::snprintf(full, sizeof(full), "/sdcard%s", path);
  } else {
    written = std::snprintf(full, sizeof(full), "/sdcard/%s", path);
  }
  if (written < 0 || static_cast<size_t>(written) >= sizeof(full)) {
    setError(error, errorCap, "path too long");
    return nullptr;
  }
  FILE* f = std::fopen(full, "rb");
  if (f == nullptr) setError(error, errorCap, "file not found");
  return f;
}

uint32_t fileSize(FILE* f) {
  const long here = std::ftell(f);
  if (here < 0) return 0;
  if (std::fseek(f, 0, SEEK_END) != 0) return 0;
  const long end = std::ftell(f);
  (void)std::fseek(f, here, SEEK_SET);
  return end > 0 ? static_cast<uint32_t>(end) : 0;
}

/* ------------------------------------------------------------ cover art --- */
/* A cover is only ever a thumbnail source: 2 MiB of JPEG/PNG is already far
 * beyond what the player card can show, and the transient PSRAM budget (the
 * decode packet + the payload) must stay small enough to coexist with a
 * running decoder and the render scratch. */
constexpr size_t kMaxCoverBytes = 2u * 1024u * 1024u;
constexpr size_t kMaxTagsPacket = 1024u * 1024u;

bool allocCover(CoverArt& out, size_t bytes) {
  if (bytes == 0 || bytes > kMaxCoverBytes) return false;
  out.reset();
  out.data = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (out.data == nullptr) return false;
  out.size = bytes;
  return true;
}

/* The APIC mime string is advisory: files lie, and some taggers write
 * "image/jpg" or nothing at all. The magic bytes decide. */
void sniffCoverType(CoverArt& out) {
  out.jpeg = false;
  out.png = false;
  if (out.data == nullptr || out.size < 8) return;
  if (out.data[0] == 0xFF && out.data[1] == 0xD8 && out.data[2] == 0xFF) {
    out.jpeg = true;
  } else if (std::memcmp(out.data, "\x89PNG\r\n\x1a\n", 8) == 0) {
    out.png = true;
  }
}

uint32_t syncSafe32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0] & 0x7F) << 21) | (static_cast<uint32_t>(p[1] & 0x7F) << 14) |
         (static_cast<uint32_t>(p[2] & 0x7F) << 7) | static_cast<uint32_t>(p[3] & 0x7F);
}

uint32_t be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

/* MP3: walk the ID3v2 frame list and pull APIC. v2.3 sizes are big-endian,
 * v2.4 syncsafe; compressed/encrypted/unsynchronised frames are skipped
 * because decoding them would mean implementing the whole tag machinery. */
bool readMp3Cover(FILE* f, CoverArt& out) {
  uint8_t hdr[10];
  if (std::fseek(f, 0, SEEK_SET) != 0 || std::fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) return false;
  if (std::memcmp(hdr, "ID3", 3) != 0) return false;
  const uint8_t major = hdr[3];
  const uint8_t flags = hdr[5];
  if (major != 3 && major != 4) return false;
  if (flags & 0x80) return false; /* whole-tag unsynchronisation */

  const long tagEnd = 10 + static_cast<long>(syncSafe32(hdr + 6));
  long pos = 10;
  if (flags & 0x40) { /* extended header */
    uint8_t ext[4];
    if (std::fseek(f, pos, SEEK_SET) != 0 || std::fread(ext, 1, sizeof(ext), f) != sizeof(ext)) return false;
    const uint32_t skip = (major == 4) ? syncSafe32(ext) : be32(ext);
    if (skip < 4 || static_cast<long>(skip) > tagEnd - pos) return false;
    pos += static_cast<long>(skip);
  }

  for (int guard = 0; guard < 256 && pos + 10 <= tagEnd; ++guard) {
    uint8_t fh[10];
    if (std::fseek(f, pos, SEEK_SET) != 0 || std::fread(fh, 1, sizeof(fh), f) != sizeof(fh)) return false;
    if (fh[0] == 0) break; /* padding */
    const uint32_t size = (major == 4) ? syncSafe32(fh + 4) : be32(fh + 4);
    const long body = pos + 10;
    if (size == 0 || static_cast<long>(size) > tagEnd - body) return false;
    if (std::memcmp(fh, "APIC", 4) == 0) {
      const bool encoded = (major == 4) ? (fh[9] & 0x0E) != 0 : (fh[9] & 0xC0) != 0;
      if (encoded) return false;
      uint8_t prefix[512];
      const size_t want = std::min<size_t>(size, sizeof(prefix));
      if (std::fseek(f, body, SEEK_SET) != 0 || std::fread(prefix, 1, want, f) != want) return false;
      const uint8_t encoding = prefix[0];
      size_t i = 1;
      while (i < want && prefix[i] != 0) ++i; /* mime, latin-1 */
      if (i >= want) return false;
      ++i; /* NUL */
      if (i >= want) return false;
      ++i; /* picture type */
      if (encoding == 1 || encoding == 2) { /* UTF-16 description, double NUL */
        while (i + 1 < want && !(prefix[i] == 0 && prefix[i + 1] == 0)) i += 2;
        if (i + 1 >= want) return false;
        i += 2;
      } else {
        while (i < want && prefix[i] != 0) ++i;
        if (i >= want) return false;
        ++i;
      }
      if (static_cast<long>(i) >= static_cast<long>(size)) return false;
      const size_t payload = size - i;
      if (!allocCover(out, payload)) return false;
      if (std::fseek(f, body + static_cast<long>(i), SEEK_SET) != 0 ||
          std::fread(out.data, 1, payload, f) != payload) {
        out.reset();
        return false;
      }
      sniffCoverType(out);
      if (!out.jpeg && !out.png) out.reset();
      return out.valid();
    }
    pos = body + static_cast<long>(size);
  }
  return false;
}

/* Walks Ogg pages segment by segment so a tags packet carrying a cover does
 * not need a page-sized (up to 64 KiB) buffer. */
class OggCursor {
 public:
  explicit OggCursor(FILE* f) : f_(f) {}

  /* Copies the next packet into dst (up to cap bytes). `overflow` reports a
   * packet longer than cap: the rest is skipped so the stream stays aligned. */
  bool readPacket(uint8_t* dst, size_t cap, size_t& len, bool& overflow) {
    len = 0;
    overflow = false;
    for (;;) {
      if (seg_ >= segs_ && !nextPage()) return false;
      if (segLeft_ > 0) {
        const size_t room = cap - len;
        const int take = static_cast<int>(std::min<size_t>(static_cast<size_t>(segLeft_), room));
        if (take > 0 && std::fread(dst + len, 1, static_cast<size_t>(take), f_) != static_cast<size_t>(take)) {
          return false;
        }
        if (take < segLeft_) {
          if (std::fseek(f_, segLeft_ - take, SEEK_CUR) != 0) return false;
          overflow = true;
        }
        len += static_cast<size_t>(take);
      }
      const int lace = lacing_[seg_];
      ++seg_;
      if (lace < 255) { /* packet ends in this segment */
        segLeft_ = (seg_ < segs_) ? lacing_[seg_] : 0;
        return true;
      }
      if (seg_ >= segs_) {
        if (!nextPage()) return false;
      } else {
        segLeft_ = lacing_[seg_];
      }
    }
  }

 private:
  bool nextPage() {
    for (;;) {
      uint8_t hdr[27];
      if (std::fread(hdr, 1, sizeof(hdr), f_) != sizeof(hdr)) return false;
      if (std::memcmp(hdr, "OggS", 4) != 0) return false;
      segs_ = hdr[26];
      if (segs_ <= 0) continue;
      if (std::fread(lacing_, 1, static_cast<size_t>(segs_), f_) != static_cast<size_t>(segs_)) return false;
      seg_ = 0;
      segLeft_ = lacing_[0];
      return true;
    }
  }

  FILE* f_;
  uint8_t lacing_[255] = {};
  int segs_ = 0;
  int seg_ = 0;
  int segLeft_ = 0;
};

int base64Value(uint8_t c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

/* METADATA_BLOCK_PICTURE is a base64 FLAC picture block. Decode into one PSRAM
 * buffer and compact the picture payload to the front of it. */
bool decodePictureBlock(const uint8_t* text, size_t len, CoverArt& out) {
  const size_t capacity = (len / 4) * 3 + 3;
  if (capacity <= 32 || capacity > kMaxCoverBytes + 4096) return false;
  auto* raw = static_cast<uint8_t*>(heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (raw == nullptr) return false;

  size_t written = 0;
  uint32_t acc = 0;
  int bits = 0;
  for (size_t i = 0; i < len; ++i) {
    if (text[i] == '=') break;
    const int v = base64Value(text[i]);
    if (v < 0) continue; /* padding/newlines are not an error */
    acc = (acc << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (written >= capacity) {
        heap_caps_free(raw);
        return false;
      }
      raw[written++] = static_cast<uint8_t>((acc >> bits) & 0xFF);
    }
  }

  bool ok = false;
  if (written >= 32) {
    size_t p = 4; /* picture type */
    const uint32_t mimeLen = be32(raw + p);
    p += 4;
    if (mimeLen <= written - p) {
      p += mimeLen;
      if (written - p >= 4) {
        const uint32_t descLen = be32(raw + p);
        p += 4;
        if (descLen <= written - p) {
          p += descLen;
          if (written - p >= 20) {
            p += 16; /* width, height, depth, colours */
            const uint32_t dataLen = be32(raw + p);
            p += 4;
            if (dataLen > 0 && dataLen <= written - p && dataLen <= kMaxCoverBytes) {
              std::memmove(raw, raw + p, dataLen);
              out.reset();
              out.data = raw;
              out.size = dataLen;
              sniffCoverType(out);
              ok = out.jpeg || out.png;
              if (!ok) {
                out.reset();
              }
              raw = nullptr;
            }
          }
        }
      }
    }
  }
  if (raw != nullptr) heap_caps_free(raw);
  return ok;
}

bool readOggCover(FILE* f, CoverArt& out) {
  if (std::fseek(f, 0, SEEK_SET) != 0) return false;

  auto* tags = static_cast<uint8_t*>(heap_caps_malloc(kMaxTagsPacket, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (tags == nullptr) return false;
  struct FreeGuard {
    uint8_t* p;
    ~FreeGuard() { heap_caps_free(p); }
  } guard{tags};

  OggCursor cursor(f);
  uint8_t head[64];
  size_t len = 0;
  bool overflow = false;
  if (!cursor.readPacket(head, sizeof(head), len, overflow)) return false;
  if (len < 19 || std::memcmp(head, "OpusHead", 8) != 0) return false;
  if (!cursor.readPacket(tags, kMaxTagsPacket, len, overflow)) return false;
  if (overflow || len < 16 || std::memcmp(tags, "OpusTags", 8) != 0) return false;

  size_t p = 8;
  if (len - p < 4) return false;
  const uint32_t vendorLen = rd32(tags + p);
  p += 4;
  if (vendorLen > len - p) return false;
  p += vendorLen;
  if (len - p < 4) return false;
  const uint32_t count = rd32(tags + p);
  p += 4;

  static constexpr char kKey[] = "METADATA_BLOCK_PICTURE=";
  constexpr size_t kKeyLen = sizeof(kKey) - 1;
  for (uint32_t i = 0; i < count && len - p >= 4; ++i) {
    const uint32_t entryLen = rd32(tags + p);
    p += 4;
    if (entryLen > len - p) return false;
    if (entryLen > kKeyLen && std::memcmp(tags + p, kKey, kKeyLen) == 0) {
      return decodePictureBlock(tags + p + kKeyLen, entryLen - kKeyLen, out);
    }
    p += entryLen;
  }
  return false;
}

/* Linear interpolation with a one-sample carry across blocks. It is used for
 * the rates SILK does not cover (11.025/22.05/32/44.1 kHz). The speaker is a
 * 16 kHz mono path, so this is a speech/audiobook resampler, not a mastering
 * one. */
class LinearResampler {
 public:
  void configure(int inRate, int outRate) {
    inRate_ = inRate;
    outRate_ = outRate;
    ratio_ = static_cast<double>(inRate) / static_cast<double>(outRate);
    base_ = 0;
    len_ = 0;
    next_ = 0.0;
    eof_ = false;
  }

  void reset() { configure(inRate_, outRate_); }

  int process(const int16_t* in, int n, int16_t* out, int maxOut) {
    int written = 0;
    int consumed = 0;
    for (;;) {
      if (consumed < n && len_ < kCap) {
        const int k = std::min(n - consumed, kCap - len_);
        std::memcpy(buf_ + len_, in + consumed, static_cast<size_t>(k) * sizeof(int16_t));
        len_ += k;
        consumed += k;
      }

      const double limit = eof_ ? static_cast<double>(base_ + len_) : static_cast<double>(base_ + len_ - 1);
      while (next_ < limit && written < maxOut) {
        const int i = static_cast<int>(next_ - base_);
        if (i < 0 || i >= len_) break;
        const int j = (i + 1 < len_) ? i + 1 : i;
        const double frac = next_ - base_ - i;
        const double v = buf_[i] + (buf_[j] - buf_[i]) * frac;
        out[written++] = static_cast<int16_t>(std::lround(v));
        next_ += ratio_;
      }

      int drop = static_cast<int>(next_) - base_ - 1;
      if (drop > 0) {
        if (drop > len_) drop = len_;
        std::memmove(buf_, buf_ + drop, static_cast<size_t>(len_ - drop) * sizeof(int16_t));
        len_ -= drop;
        base_ += drop;
      }

      if (consumed >= n) break;
      if (len_ >= kCap && written >= maxOut) break;
    }
    return written;
  }

  /* Emit the last fractional interval at EOF. */
  int finish(int16_t* out, int maxOut) {
    eof_ = true;
    return process(nullptr, 0, out, maxOut);
  }

  int outputSamples(int inputSamples) const {
    if (inRate_ <= 0) return inputSamples;
    return inputSamples * outRate_ / inRate_ + 1;
  }

 private:
  static constexpr int kCap = 4096;
  int inRate_ = kOutRate;
  int outRate_ = kOutRate;
  double ratio_ = 1.0;
  int16_t buf_[kCap];
  int len_ = 0;
  int64_t base_ = 0;
  double next_ = 0.0;
  bool eof_ = false;
};

class Resampler {
 public:
  bool configure(int inRate, int outRate) {
    inRate_ = inRate;
    outRate_ = outRate;
    pass_ = (inRate == outRate);
    silk_ = false;
    if (pass_) return true;
    /* SILK covers these natively and has a proper anti-alias filter. */
    if (inRate == 8000 || inRate == 12000 || inRate == 24000 || inRate == 48000) {
      silk_ = true;
      silkImpl_.Configure(inRate, outRate);
      return true;
    }
    linear_.configure(inRate, outRate);
    return true;
  }

  int process(const int16_t* in, int n, int16_t* out, int maxOut) {
    if (pass_) {
      const int k = std::min(n, maxOut);
      std::memcpy(out, in, static_cast<size_t>(k) * sizeof(int16_t));
      return k;
    }
    if (silk_) {
      const int want = silkImpl_.GetOutputSamples(n);
      if (want > maxOut) return 0; /* caller must size the scratch by outputSamples() */
      silkImpl_.Process(in, n, out);
      return want;
    }
    return linear_.process(in, n, out, maxOut);
  }

  int finish(int16_t* out, int maxOut) {
    if (pass_ || silk_) return 0;
    return linear_.finish(out, maxOut);
  }

  int outputSamples(int n) const {
    if (pass_) return n;
    if (silk_) return silkImpl_.GetOutputSamples(n);
    return linear_.outputSamples(n);
  }

  void reset() {
    if (pass_) return;
    if (silk_) {
      silkImpl_.Configure(inRate_, outRate_);
    } else {
      linear_.reset();
    }
  }

 private:
  int inRate_ = kOutRate;
  int outRate_ = kOutRate;
  bool pass_ = true;
  bool silk_ = false;
  OpusResampler silkImpl_;
  LinearResampler linear_;
};

class BaseDecoder : public Decoder {
 public:
  /* The decoders carry tens of KiB of scratch buffers. Keep the objects (and
   * those buffers) in PSRAM: internal RAM is the scarce pool on this board. */
  static void* operator new(size_t n, const std::nothrow_t&) noexcept {
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  static void operator delete(void* p) noexcept { heap_caps_free(p); }
  static void operator delete(void* p, const std::nothrow_t&) noexcept { heap_caps_free(p); }

  ~BaseDecoder() override {
    if (f_ != nullptr) std::fclose(f_);
  }

  int read(int16_t* out, int maxFrames) override {
    if (out == nullptr || maxFrames <= 0) return -1;
    int done = 0;
    while (done < maxFrames) {
      if (fifoCount_ == 0) {
        if (eof_ || failed_) break;
        const int before = fifoCount_;
        (void)refill();
        if (fifoCount_ == before) {
          if (eof_ || failed_) break;
          continue;
        }
      }
      const int k = std::min(fifoCount_, maxFrames - done);
      for (int i = 0; i < k; ++i) {
        out[done + i] = fifo_[(fifoHead_ + i) % kFifoFrames];
      }
      fifoHead_ = (fifoHead_ + k) % kFifoFrames;
      fifoCount_ -= k;
      done += k;
    }
    if (done > 0) position_ += static_cast<uint32_t>(done);
    return failed_ ? -1 : done;
  }

  uint32_t positionFrames() const override { return position_; }
  uint32_t totalFrames() const override { return info_.totalFrames; }
  const TrackInfo& info() const override { return info_; }

 protected:
  bool push(const int16_t* pcm, int n) {
    if (n <= 0) return true;
    if (fifoCount_ + n > kFifoFrames) n = kFifoFrames - fifoCount_;
    for (int i = 0; i < n; ++i) {
      fifo_[(fifoHead_ + fifoCount_) % kFifoFrames] = pcm[i];
      ++fifoCount_;
    }
    return true;
  }

  bool pushResampled(const int16_t* mono, int n) {
    if (n <= 0) return true;
    const int want = res_.outputSamples(n);
    if (want > static_cast<int>(sizeof(scratch_) / sizeof(scratch_[0]))) return false;
    const int got = res_.process(mono, n, scratch_, want);
    return push(scratch_, got);
  }

  bool finishResampler() {
    const int got = res_.finish(scratch_, static_cast<int>(sizeof(scratch_) / sizeof(scratch_[0])));
    return push(scratch_, got);
  }

  /* Returns true when it produced samples or reached EOF. */
  virtual bool refill() = 0;

  FILE* f_ = nullptr;
  Resampler res_;
  TrackInfo info_;
  uint32_t position_ = 0;
  bool eof_ = false;
  bool failed_ = false;
  int16_t fifo_[kFifoFrames];
  int fifoHead_ = 0;
  int fifoCount_ = 0;
  int16_t scratch_[8192];
};

class WavDecoder final : public BaseDecoder {
 public:
  static WavDecoder* open(FILE* f, char* error, size_t cap) {
    uint8_t hdr[12];
    if (std::fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || std::memcmp(hdr, "RIFF", 4) != 0 ||
        std::memcmp(hdr + 8, "WAVE", 4) != 0) {
      setError(error, cap, "not a RIFF/WAVE file");
      return nullptr;
    }

    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    uint32_t dataStart = 0;
    uint32_t dataBytes = 0;
    bool haveFmt = false;

    for (int guard = 0; guard < 64; ++guard) {
      uint8_t chunk[8];
      if (std::fread(chunk, 1, sizeof(chunk), f) != sizeof(chunk)) break;
      const uint32_t size = rd32(chunk + 4);
      const long body = std::ftell(f);
      if (std::memcmp(chunk, "fmt ", 4) == 0) {
        uint8_t fmt[40] = {0};
        const size_t want = std::min<size_t>(size, sizeof(fmt));
        if (std::fread(fmt, 1, want, f) != want) break;
        format = rd16(fmt);
        channels = rd16(fmt + 2);
        rate = rd32(fmt + 4);
        bits = rd16(fmt + 14);
        if (format == 0xFFFE && size >= 26) {
          /* WAVE_FORMAT_EXTENSIBLE: the sub-format GUID starts at 24. */
          format = rd16(fmt + 24);
        }
        haveFmt = true;
        if (std::fseek(f, body + static_cast<long>(size) + (size & 1), SEEK_SET) != 0) break;
        continue;
      }
      if (std::memcmp(chunk, "data", 4) == 0) {
        dataStart = static_cast<uint32_t>(body);
        dataBytes = size;
        break;
      }
      if (std::fseek(f, body + static_cast<long>(size) + (size & 1), SEEK_SET) != 0) break;
    }

    if (!haveFmt || dataStart == 0 || dataBytes < 2) {
      setError(error, cap, "WAV has no fmt/data chunk");
      return nullptr;
    }
    if (dataBytes == 0xFFFFFFFFu) {
      const uint32_t end = fileSize(f);
      dataBytes = end > dataStart ? end - dataStart : 0;
    }
    if (format != 1) {
      setError(error, cap, "WAV is not PCM");
      return nullptr;
    }
    if ((channels != 1 && channels != 2) || rate < 8000 || rate > 48000 ||
        (bits != 8 && bits != 16 && bits != 24 && bits != 32)) {
      setError(error, cap, "unsupported WAV layout");
      return nullptr;
    }

    auto* d = new (std::nothrow) WavDecoder();
    if (d == nullptr) {
      setError(error, cap, "no PSRAM for the WAV decoder");
      return nullptr;
    }
    d->f_ = f;
    d->format_ = format;
    d->channels_ = channels;
    d->bits_ = bits;
    d->rate_ = rate;
    d->dataStart_ = dataStart;
    d->dataBytes_ = dataBytes;
    d->blockAlign_ = static_cast<uint16_t>(channels * (bits / 8));
    d->info_.codec = Codec::Wav;
    d->info_.sampleRate = rate;
    d->info_.channels = static_cast<uint8_t>(channels);
    const uint64_t nativeFrames = dataBytes / d->blockAlign_;
    d->info_.totalFrames = static_cast<uint32_t>(nativeFrames * kOutRate / rate);
    d->res_.configure(rate, kOutRate);
    if (std::fseek(f, static_cast<long>(dataStart), SEEK_SET) != 0) {
      setError(error, cap, "cannot seek to WAV data");
      delete d;
      return nullptr;
    }
    return d;
  }

  bool seekable() const override { return true; }

  bool seek(uint32_t frame) override {
    if (blockAlign_ == 0) return false;
    const uint64_t native = static_cast<uint64_t>(frame) * rate_ / kOutRate;
    const uint64_t offset = native * blockAlign_;
    if (offset > dataBytes_) return false;
    if (std::fseek(f_, static_cast<long>(dataStart_ + offset), SEEK_SET) != 0) return false;
    pos_ = static_cast<uint32_t>(offset);
    res_.reset();
    fifoHead_ = fifoCount_ = 0;
    position_ = frame;
    eof_ = false;
    failed_ = false;
    return true;
  }

 private:
  WavDecoder() = default;

  bool refill() override {
    if (pos_ >= dataBytes_) {
      if (!drained_) {
        finishResampler();
        drained_ = true;
      }
      eof_ = true;
      return true;
    }

    const int bytesPerSample = (bits_ + 7) / 8;
    const int freeOut = kFifoFrames - fifoCount_;
    if (freeOut < 64) return false;

    int frames = static_cast<int>(dataBytes_ - pos_) / blockAlign_;
    frames = std::min(frames, kNativeChunk);
    frames = std::min(frames, freeOut * rate_ / kOutRate);
    if (frames <= 0) return false;

    const size_t bytes = static_cast<size_t>(frames) * blockAlign_;
    if (std::fread(raw_, 1, bytes, f_) != bytes) {
      failed_ = true;
      return false;
    }
    pos_ += static_cast<uint32_t>(bytes);

    int16_t* mono = mono_;
    for (int i = 0; i < frames; ++i) {
      const uint8_t* p = raw_ + static_cast<size_t>(i) * blockAlign_;
      int32_t sum = 0;
      for (int c = 0; c < channels_; ++c) {
        const uint8_t* s = p + c * bytesPerSample;
        int32_t v = 0;
        if (bits_ == 8) {
          v = (static_cast<int32_t>(s[0]) - 128) << 8;
        } else if (bits_ == 16) {
          v = static_cast<int16_t>(rd16(s));
        } else if (bits_ == 24) {
          int32_t x = static_cast<int32_t>(s[0]) | (static_cast<int32_t>(s[1]) << 8) |
                      (static_cast<int32_t>(s[2]) << 16);
          if (x & 0x800000) x |= static_cast<int32_t>(0xFF000000);
          v = x >> 8;
        } else {
          v = static_cast<int32_t>(rd32(s)) >> 16;
        }
        sum += v;
      }
      mono[i] = static_cast<int16_t>(sum / channels_);
    }
    return pushResampled(mono, frames);
  }

  int format_ = 0;
  int channels_ = 0;
  int bits_ = 0;
  int rate_ = 0;
  uint16_t blockAlign_ = 0;
  uint32_t dataStart_ = 0;
  uint32_t dataBytes_ = 0;
  uint32_t pos_ = 0;
  bool drained_ = false;
  uint8_t raw_[kNativeChunk * 8];
  int16_t mono_[kNativeChunk];
};

class Mp3Decoder final : public BaseDecoder {
 public:
  static Mp3Decoder* open(FILE* f, char* error, size_t cap) {
    const uint32_t size = fileSize(f);
    uint32_t start = 0;
    uint8_t id3[10];
    if (std::fread(id3, 1, sizeof(id3), f) == sizeof(id3) && std::memcmp(id3, "ID3", 3) == 0) {
      const uint32_t tag = (static_cast<uint32_t>(id3[6] & 0x7F) << 21) |
                           (static_cast<uint32_t>(id3[7] & 0x7F) << 14) |
                           (static_cast<uint32_t>(id3[8] & 0x7F) << 7) |
                           static_cast<uint32_t>(id3[9] & 0x7F);
      start = 10 + tag;
      if (start >= size) {
        setError(error, cap, "MP3 tag runs past EOF");
        return nullptr;
      }
    }
    if (std::fseek(f, static_cast<long>(start), SEEK_SET) != 0) {
      setError(error, cap, "cannot seek MP3 data");
      return nullptr;
    }

    auto* d = new (std::nothrow) Mp3Decoder();
    if (d == nullptr) {
      setError(error, cap, "no PSRAM for the MP3 decoder");
      return nullptr;
    }
    d->f_ = f;
    d->dataStart_ = start;
    d->info_.codec = Codec::Mp3;
    mp3dec_init(&d->dec_);
    return d;
  }

 private:
  Mp3Decoder() = default;

  void configureFromFrame(const mp3dec_frame_info_t& info) {
    if (info.hz > 0 && info.channels > 0) {
      if (static_cast<uint32_t>(info.hz) != info_.sampleRate) {
        info_.sampleRate = static_cast<uint32_t>(info.hz);
        info_.channels = static_cast<uint8_t>(info.channels);
        res_.configure(info.hz, kOutRate);
      }
      if (info.bitrate_kbps > 0 && info_.totalFrames == 0) {
        const uint32_t end = fileSize(f_);
        const uint64_t bits = static_cast<uint64_t>(end - dataStart_) * 8;
        const uint64_t ms = bits / static_cast<uint64_t>(info.bitrate_kbps);
        info_.totalFrames = static_cast<uint32_t>(ms * kOutRate / 1000);
      }
    }
  }

  bool fillInput() {
    if (inPos_ > 0) {
      std::memmove(inBuf_, inBuf_ + inPos_, static_cast<size_t>(inLen_ - inPos_));
      inLen_ -= inPos_;
      inPos_ = 0;
    }
    if (inLen_ >= static_cast<int>(sizeof(inBuf_))) return false;
    const size_t got = std::fread(inBuf_ + inLen_, 1, sizeof(inBuf_) - static_cast<size_t>(inLen_), f_);
    inLen_ += static_cast<int>(got);
    eofInput_ = (got == 0);
    return got > 0;
  }

  bool refill() override {
    for (;;) {
      if (inLen_ - inPos_ < 2048 && !eofInput_) fillInput();
      if (inLen_ - inPos_ <= 0) {
        if (!drained_) {
          finishResampler();
          drained_ = true;
        }
        eof_ = true;
        return true;
      }

      const int samples =
          mp3dec_decode_frame(&dec_, inBuf_ + inPos_, inLen_ - inPos_, pcm_, &frameInfo_);
      if (frameInfo_.frame_bytes > 0) {
        inPos_ += frameInfo_.frame_bytes;
        configureFromFrame(frameInfo_);
      }
      if (samples > 0) {
        const int channels = frameInfo_.channels > 0 ? frameInfo_.channels : 1;
        for (int i = 0; i < samples; ++i) {
          int32_t sum = 0;
          for (int c = 0; c < channels; ++c) sum += pcm_[i * channels + c];
          mono_[i] = static_cast<int16_t>(sum / channels);
        }
        return pushResampled(mono_, samples);
      }
      if (frameInfo_.frame_bytes == 0) {
        if (eofInput_) {
          if (!drained_) {
            finishResampler();
            drained_ = true;
          }
          eof_ = true;
          return true;
        }
        /* The sync word straddled the buffer; make room and read more. */
        if (inPos_ > 0) {
          std::memmove(inBuf_, inBuf_ + inPos_, static_cast<size_t>(inLen_ - inPos_));
          inLen_ -= inPos_;
          inPos_ = 0;
        }
        if (!fillInput()) {
          if (!drained_) {
            finishResampler();
            drained_ = true;
          }
          eof_ = true;
          return true;
        }
      }
    }
  }

  mp3dec_t dec_{};
  mp3dec_frame_info_t frameInfo_{};
  uint8_t inBuf_[8192];
  int inLen_ = 0;
  int inPos_ = 0;
  bool eofInput_ = false;
  bool drained_ = false;
  uint32_t dataStart_ = 0;
  int16_t pcm_[MINIMP3_MAX_SAMPLES_PER_FRAME];
  int16_t mono_[1152];
};

class OggDecoder final : public BaseDecoder {
 public:
  static OggDecoder* open(FILE* f, char* error, size_t cap) {
    auto* d = new (std::nothrow) OggDecoder();
    if (d == nullptr) {
      setError(error, cap, "no PSRAM for the OGG decoder");
      return nullptr;
    }
    d->f_ = f;
    d->page_ = static_cast<uint8_t*>(heap_caps_malloc(kPageCap, MALLOC_CAP_SPIRAM));
    if (d->page_ == nullptr) {
      setError(error, cap, "no PSRAM for the OGG page buffer");
      delete d;
      return nullptr;
    }
    d->info_.codec = Codec::Opus;
    if (!d->scanDuration()) {
      setError(error, cap, "invalid OGG/Opus stream");
      delete d;
      return nullptr;
    }
    if (std::fseek(f, 0, SEEK_SET) != 0) {
      setError(error, cap, "cannot rewind OGG");
      delete d;
      return nullptr;
    }
    return d;
  }

  ~OggDecoder() override {
    if (opus_ != nullptr) opus_decoder_destroy(opus_);
    if (page_ != nullptr) heap_caps_free(page_);
  }

  bool seekable() const override { return false; }

 private:
  OggDecoder() = default;

  bool readPage() {
    uint8_t hdr[27];
    if (std::fread(hdr, 1, sizeof(hdr), f_) != sizeof(hdr)) return false;
    if (std::memcmp(hdr, "OggS", 4) != 0) return false;
    segments_ = hdr[26];
    if (segments_ > 0 &&
        std::fread(lacing_, 1, static_cast<size_t>(segments_), f_) != static_cast<size_t>(segments_)) {
      return false;
    }
    size_t body = 0;
    for (int i = 0; i < segments_; ++i) body += lacing_[i];
    if (body > kPageCap) return false;
    if (body > 0 && std::fread(page_, 1, body, f_) != body) return false;
    segIndex_ = 0;
    bodyPos_ = 0;
    return true;
  }

  /* Assemble one packet across page boundaries. Returns false at EOF or on a
   * malformed page. Large packets (OpusTags with cover art) are skipped rather
   * than truncated into the decoder. */
  bool nextPacket() {
    packetLen_ = 0;
    packetOverflow_ = false;
    packetContinues_ = false;
    for (;;) {
      if (segIndex_ >= segments_) {
        /* Either the next packet starts on a new page, or the previous packet
         * continued past the page boundary. Both need the next page; readPage()
         * returning false is the real EOF. */
        if (!readPage()) return false;
        continue;
      }
      const int lace = lacing_[segIndex_++];
      packetContinues_ = (lace == 255);
      if (packetLen_ + static_cast<size_t>(lace) <= sizeof(packet_)) {
        std::memcpy(packet_ + packetLen_, page_ + bodyPos_, static_cast<size_t>(lace));
        packetLen_ += static_cast<size_t>(lace);
      } else {
        packetOverflow_ = true;
      }
      bodyPos_ += static_cast<size_t>(lace);
      if (!packetContinues_) {
        if (packetOverflow_) packetLen_ = 0;
        return true;
      }
    }
  }

  bool parseHead() {
    if (packetLen_ < 19 || std::memcmp(packet_, "OpusHead", 8) != 0) return false;
    channels_ = packet_[9];
    preSkip_ = rd16(packet_ + 10);
    info_.sampleRate = rd32(packet_ + 12);
    if (channels_ < 1 || channels_ > 2) channels_ = 1;
    info_.channels = static_cast<uint8_t>(channels_);
    int err = 0;
    opus_ = opus_decoder_create(kOutRate, channels_, &err);
    return opus_ != nullptr;
  }

  bool refill() override {
    if (failed_ || eof_) return false;
    while (fifoCount_ < kFifoFrames - 2048) {
      if (!nextPacket()) {
        eof_ = true;
        return fifoCount_ > 0;
      }
      if (packetLen_ == 0) continue;
      if (!headDone_) {
        if (!parseHead()) {
          failed_ = true;
          eof_ = true;
          return false;
        }
        headDone_ = true;
        continue;
      }
      if (!tagsDone_) {
        tagsDone_ = true;
        continue;
      }
      const int samples = opus_decode(opus_, packet_, packetLen_, opusPcm_, kMaxOpusSamples, 0);
      if (samples <= 0) continue;
      for (int i = 0; i < samples; ++i) {
        int32_t sum = 0;
        for (int c = 0; c < channels_; ++c) sum += opusPcm_[i * channels_ + c];
        mono_[i] = static_cast<int16_t>(sum / channels_);
      }
      push(mono_, samples);
      return true;
    }
    return true;
  }

  bool scanDuration() {
    const long here = std::ftell(f_);
    if (here < 0) return false;
    if (std::fseek(f_, 0, SEEK_SET) != 0) return false;
    uint64_t last = 0;
    uint64_t preSkip = 0;
    bool sawHead = false;
    for (;;) {
      uint8_t hdr[27];
      if (std::fread(hdr, 1, sizeof(hdr), f_) != sizeof(hdr)) break;
      if (std::memcmp(hdr, "OggS", 4) != 0) break;
      last = rd64(hdr + 6);
      const int segments = hdr[26];
      uint8_t lacing[255];
      if (segments > 0 && std::fread(lacing, 1, static_cast<size_t>(segments), f_) !=
                              static_cast<size_t>(segments)) {
        break;
      }
      size_t body = 0;
      for (int i = 0; i < segments; ++i) body += lacing[i];
      if (body > kPageCap) break;
      if (!sawHead && body >= 19) {
        if (std::fread(page_, 1, body, f_) != body) break;
        if (std::memcmp(page_, "OpusHead", 8) == 0) {
          preSkip = rd16(page_ + 10);
          sawHead = true;
        }
      } else if (body > 0) {
        if (std::fseek(f_, static_cast<long>(body), SEEK_CUR) != 0) break;
      }
    }
    if (sawHead && last > preSkip) {
      info_.totalFrames = static_cast<uint32_t>((last - preSkip) * kOutRate / 48000);
    }
    (void)std::fseek(f_, here, SEEK_SET);
    return sawHead || last == 0;
  }

  uint8_t* page_ = nullptr;
  uint8_t lacing_[255] = {};
  int segments_ = 0;
  int segIndex_ = 0;
  size_t bodyPos_ = 0;
  bool packetContinues_ = false;
  uint8_t packet_[16384];
  size_t packetLen_ = 0;
  bool packetOverflow_ = false;
  bool headDone_ = false;
  bool tagsDone_ = false;
  int channels_ = 1;
  uint16_t preSkip_ = 0;
  OpusDecoder* opus_ = nullptr;
  static constexpr int kMaxOpusSamples = kOutRate * 120 / 1000; /* 120 ms */
  int16_t opusPcm_[kMaxOpusSamples * 2];
  int16_t mono_[kMaxOpusSamples];
};

}  // namespace

void CoverArt::reset() {
  if (data != nullptr) heap_caps_free(data);
  data = nullptr;
  size = 0;
  jpeg = false;
  png = false;
}

bool readCover(const char* path, CoverArt& out) {
  out.reset();
  if (path == nullptr || path[0] == '\0') return false;
  FILE* f = openSd(path);
  if (f == nullptr) return false;

  uint8_t magic[8] = {0};
  const size_t got = std::fread(magic, 1, sizeof(magic), f);
  (void)std::fseek(f, 0, SEEK_SET);

  bool found = false;
  if (got >= 3 && std::memcmp(magic, "ID3", 3) == 0) {
    found = readMp3Cover(f, out);
  } else if (got >= 4 && std::memcmp(magic, "OggS", 4) == 0) {
    found = readOggCover(f, out);
  }
  std::fclose(f);
  if (!found) out.reset();
  return found;
}

Decoder* openDecoder(const char* path, char* error, size_t errorCap) {
  if (path == nullptr || path[0] == '\0') {
    setError(error, errorCap, "empty path");
    return nullptr;
  }
  FILE* f = openSd(path, error, errorCap);
  if (f == nullptr) {
    if (error == nullptr || errorCap == 0 || error[0] == '\0') setError(error, errorCap, "file not found");
    return nullptr;
  }

  uint8_t magic[12] = {0};
  const size_t got = std::fread(magic, 1, sizeof(magic), f);
  (void)std::fseek(f, 0, SEEK_SET);

  Decoder* d = nullptr;
  if (got >= 12 && std::memcmp(magic, "RIFF", 4) == 0 && std::memcmp(magic + 8, "WAVE", 4) == 0) {
    d = WavDecoder::open(f, error, errorCap);
  } else if (got >= 4 && std::memcmp(magic, "OggS", 4) == 0) {
    d = OggDecoder::open(f, error, errorCap);
  } else if ((got >= 3 && std::memcmp(magic, "ID3", 3) == 0) ||
             (got >= 2 && magic[0] == 0xFF && (magic[1] & 0xE0) == 0xE0)) {
    d = Mp3Decoder::open(f, error, errorCap);
  } else {
    setError(error, errorCap, "unsupported audio container");
  }

  if (d == nullptr) {
    std::fclose(f);
    return nullptr;
  }
  return d;
}

}  // namespace plus_media