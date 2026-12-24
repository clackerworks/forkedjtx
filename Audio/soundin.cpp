#include "soundin.h"

#include <alsa/asoundlib.h>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <vector>

SoundInput::~SoundInput()
{
  stop();
}

void SoundInput::start(std::string const& deviceName, int /*framesPerBuffer*/,
                       AudioDevice * sink, unsigned downSampleFactor,
                       AudioDevice::Channel channel)
{
  stop();
  if (!sink) {
    if (on_error_) on_error_("Audio input sink is null");
    return;
  }

  m_sink = sink;
  m_sink->initialize(AudioDevice::WriteOnly, channel);

  unsigned const channels = (channel == AudioDevice::Mono) ? 1u : 2u;
  unsigned const sample_rate = 12000u * (downSampleFactor ? downSampleFactor : 4u);
  std::string dev = deviceName.empty() ? std::string("default") : deviceName;

  m_suspended.store(false);
  m_running.store(true);
  m_thread = std::thread(&SoundInput::capture_loop, this, dev, sample_rate, channels);
}

void SoundInput::capture_loop(std::string device_name, unsigned sample_rate, unsigned channels)
{
  snd_pcm_t * pcm = nullptr;
  int rc = snd_pcm_open(&pcm, device_name.c_str(), SND_PCM_STREAM_CAPTURE, 0);
  if (rc < 0) {
    if (on_error_) {
      on_error_(std::string("ALSA capture open failed on '") + device_name + "': " + snd_strerror(rc));
    }
    m_running.store(false);
    return;
  }

  // 16-bit signed LE interleaved, allow ALSA software resampling, 100 ms latency
  rc = snd_pcm_set_params(pcm,
                          SND_PCM_FORMAT_S16_LE,
                          SND_PCM_ACCESS_RW_INTERLEAVED,
                          channels,
                          sample_rate,
                          1,
                          100000);
  if (rc < 0) {
    if (on_error_) {
      on_error_(std::string("ALSA capture set_params failed on '") + device_name + "': " + snd_strerror(rc));
    }
    snd_pcm_close(pcm);
    m_running.store(false);
    return;
  }

  rc = snd_pcm_prepare(pcm);
  if (rc < 0) {
    if (on_error_) {
      on_error_(std::string("ALSA capture prepare failed: ") + snd_strerror(rc));
    }
    snd_pcm_close(pcm);
    m_running.store(false);
    return;
  }

  if (on_status_) on_status_("Receiving");

  constexpr snd_pcm_uframes_t kPeriodFrames = 2048;
  size_t const frame_bytes = channels * sizeof(int16_t);
  std::vector<char> buf(kPeriodFrames * frame_bytes);

  while (m_running.load()) {
    snd_pcm_sframes_t n = snd_pcm_readi(pcm, buf.data(), kPeriodFrames);
    if (n == -EPIPE) {
      snd_pcm_prepare(pcm);
      continue;
    } else if (n == -ESTRPIPE) {
      while ((rc = snd_pcm_resume(pcm)) == -EAGAIN && m_running.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      if (rc < 0) snd_pcm_prepare(pcm);
      continue;
    } else if (n < 0) {
      if (!m_running.load()) break;
      int rec = snd_pcm_recover(pcm, static_cast<int>(n), 1);
      if (rec < 0) {
        if (on_error_) {
          on_error_(std::string("ALSA capture read error: ") + snd_strerror(rec));
        }
        break;
      }
      continue;
    }

    if (n > 0 && !m_suspended.load() && m_sink && m_sink->isOpen()) {
      m_sink->write(buf.data(), static_cast<int64_t>(static_cast<size_t>(n) * frame_bytes));
    }
  }

  snd_pcm_drop(pcm);
  snd_pcm_close(pcm);
}

void SoundInput::suspend()
{
  m_suspended.store(true);
}

void SoundInput::resume()
{
  if (m_sink) m_sink->reset();
  m_suspended.store(false);
}

void SoundInput::reset(bool /*report_dropped_frames*/)
{
  if (m_sink) m_sink->reset();
}

void SoundInput::stop()
{
  m_running.store(false);
  if (m_thread.joinable()) {
    m_thread.join();
  }
  if (m_sink) {
    m_sink->close();
    m_sink = nullptr;
  }
}
