#pragma once
#include <cstdint>
class OpusResampler {
 public:
  void Configure(int in, int out) { in_ = in; out_ = out; }
  void Process(const int16_t* input, int samples, int16_t* output) {
    const int n = GetOutputSamples(samples);
    for (int i = 0; i < n; ++i) {
      const int src = samples > 0 ? i * in_ / out_ : 0;
      output[i] = samples > 0 ? input[src < samples ? src : samples - 1] : 0;
    }
  }
  int GetOutputSamples(int samples) const { return samples * out_ / in_ + 1; }
  int input_sample_rate() const { return in_; }
  int output_sample_rate() const { return out_; }

 private:
  int in_ = 16000;
  int out_ = 16000;
};
