#pragma once

// Hybrid JPEG decode policy, shared by the two book-layer JPEG converters.
//
// The ESP32-S31 (Metalio E-INK4 Plus) has a JPEG codec that decodes one whole
// baseline frame into a plane in PSRAM. The streaming JPEGDEC path used
// everywhere else can discard high-frequency detail inside the IDCT (1/2, 1/4,
// 1/8) and never holds a full frame. Their strengths do not overlap: hardware
// wins when the request needs the source at 1:1 (full-page illustration, CBZ
// page, camera preview, full-size viewer); streaming wins for shelf covers and
// thumbnails, where the reduced DCT saves both memory and time. The vendor
// firmware for this board splits it the same way ("S31 JPEG混合解码": hardware
// for compatible 8-bit baseline, streaming fallback for "小封面的大图、超预算、
// 非兼容采样、资源不足或硬解超时").
//
// Every decision lives here as pure functions over the bitstream so it can be
// checked without hardware: bash test/jpeg_hybrid/run_jpeg_hybrid_policy_test.sh
// Touching the codec itself is ports/metalio_plus/components/imgcodecs/plus_jpeg_hw.cpp.

#include <cstddef>
#include <cstdint>

namespace jpeg_hybrid {

// Ceiling for one hardware decode. The codec consumes a contiguous bitstream and
// the caller must hold the resulting plane, so both are budgeted here rather than
// left to the allocator. 4 MiB input is the limit the vendor build documents for
// this chip; the plane cap and the PSRAM reserve keep a large illustration from
// starving the reader (the reader holds its font cache and the panel planes in
// the same heap).
constexpr uint32_t kMaxStreamBytes = 4u << 20;
constexpr uint32_t kMaxPlaneBytes = 4u << 20;
constexpr uint32_t kPsramReserveBytes = 2u << 20;

// How much of the file is read to make the decision. Deliberately small: this
// happens on the cover-generation hot path, so a wide window would cost an SD
// read on every rejected attempt. A frame header past it (a JPEG carrying a big
// EXIF/ICC block) is treated as "unknown", which means software — probe()
// reports Truncated, never a false dimension.
constexpr uint32_t kProbeBytes = 2048u;

// Why a stream was not handed to the hardware. One enum for "invalid header" and
// "policy said no" so a caller logs one word and a test can pin each branch.
enum class Reject : uint8_t {
  None = 0,
  NotJpeg,         // no SOI, or SOS/EOI reached before any SOF
  Truncated,       // a segment claims more bytes than the buffer holds
  FrameMode,       // SOF is not baseline sequential (progressive, lossless, arithmetic, ...)
  Precision,       // sample precision other than 8 bits
  Components,      // neither 1 (gray) nor 3 (YCbCr) components
  Sampling,        // chroma sampling factors the codec cannot be configured for
  Dimensions,      // zero-sized frame
  StreamTooLarge,  // above kMaxStreamBytes
  PlaneTooLarge,   // decoded plane above kMaxPlaneBytes
  PsramShort,      // plane plus kPsramReserveBytes does not fit the largest free block
  ScaledDecode,    // the caller still wants JPEGDEC's reduced-DCT scale
};

inline const char* reasonName(const Reject reason) {
  switch (reason) {
    case Reject::None:
      return "hardware";
    case Reject::NotJpeg:
      return "not-a-jpeg-stream";
    case Reject::Truncated:
      return "truncated-segment";
    case Reject::FrameMode:
      return "non-baseline-frame";
    case Reject::Precision:
      return "precision-not-8bit";
    case Reject::Components:
      return "component-count";
    case Reject::Sampling:
      return "sampling-factors";
    case Reject::Dimensions:
      return "zero-dimensions";
    case Reject::StreamTooLarge:
      return "stream-over-budget";
    case Reject::PlaneTooLarge:
      return "plane-over-budget";
    case Reject::PsramShort:
      return "psram-reserve";
    case Reject::ScaledDecode:
      return "reduced-dct-requested";
  }
  return "unknown";
}

// What the frame header says. Filled by probe(); `reject` is None once the facts
// are usable, otherwise it names the first thing that disqualified the stream.
struct Facts {
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t components = 0;
  uint8_t hSamp = 0;
  uint8_t vSamp = 0;
  bool progressive = false;  // diagnostic only: SOF2 was seen
  Reject reject = Reject::NotJpeg;

  bool valid() const { return reject == Reject::None; }
  // A single-component stream keeps its gray bytes through the codec; a color
  // stream comes back as RGB565 and has to be reduced to luma by the caller.
  bool graySource() const { return components == 1; }
};

// Walks marker segments without copying anything. Only the first SOF is read:
// multi-frame JPEGs (exif thumbnails) put the thumbnail first only when the file
// is malformed, and both converters already assume one image per stream.
inline Facts probe(const uint8_t* data, const size_t len) {
  Facts facts;
  if (data == nullptr || len < 4) return facts;
  if (data[0] != 0xFF || data[1] != 0xD8) return facts;

  size_t i = 2;
  while (i + 1 < len) {
    if (data[i] != 0xFF) {
      facts.reject = Reject::NotJpeg;
      return facts;
    }
    // 0xFF fill bytes may precede the marker type (streaming encoders emit them).
    size_t p = i + 1;
    while (p < len && data[p] == 0xFF) ++p;
    if (p >= len) {
      facts.reject = Reject::Truncated;
      return facts;
    }
    const uint8_t marker = data[p];
    i = p + 1;

    // Standalone markers carry no length: RSTn, TEM, and EOI/SOS/SOI itself.
    if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xDF)) {
      if (marker == 0xD9 || marker == 0xDA) {  // EOI or SOS before any SOF
        facts.reject = Reject::NotJpeg;
        return facts;
      }
      continue;
    }

