// S31 JPEG codec glue for the hybrid decode path. See plus_jpeg_hw.h for the
// contract and lib/JpegHybrid/JpegHybridPolicy.h for who is allowed to get here.

#include "plus_jpeg_hw.h"

#include <string.h>

#include <mutex>

#include <driver/jpeg_decode.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

namespace {

constexpr const char* TAG = "PLUS-JPEG";

// One codec engine exists and the driver refuses a second acquisition, while
// cover pre-warming runs on a different task than the reader's image decode.
// Holding the lock across the whole frame also keeps two callers from interleaving
// their planes.
std::mutex& codecLock() {
  static std::mutex mutex;
  return mutex;
}

// RGB565 -> luma, packed back into the front half of the same buffer. Writing
// byte i while reading bytes 2i and 2i+1 is safe because the write index never
// passes the read index, and each pair is read into a local before the store.
void compactRgb565ToLuma(uint8_t* plane, const size_t pixels) {
  for (size_t i = 0; i < pixels; ++i) {
    uint16_t packed = 0;
    memcpy(&packed, plane + i * 2, sizeof(packed));
    const unsigned r5 = (packed >> 11) & 0x1F;
    const unsigned g6 = (packed >> 5) & 0x3F;
    const unsigned b5 = packed & 0x1F;
    const unsigned r8 = (r5 << 3) | (r5 >> 2);
    const unsigned g8 = (g6 << 2) | (g6 >> 4);
    const unsigned b8 = (b5 << 3) | (b5 >> 2);
    plane[i] = static_cast<uint8_t>((77u * r8 + 150u * g8 + 28u * b8) >> 8);
  }
}

}  // namespace

namespace jpeg_hybrid {

uint8_t* allocStreamBuffer(const size_t bytes) {
  const jpeg_decode_memory_alloc_cfg_t cfg{.buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER};
  size_t allocated = 0;
  auto* buffer = static_cast<uint8_t*>(jpeg_alloc_decoder_mem(bytes, &cfg, &allocated));
  if (buffer == nullptr) {
    ESP_LOGW(TAG, "no PSRAM for %u bytes of bitstream", static_cast<unsigned>(bytes));
  }
  return buffer;
}

void freeStreamBuffer(uint8_t* buffer) {
  if (buffer != nullptr) heap_caps_free(buffer);
}

bool decodeGrayPlane(const uint8_t* stream, const uint32_t streamBytes, const bool graySource,
                     const uint32_t paddedWidth, const uint32_t paddedHeight, const uint32_t timeoutMs,
                     uint8_t** outPlane, uint32_t* outElapsedMs) {
  if (stream == nullptr || outPlane == nullptr || streamBytes == 0 || paddedWidth == 0 || paddedHeight == 0) {
    return false;
  }
  *outPlane = nullptr;
  const size_t planeBytes = static_cast<size_t>(paddedWidth) * paddedHeight * (graySource ? 1u : 2u);

  std::lock_guard<std::mutex> guard(codecLock());

  const jpeg_decode_engine_cfg_t engineCfg{
      .intr_priority = 0,
      .timeout_ms = static_cast<int>(timeoutMs),
      .flags = {.allow_pd = 0},
  };
  jpeg_decoder_handle_t decoder = nullptr;
  esp_err_t err = jpeg_new_decoder_engine(&engineCfg, &decoder);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "codec unavailable (%s)", esp_err_to_name(err));
    return false;
  }

  const jpeg_decode_memory_alloc_cfg_t outCfg{.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER};
  size_t allocated = 0;
  auto* plane = static_cast<uint8_t*>(jpeg_alloc_decoder_mem(planeBytes, &outCfg, &allocated));
  if (plane == nullptr) {
    ESP_LOGW(TAG, "no PSRAM for a %u byte plane", static_cast<unsigned>(planeBytes));
    jpeg_del_decoder_engine(decoder);
    return false;
  }

  const jpeg_decode_cfg_t decodeCfg{
      .output_format = graySource ? JPEG_DECODE_OUT_FORMAT_GRAY : JPEG_DECODE_OUT_FORMAT_RGB565,
      .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_RGB,
      .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
  };
  uint32_t outSize = 0;
  const int64_t started = esp_timer_get_time();
  err = jpeg_decoder_process(decoder, &decodeCfg, stream, streamBytes, plane, static_cast<uint32_t>(allocated),
                             &outSize);
  const int64_t elapsed = esp_timer_get_time() - started;

  if (err != ESP_OK || outSize == 0) {
    ESP_LOGW(TAG, "hardware decode failed (%s, %u bytes out) for %ux%u", esp_err_to_name(err),
             static_cast<unsigned>(outSize), static_cast<unsigned>(paddedWidth),
             static_cast<unsigned>(paddedHeight));
    heap_caps_free(plane);
    jpeg_del_decoder_engine(decoder);
    return false;
  }

  if (!graySource) compactRgb565ToLuma(plane, static_cast<size_t>(paddedWidth) * paddedHeight);

  jpeg_del_decoder_engine(decoder);
  *outPlane = plane;
  if (outElapsedMs != nullptr) *outElapsedMs = static_cast<uint32_t>(elapsed / 1000);
  ESP_LOGI(TAG, "decoded %ux%u %s in %u ms", static_cast<unsigned>(paddedWidth), static_cast<unsigned>(paddedHeight),
           graySource ? "gray" : "rgb565->luma", static_cast<unsigned>(elapsed / 1000));
  return true;
}

void freePlane(uint8_t* plane) {
  if (plane != nullptr) heap_caps_free(plane);
}

}  // namespace jpeg_hybrid
