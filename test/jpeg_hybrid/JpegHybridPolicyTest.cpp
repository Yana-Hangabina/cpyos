// Host gate for the JPEG hybrid decode policy: what the ESP32-S31 codec is
// allowed to take, and what must stay on the streaming software path.
//
// The fixtures are hand-assembled marker streams, not encoded photos, because the
// policy only ever reads markers. `run_jpeg_hybrid_policy_test.sh` additionally
// mutates the header to prove each rule is actually load-bearing.
#include <JpegHybridPolicy.h>

#include <cstdint>
#include <cstdio>
#include <vector>

using namespace jpeg_hybrid;

namespace {

int checks = 0;
int failures = 0;

#define CHECK(cond, ...)                                                    \
  do {                                                                      \
    ++checks;                                                               \
    if (!(cond)) {                                                          \
      ++failures;                                                           \
      std::printf("FAIL line %d: ", __LINE__);                              \
      std::printf(__VA_ARGS__);                                             \
      std::printf("\n");                                                    \
    }                                                                       \
  } while (0)

// A colour JPEG declares three components (Y, Cb, Cr); the first one's factors are
// what the codec is configured from, but the segment must carry all three.
std::vector<std::pair<uint8_t, uint8_t>> yuv(const uint8_t h, const uint8_t v) {
  return {{h, v}, {h, v}, {h, v}};
}

std::vector<uint8_t> makeJpeg(const uint8_t sofMarker, const uint8_t precision, const uint32_t width,
                              const uint32_t height, const std::vector<std::pair<uint8_t, uint8_t>>& sampling,
                              const size_t app0Bytes = 0) {
  std::vector<uint8_t> out = {0xFF, 0xD8};
  if (app0Bytes) {
    // An APPn segment stands in for EXIF/JFIF/ICC: SOF must still be found past it.
    const size_t len = app0Bytes + 2;
    out.insert(out.end(), {0xFF, 0xE0, static_cast<uint8_t>(len >> 8), static_cast<uint8_t>(len & 0xFF)});
    out.insert(out.end(), app0Bytes, 0x11);
  }
  const size_t segLen = 8 + 3 * sampling.size();
  out.insert(out.end(), {0xFF, sofMarker, static_cast<uint8_t>(segLen >> 8), static_cast<uint8_t>(segLen & 0xFF),
                         precision, static_cast<uint8_t>(height >> 8), static_cast<uint8_t>(height & 0xFF),
                         static_cast<uint8_t>(width >> 8), static_cast<uint8_t>(width & 0xFF),
                         static_cast<uint8_t>(sampling.size())});
  uint8_t id = 1;
  for (const auto& factor : sampling) {
    out.insert(out.end(), {id++, static_cast<uint8_t>((factor.first << 4) | factor.second), 0x00});
  }
  out.insert(out.end(), {0xFF, 0xDA, 0x00, 0x0C});  // SOS: the walk must stop at SOF, not here
  return out;
}

// Mirrors the call sites: only the first kProbeBytes of the file is ever handed to
// probe(), because reading more would cost SD time on the hot path.
Facts probeOf(const std::vector<uint8_t>& bytes) {
  const size_t window = bytes.size() < kProbeBytes ? bytes.size() : kProbeBytes;
  return probe(bytes.data(), window);
}

}  // namespace

