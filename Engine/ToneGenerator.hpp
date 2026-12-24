#ifndef FORKEDJTX_TONE_GENERATOR_HPP_
#define FORKEDJTX_TONE_GENERATOR_HPP_

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace forkedjtx {

// Flat mono S16_LE sine-wave generator for Tune/TX testing (48 kHz).
class ToneGenerator final
{
public:
  explicit ToneGenerator(unsigned sample_rate = 48000) : sample_rate_(sample_rate) {}

  void set_frequency(double hz) { freq_hz_ = hz; }
  void set_amplitude(double amp) { amp_ = amp; }
  void reset() { phase_ = 0.0; }

  size_t generate(int16_t * out, size_t frames)
  {
    static constexpr double kTwoPi = 6.28318530717958647692;
    double const dphi = kTwoPi * freq_hz_ / static_cast<double>(sample_rate_);
    for (size_t i = 0; i < frames; ++i) {
      out[i] = static_cast<int16_t>(std::lrint(32767.0 * amp_ * std::sin(phase_)));
      phase_ += dphi;
      if (phase_ >= kTwoPi) phase_ -= kTwoPi;
    }
    return frames;
  }

private:
  unsigned sample_rate_;
  double freq_hz_ {1500.0};
  double amp_ {0.9};
  double phase_ {0.0};
};

} // namespace forkedjtx

#endif