    if (i + 1 >= len) {
      facts.reject = Reject::Truncated;
      return facts;
    }
    const size_t segLen = (static_cast<size_t>(data[i]) << 8) | data[i + 1];
    if (segLen < 2 || i + segLen > len) {
      facts.reject = Reject::Truncated;
      return facts;
    }

    const bool isSof = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
    if (!isSof) {
      i += segLen;  // DHT, DQT, APPn, COM, DAC/DRL/DNG, ...
      continue;
    }

    const size_t b = i + 2;  // segment body, after the length field
    if (segLen < 8) {        // precision + h(2) + w(2) + nf(1) + one component triple
      facts.reject = Reject::Truncated;
      return facts;
    }
    const uint8_t precision = data[b];
    facts.height = (static_cast<uint32_t>(data[b + 1]) << 8) | data[b + 2];
    facts.width = (static_cast<uint32_t>(data[b + 3]) << 8) | data[b + 4];
    facts.components = data[b + 5];
    facts.reject = Reject::None;

    if (marker != 0xC0) {
      facts.progressive = (marker == 0xC2);
      facts.reject = Reject::FrameMode;
    }
    if (precision != 8 && facts.reject == Reject::None) facts.reject = Reject::Precision;
    if (facts.components != 1 && facts.components != 3) {
      facts.reject = Reject::Components;
    } else if (segLen < 8 + static_cast<size_t>(facts.components) * 3) {
      facts.reject = Reject::Truncated;
    } else {
      // Sampling factors of the first component (Y) define the MCU grid.
      facts.hSamp = static_cast<uint8_t>(data[b + 7] >> 4);
      facts.vSamp = static_cast<uint8_t>(data[b + 7] & 0x0F);
      const bool samplingOk = facts.components == 1 ? (facts.hSamp == 1 && facts.vSamp == 1)
                                                    : ((facts.hSamp << 4 | facts.vSamp) == 0x11 ||
                                                       (facts.hSamp << 4 | facts.vSamp) == 0x21 ||
                                                       (facts.hSamp << 4 | facts.vSamp) == 0x22);
      if (!samplingOk && facts.reject == Reject::None) facts.reject = Reject::Sampling;
    }
    if ((facts.width == 0 || facts.height == 0) && facts.reject == Reject::None) {
      facts.reject = Reject::Dimensions;
    }
    return facts;
  }

  facts.reject = Reject::Truncated;  // buffer ended before a frame header appeared
  return facts;
}

inline uint32_t mcuWidth(const Facts& facts) {
  return (facts.components == 3 && facts.hSamp == 2) ? 16u : 8u;
}

inline uint32_t mcuHeight(const Facts& facts) {
  return (facts.components == 3 && facts.vSamp == 2) ? 16u : 8u;
}

// The codec writes whole MCUs, so the plane is MCU-padded: the vendor's own note
// is "按MCU填充计算输出步长". Color comes back as RGB565 (2 bytes/pixel), a
// gray source stays 1 byte/pixel. 64-bit intermediate: 65535x65535 overflows u32
// and would otherwise look like a small, affordable plane.
struct Geometry {
  uint32_t paddedWidth = 0;
  uint32_t paddedHeight = 0;
  uint64_t planeBytes = 0;
};

inline Geometry planeGeometry(const Facts& facts) {
  const uint32_t mw = mcuWidth(facts);
  const uint32_t mh = mcuHeight(facts);
  Geometry g;
  g.paddedWidth = ((facts.width + mw - 1) / mw) * mw;
  g.paddedHeight = ((facts.height + mh - 1) / mh) * mh;
  const uint64_t bytes = static_cast<uint64_t>(g.paddedWidth) * g.paddedHeight;
  g.planeBytes = facts.graySource() ? bytes : bytes * 2;
  return g;
}

struct Decision {
  bool useHardware = false;
  Reject reason = Reject::None;
  uint32_t paddedWidth = 0;
  uint32_t paddedHeight = 0;
  uint64_t planeBytes = 0;
  bool graySource = false;
};

// `idctScaleDenominator` is what the caller is about to ask the streaming
// decoder for (1, 2, 4 or 8). Anything but 1 means the request is a downscale,
// and the reduced-DCT software path is the cheaper answer on every axis.
inline Decision decide(const Facts& facts, const uint64_t streamBytes, const uint64_t psramLargestFreeBytes,
                       const uint32_t idctScaleDenominator) {
  Decision d;
  if (!facts.valid()) {
    d.reason = facts.reject;
    return d;
  }
  if (idctScaleDenominator != 1) {
    d.reason = Reject::ScaledDecode;
    return d;
  }
  if (streamBytes > kMaxStreamBytes) {
    d.reason = Reject::StreamTooLarge;
    return d;
  }
  const Geometry g = planeGeometry(facts);
  d.paddedWidth = g.paddedWidth;
  d.paddedHeight = g.paddedHeight;
  d.planeBytes = g.planeBytes;
  d.graySource = facts.graySource();
  if (g.planeBytes > kMaxPlaneBytes) {
    d.reason = Reject::PlaneTooLarge;
    return d;
  }
  if (psramLargestFreeBytes < g.planeBytes + kPsramReserveBytes) {
    d.reason = Reject::PsramShort;
    return d;
  }
  d.reason = Reject::None;
  d.useHardware = true;
  return d;
}

}  // namespace jpeg_hybrid
