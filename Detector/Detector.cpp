#include "Detector.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>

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

Detector::Detector(unsigned frameRate, double periodLengthInSeconds, unsigned downSampleFactor)
  : m_frameRate(frameRate)
  , m_period(periodLengthInSeconds)
  , m_downSampleFactor(downSampleFactor)
  , m_samplesPerFFT(static_cast<int32_t>(max_buffer_size))
  , m_buffer((downSampleFactor > 1) ? new short[max_buffer_size * downSampleFactor] : nullptr)
  , m_bufferPos(0)
{
  (void)m_frameRate;
  clear();
}

void Detector::setBlockSize(unsigned n)
{
  m_samplesPerFFT = static_cast<int32_t>(n);
}

bool Detector::reset()
{
  clear();
  return isOpen();
}

void Detector::clear()
{
  dec_data.params.kin = 0;
  m_bufferPos = 0;
  m_mstr0 = 999999u;
}

int64_t Detector::writeData(char const * data, int64_t maxSize)
{
  int64_t ms0 = now_utc_ms() % 86400000LL;
  int period_ms = std::max(1, static_cast<int>(std::lround(1000.0 * m_period)));
  unsigned mstr = static_cast<unsigned>(ms0 % period_ms);
  if (mstr < m_mstr0) {
    dec_data.params.kin = 0;
    m_bufferPos = 0;
  }
  m_mstr0 = mstr;

  size_t const bpf = bytesPerFrame();
  assert(bpf > 0 && (maxSize % static_cast<int64_t>(bpf)) == 0);

  size_t const total_d2 = sizeof(dec_data.d2) / sizeof(dec_data.d2[0]);
  size_t const kin_cur = dec_data.params.kin >= 0 ? static_cast<size_t>(dec_data.params.kin) : 0u;
  size_t const framesAcceptable = (kin_cur < total_d2 ? (total_d2 - kin_cur) : 0u) * m_downSampleFactor;
  size_t const framesIn = static_cast<size_t>(maxSize) / bpf;
  size_t const framesAccepted = std::min(framesIn, framesAcceptable);

  for (unsigned remaining = static_cast<unsigned>(framesAccepted); remaining; ) {
    size_t const block_in = static_cast<size_t>(m_samplesPerFFT) * m_downSampleFactor;
    size_t const numFramesProcessed = std::min(block_in - m_bufferPos, static_cast<size_t>(remaining));

    if (m_downSampleFactor > 1) {
      store(&data[(framesAccepted - remaining) * bpf], numFramesProcessed, &m_buffer[m_bufferPos]);
      m_bufferPos += static_cast<unsigned>(numFramesProcessed);

      if (m_bufferPos == block_in) {
        int32_t framesToProcess = static_cast<int32_t>(block_in);
        int32_t framesAfterDownSample = m_samplesPerFFT;
        if (dec_data.params.kin >= 0 &&
            dec_data.params.kin < (NTMAX * 12000 - framesAfterDownSample)) {
          fil4_(&m_buffer[0], &framesToProcess, &dec_data.d2[dec_data.params.kin],
                &framesAfterDownSample);
          dec_data.params.kin += framesAfterDownSample;
        }
        if (on_frames_written_) on_frames_written_(dec_data.params.kin);
        m_bufferPos = 0;
      }
    } else {
      store(&data[(framesAccepted - remaining) * bpf], numFramesProcessed, &dec_data.d2[dec_data.params.kin]);
      m_bufferPos += static_cast<unsigned>(numFramesProcessed);
      dec_data.params.kin += static_cast<int>(numFramesProcessed);
      if (m_bufferPos == static_cast<unsigned>(m_samplesPerFFT)) {
        if (on_frames_written_) on_frames_written_(dec_data.params.kin);
        m_bufferPos = 0;
      }
    }
    remaining -= static_cast<unsigned>(numFramesProcessed);
  }

  return maxSize;
}
