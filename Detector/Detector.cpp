#include "Detector.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "commons.h"

extern "C" {
  void fil4_(int16_t *, int32_t *, int16_t *, int32_t *);
}

extern dec_data_t dec_data;

namespace {
int64_t now_utc_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}
} // namespace

Detector::Detector(unsigned /*frameRate*/, double periodLengthInSeconds, unsigned downSampleFactor)
  : m_period(periodLengthInSeconds)
  , m_downSampleFactor(downSampleFactor)
  , m_samplesPerFFT(static_cast<int32_t>(max_buffer_size))
  , m_buffer((downSampleFactor > 1) ? new int16_t[max_buffer_size * downSampleFactor] : nullptr)
{
  reset();
}

void Detector::reset()
{
  dec_data.params.kin = 0;
  m_bufferPos = 0;
  m_mstr0 = 999999u;
}

void Detector::process_samples(int16_t const * samples, size_t count)
{
  int64_t ms0 = now_utc_ms() % 86400000LL;
  int period_ms = std::max(1, static_cast<int>(std::lround(1000.0 * m_period)));
  unsigned mstr = static_cast<unsigned>(ms0 % period_ms);
  if (mstr < m_mstr0) {
    dec_data.params.kin = 0;
    m_bufferPos = 0;
  }
  m_mstr0 = mstr;

  size_t const total_d2 = sizeof(dec_data.d2) / sizeof(dec_data.d2[0]);
  size_t const kin_cur = dec_data.params.kin >= 0 ? static_cast<size_t>(dec_data.params.kin) : 0u;
  size_t const framesAcceptable = (kin_cur < total_d2 ? (total_d2 - kin_cur) : 0u) * m_downSampleFactor;
  size_t const framesAccepted = std::min(count, framesAcceptable);

  for (size_t offset = 0; offset < framesAccepted; ) {
    size_t const remaining = framesAccepted - offset;
    size_t const block_in = static_cast<size_t>(m_samplesPerFFT) * m_downSampleFactor;
    size_t const n = std::min(block_in - m_bufferPos, remaining);

    if (m_downSampleFactor > 1) {
      std::memcpy(&m_buffer[m_bufferPos], samples + offset, n * sizeof(int16_t));
      m_bufferPos += static_cast<unsigned>(n);

      if (m_bufferPos == block_in) {
        int32_t in_n = static_cast<int32_t>(block_in);
        int32_t out_n = m_samplesPerFFT;
        if (dec_data.params.kin >= 0 && dec_data.params.kin < (NTMAX * 12000 - out_n)) {
          fil4_(&m_buffer[0], &in_n, &dec_data.d2[dec_data.params.kin], &out_n);
          dec_data.params.kin += out_n;
        }
        if (on_frames_written_) on_frames_written_(dec_data.params.kin);
        m_bufferPos = 0;
      }
    } else {
      std::memcpy(&dec_data.d2[dec_data.params.kin], samples + offset, n * sizeof(int16_t));
      m_bufferPos += static_cast<unsigned>(n);
      dec_data.params.kin += static_cast<int>(n);
      if (m_bufferPos == static_cast<unsigned>(m_samplesPerFFT)) {
        if (on_frames_written_) on_frames_written_(dec_data.params.kin);
        m_bufferPos = 0;
      }
    }
    offset += n;
  }
}
