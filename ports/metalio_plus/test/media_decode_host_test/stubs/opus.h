#pragma once
#include <cstdint>
struct OpusDecoder { int channels = 1; };
static inline OpusDecoder* opus_decoder_create(int, int channels, int* error) {
  if (error) *error = 0;
  return new OpusDecoder{channels};
}
static inline void opus_decoder_destroy(OpusDecoder* st) { delete st; }
static inline int opus_decode(OpusDecoder* st, const unsigned char*, int32_t, int16_t* pcm, int frame_size,
                              int) {
  const int samples = frame_size < 960 ? frame_size : 960;
  for (int i = 0; i < samples * st->channels; ++i) pcm[i] = static_cast<int16_t>(1000 + (i % 16));
  return samples;
}
