#ifndef FORKEDJTX_TONE_GENERATOR_HPP_
#define FORKEDJTX_TONE_GENERATOR_HPP_

#include <cmath>
#include <cstdint>
#include "Audio/AudioDevice.hpp"

namespace forkedjtx {

// Minimal headless sine-tone AudioDevice for Tune/TX testing (48 kHz S16_LE).
class ToneGenerator final : public AudioDevice
{
  Q_OBJECT

public:
  explicit ToneGenerator(unsigned sample_rate = 48000, QObject * parent = nullptr)
    : AudioDevice(parent)
    , sample_rate_(sample_rate)
  {
  }

  void set_frequency(double hz) { freq_hz_ = hz; }
  void set_amplitude(double amp) { amp_ = amp; } // 0.0..1.0

  bool start(Channel ch = Mono)
  {
    phase_ = 0.0;
    return initialize(QIODevice::ReadOnly, ch);
  }

protected:
  qint64 readData(char * data, qint64 maxSize) override
  {
    if (!data || maxSize <= 0) return 0;
    auto bpf = bytesPerFrame();
    if (bpf == 0) return 0;
    qint64 frames = maxSize / static_cast<qint64>(bpf);
    if (frames <= 0) return 0;

    static constexpr double two_pi = 6.28318530717958647692;
    double dphi = two_pi * freq_hz_ / static_cast<double>(sample_rate_);
    int16_t * out = reinterpret_cast<int16_t *>(data);
    for (qint64 i = 0; i < frames; ++i) {
      int16_t s = static_cast<int16_t>(std::lrint(32767.0 * amp_ * std::sin(phase_)));
      phase_ += dphi;
      if (phase_ >= two_pi) phase_ -= two_pi;
      out = load(s, out);
    }
    return frames * static_cast<qint64>(bpf);
  }

  qint64 writeData(char const *, qint64) override { return -1; }

private:
  unsigned sample_rate_;
  double freq_hz_ {1500.0};
  double amp_ {0.9};
  double phase_ {0.0};
};

} // namespace forkedjtx

#endif // FORKEDJTX_TONE_GENERATOR_HPP_