int main() {
  // --- the accepted shape: baseline 4:2:0, full-page sized ---
  const auto page = makeJpeg(0xC0, 8, 1216, 684, yuv(2, 2));
  const Facts pageFacts = probeOf(page);
  CHECK(pageFacts.valid(), "baseline 4:2:0 rejected: %s", reasonName(pageFacts.reject));
  CHECK(pageFacts.width == 1216 && pageFacts.height == 684, "wrong dimensions %ux%u", pageFacts.width,
        pageFacts.height);
  CHECK(!pageFacts.graySource(), "a 3-component frame reported as gray");
  // 684 is not a multiple of the 16x16 MCU grid: the plane must be padded to 688,
  // and colour frames cost two bytes per pixel on the way out of the codec.
  const Geometry pageGeometry = planeGeometry(pageFacts);
  CHECK(pageGeometry.paddedWidth == 1216, "4:2:0 width should not need padding, got %u", pageGeometry.paddedWidth);
  CHECK(pageGeometry.paddedHeight == 688, "4:2:0 height should pad 684 to 688, got %u", pageGeometry.paddedHeight);
  CHECK(pageGeometry.planeBytes == 1216ull * 688ull * 2ull, "colour plane should be 2 bytes per pixel, got %llu",
        static_cast<unsigned long long>(pageGeometry.planeBytes));
  const Decision pageDecision = decide(pageFacts, 800u * 1024u, 8u << 20, 1);
  CHECK(pageDecision.useHardware, "a full-page 4:2:0 frame should use the codec: %s",
        reasonName(pageDecision.reason));

  // --- 4:2:2 pads only the horizontal MCU edge, 4:4:4 neither axis ---
  const Facts yuv422 = probeOf(makeJpeg(0xC0, 8, 100, 100, yuv(2, 1)));
  CHECK(yuv422.valid(), "4:2:2 rejected: %s", reasonName(yuv422.reject));
  const Geometry g422 = planeGeometry(yuv422);
  CHECK(g422.paddedWidth == 112 && g422.paddedHeight == 104, "4:2:2 should pad to 16x8, got %ux%u",
        g422.paddedWidth, g422.paddedHeight);
  const Facts yuv444 = probeOf(makeJpeg(0xC0, 8, 100, 100, yuv(1, 1)));
  const Geometry g444 = planeGeometry(yuv444);
  CHECK(g444.paddedWidth == 104 && g444.paddedHeight == 104, "4:4:4 should pad to 8x8, got %ux%u", g444.paddedWidth,
        g444.paddedHeight);

  // 4:2:0 pads on both axes: 100 rows need 112, not the 104 an 8-row MCU would give.
  const Geometry g420 = planeGeometry(probeOf(makeJpeg(0xC0, 8, 100, 100, yuv(2, 2))));
  CHECK(g420.paddedWidth == 112 && g420.paddedHeight == 112, "4:2:0 should pad to a 16x16 MCU, got %ux%u",
        g420.paddedWidth, g420.paddedHeight);

  // --- a gray frame keeps one byte per pixel ---
  const Facts gray = probeOf(makeJpeg(0xC0, 8, 640, 480, {{1, 1}}));
  CHECK(gray.valid() && gray.graySource(), "single-component frame not recognised as gray");
  const Geometry grayGeometry = planeGeometry(gray);
  CHECK(grayGeometry.planeBytes == 640ull * 480ull, "gray plane should be 1 byte per pixel, got %llu",
        static_cast<unsigned long long>(grayGeometry.planeBytes));
  CHECK(decide(gray, 400u * 1024u, 8u << 20, 1).useHardware, "a gray 640x480 frame should use the codec");

  // --- every rejection the codec would choke on ---
  const Facts progressive = probeOf(makeJpeg(0xC2, 8, 1216, 684, yuv(2, 2)));
  CHECK(progressive.reject == Reject::FrameMode, "progressive should be refused, got %s",
        reasonName(progressive.reject));
  CHECK(progressive.progressive, "a progressive frame should still be flagged for the log");
  CHECK(decide(progressive, 1024u, 16u << 20, 1).reason == Reject::FrameMode, "decide() ignored an invalid header");

  const Facts lossless = probeOf(makeJpeg(0xC3, 8, 1216, 684, yuv(2, 2)));
  CHECK(lossless.reject == Reject::FrameMode, "SOF3 (lossless) must not reach the codec");
  const Facts arithmetic = probeOf(makeJpeg(0xCD, 8, 1216, 684, yuv(2, 2)));
  CHECK(arithmetic.reject == Reject::FrameMode, "arithmetic coding must not reach the codec");
  const Facts wide12 = probeOf(makeJpeg(0xC0, 12, 1216, 684, yuv(2, 2)));
  CHECK(wide12.reject == Reject::Precision, "12-bit precision must not reach the codec");
  const Facts twoComp = probeOf(makeJpeg(0xC0, 8, 640, 480, {{2, 2}, {1, 1}}));
  CHECK(twoComp.reject == Reject::Components, "a 2-component frame must not reach the codec");
  const Facts oddSampling = probeOf(makeJpeg(0xC0, 8, 640, 480, {{2, 3}, {2, 3}, {2, 3}}));
  CHECK(oddSampling.reject == Reject::Sampling, "4:2:3 sampling must not reach the codec");
  const Facts zeroSized = probeOf(makeJpeg(0xC0, 8, 0, 480, yuv(2, 2)));
  CHECK(zeroSized.reject == Reject::Dimensions, "a zero-sized frame must not reach the codec");

  // --- malformed input must be refused, never guessed at ---
  const std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 3};
  CHECK(probeOf(png).reject == Reject::NotJpeg, "a PNG stream reported as a JPEG");
  const std::vector<uint8_t> empty;
  CHECK(probe(empty.data(), empty.size()).reject == Reject::NotJpeg, "an empty buffer reported as a JPEG");
  // SOF past the probe window: the caller gets Truncated, not dimensions that may
  // be a thumbnail's.
  const auto lateSof = makeJpeg(0xC0, 8, 1216, 684, yuv(2, 2), kProbeBytes + 16);
  CHECK(probeOf(lateSof).reject == Reject::Truncated, "a header past the probe window was not reported as truncated");
  const auto earlySof = makeJpeg(0xC0, 8, 1216, 684, yuv(2, 2), kProbeBytes / 2);
  CHECK(probeOf(earlySof).valid(), "a header inside the probe window was missed");
  const std::vector<uint8_t> cutOff = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x01, 0x02};
  CHECK(probeOf(cutOff).reject == Reject::Truncated, "a segment longer than the buffer was not caught");
  // The sampling triples must be present before they are read.
  const std::vector<uint8_t> shortSof = {0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x08, 0x08, 0x02,
                                         0x90, 0x02, 0xA8, 0x03, 0x01, 0x22};
  CHECK(probeOf(shortSof).reject == Reject::Truncated, "an SOF truncated mid-component was accepted");

  // 0xFF fill bytes are legal padding before a marker; a decoder that stops at the
  // first 0xFF pair would reject every camera export.
  std::vector<uint8_t> filled = {0xFF, 0xD8};
  filled.insert(filled.end(), 6, 0xFF);
  const auto body = makeJpeg(0xC0, 8, 320, 240, yuv(2, 1));
  filled.insert(filled.end(), body.begin() + 2, body.end());
  CHECK(probeOf(filled).valid(), "0xFF fill bytes before a marker broke the walk");

  // --- the budgets themselves ---
  CHECK(kMaxStreamBytes == 4u << 20, "the codec input ceiling drifted from the documented 4 MiB");
  CHECK(kMaxPlaneBytes == 4u << 20, "the plane ceiling drifted");
  CHECK(kPsramReserveBytes == 2u << 20, "the PSRAM reserve drifted");
  CHECK(kProbeBytes == 2048u, "the probe window drifted");

  const Facts huge = probeOf(makeJpeg(0xC0, 8, 2000, 3000, yuv(2, 2)));
  CHECK(decide(huge, 1024u, 60u << 20, 1).reason == Reject::PlaneTooLarge,
        "a 2000x3000 colour plane must not be attempted");
  CHECK(decide(pageFacts, kMaxStreamBytes + 1, 60u << 20, 1).reason == Reject::StreamTooLarge,
        "an oversized bitstream was accepted");

  // The boundary is exact: plane + reserve must fit the largest free block.
  const uint64_t plane = planeGeometry(pageFacts).planeBytes;
  CHECK(!decide(pageFacts, 1024u, plane + kPsramReserveBytes - 1, 1).useHardware,
        "a decode was allowed with no room left for the reserve");
  CHECK(decide(pageFacts, 1024u, plane + kPsramReserveBytes, 1).useHardware,
        "a decode was refused with exactly plane + reserve available");

  // --- reduced-DCT requests stay on the streaming path ---
  for (const uint32_t denom : {2u, 4u, 8u}) {
    const Decision d = decide(pageFacts, 1024u, 60u << 20, denom);
    CHECK(!d.useHardware && d.reason == Reject::ScaledDecode,
          "a 1/%u request should stay on JPEGDEC, whose IDCT throws the detail away for free", denom);
  }

  // --- 65535x65535 must not wrap into an affordable plane ---
  const Facts absurd = probeOf(makeJpeg(0xC0, 8, 65535, 65535, yuv(2, 2)));
  const Geometry absurdGeometry = planeGeometry(absurd);
  CHECK(absurdGeometry.planeBytes >= (8ull << 30), "a 65535x65535 colour plane wrapped to %llu bytes",
        static_cast<unsigned long long>(absurdGeometry.planeBytes));
  CHECK(decide(absurd, 1024u, 16u << 20, 1).reason == Reject::PlaneTooLarge,
        "an absurd frame looked affordable");

  std::printf("%d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
