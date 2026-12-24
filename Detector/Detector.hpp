#ifndef DETECTOR_HPP__
#define DETECTOR_HPP__

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

// Flat 48 kHz -> 12 kHz decimation buffer feeding dec_data.d2 (zero inheritance).
class Detector
{
public:
  Detector(unsigned frameRate, double periodLengthInSeconds, unsigned downSampleFactor = 4u);

  void setTRPeriod(double p) { m_period = p; }
  void setBlockSize(unsigned n) { m_samplesPerFFT = static_cast<int32_t>(n); }
  void reset();
  void process_samples(int16_t const * samples, size_t count);

  void set_frames_written_callback(std::function<void(int64_t)> cb)
  {
    on_frames_written_ = std::move(cb);
  }

private:
  double m_period;
  unsigned m_downSampleFactor;
  int32_t m_samplesPerFFT;
  static constexpr size_t max_buffer_size = 7 * 512;
  std::unique_ptr<int16_t[]> m_buffer;
  unsigned m_bufferPos {0};
  unsigned m_mstr0 {999999u};
  std::function<void(int64_t)> on_frames_written_;
};

#endif
