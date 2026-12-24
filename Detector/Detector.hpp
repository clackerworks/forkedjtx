#ifndef DETECTOR_HPP__
#define DETECTOR_HPP__

#include <cstdint>
#include <functional>
#include <memory>

#include "Audio/AudioDevice.hpp"

// Pure C++17 decimation detector feeding dec_data.d2 (zero Qt).
class Detector : public AudioDevice
{
public:
  Detector(unsigned frameRate, double periodLengthInSeconds, unsigned downSampleFactor = 4u);

  void setTRPeriod(double p) { m_period = p; }
  void setBlockSize(unsigned n);
  bool reset() override;

  void set_frames_written_callback(std::function<void(int64_t)> cb)
  {
    on_frames_written_ = std::move(cb);
  }

protected:
  int64_t readData(char * /* data */, int64_t /* maxSize */) override { return -1; }
  int64_t writeData(char const * data, int64_t maxSize) override;

private:
  void clear();

  unsigned m_frameRate;
  double m_period;
  unsigned m_downSampleFactor;
  int32_t m_samplesPerFFT;
  static constexpr size_t max_buffer_size = 7 * 512;
  std::unique_ptr<short[]> m_buffer;
  unsigned m_bufferPos {0};
  unsigned m_mstr0 {999999u};
  std::function<void(int64_t)> on_frames_written_;
};

#endif
