#include "soundout.h"

#include <alsa/asoundlib.h>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

SoundOutput::~SoundOutput()
{
  stop();
}

void SoundOutput::setFormat(std::string const& deviceName, unsigned channels, int frames_buffered)
{
  m_deviceName = deviceName.empty() ? std::string("default") : deviceName;
  m_channels = (channels == 2u) ? 2u : 1u;
  m_framesBuffered = frames_buffered;
}

void SoundOutput::restart(AudioDevice * source)
{
  stop();
  if (!source) {
    if (on_error_) on_error_("Audio output source is null");
    return;
  }

  m_suspended.store(false);
  m_running.store(true);
  m_thread = std::thread(&SoundOutput::playback_loop, this, m_deviceName, m_channels, source);
}

void SoundOutput::playback_loop(std::string device_name, unsigned channels, AudioDevice * source)
{
  snd_pcm_t * pcm = nullptr;
  int rc = snd_pcm_open(&pcm, device_name.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
  if (rc < 0) {
    if (on_error_) {
      on_error_(std::string("ALSA playback open failed on '") + device_name + "': " + snd_strerror(rc));
    }
    m_running.store(false);
    return;
  }

  unsigned const latency_us = (m_framesBuffered > 0)
      ? static_cast<unsigned>((static_cast<uint64_t>(m_framesBuffered) * 1000000ULL) / 48000ULL)
      : 100000u;

  rc = snd_pcm_set_params(pcm,
                          SND_PCM_FORMAT_S16_LE,
                          SND_PCM_ACCESS_RW_INTERLEAVED,
                          channels,
                          48000u,
                          1,
                          latency_us < 20000u ? 20000u : latency_us);
  if (rc < 0) {
    if (on_error_) {
      on_error_(std::string("ALSA playback set_params failed on '") + device_name + "': " + snd_strerror(rc));
    }
    snd_pcm_close(pcm);
    m_running.store(false);
    return;
  }

  rc = snd_pcm_prepare(pcm);
  if (rc < 0) {
    if (on_error_) {
      on_error_(std::string("ALSA playback prepare failed: ") + snd_strerror(rc));
    }
    snd_pcm_close(pcm);
    m_running.store(false);
    return;
  }

  if (on_status_) on_status_("Transmitting");

  constexpr snd_pcm_uframes_t kPeriodFrames = 1024;
  size_t const frame_bytes = channels * sizeof(int16_t);
  std::vector<int16_t> buf(kPeriodFrames * channels);

  while (m_running.load()) {
    if (m_suspended.load()) {
      std::memset(buf.data(), 0, buf.size() * sizeof(int16_t));
    } else {
      int64_t got = source->read(reinterpret_cast<char *>(buf.data()),
                                 static_cast<int64_t>(kPeriodFrames * frame_bytes));
      if (got <= 0) {
        std::memset(buf.data(), 0, buf.size() * sizeof(int16_t));
      } else if (static_cast<size_t>(got) < kPeriodFrames * frame_bytes) {
        std::memset(reinterpret_cast<char *>(buf.data()) + got, 0,
                    kPeriodFrames * frame_bytes - static_cast<size_t>(got));
      }
      double const vol = m_volume.load();
      if (vol < 0.9999) {
        for (auto & s : buf) {
          s = static_cast<int16_t>(std::lrint(static_cast<double>(s) * vol));
        }
      }
    }

    snd_pcm_uframes_t offset = 0;
    while (offset < kPeriodFrames && m_running.load()) {
      snd_pcm_sframes_t n = snd_pcm_writei(pcm, buf.data() + offset * channels, kPeriodFrames - offset);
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
            on_error_(std::string("ALSA playback write error: ") + snd_strerror(rec));
          }
          m_running.store(false);
          break;
        }
        continue;
      }
      offset += static_cast<snd_pcm_uframes_t>(n);
    }
  }

  snd_pcm_drop(pcm);
  snd_pcm_close(pcm);
}

void SoundOutput::suspend()
{
  m_suspended.store(true);
}

void SoundOutput::resume()
{
  m_suspended.store(false);
}

void SoundOutput::reset()
{
  m_suspended.store(false);
}

void SoundOutput::stop()
{
  m_running.store(false);
  if (m_thread.joinable()) {
    m_thread.join();
  }
}

double SoundOutput::attenuation() const
{
  double v = m_volume.load();
  if (v <= 1e-6) return 120.0;
  return -20.0 * std::log10(v);
}

void SoundOutput::setAttenuation(double a)
{
  if (a < 0.0) a = 0.0;
  m_volume.store(std::pow(10.0, -a / 20.0));
}

void SoundOutput::resetAttenuation()
{
  m_volume.store(1.0);
}
