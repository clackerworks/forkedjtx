#include "soundout.h"

#include <alsa/asoundlib.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

SoundOutput::~SoundOutput()
{
  stop();
}

void SoundOutput::set_format(std::string const& device_name, AudioChannel ch, int frames_buffered)
{
  device_name_ = device_name.empty() ? std::string("default") : device_name;
  channel_ = ch;
  frames_buffered_ = frames_buffered;
}

void SoundOutput::start(PullCallback pull_samples)
{
  stop();
  if (!pull_samples) {
    if (on_error_) on_error_("Audio output callback is empty");
    return;
  }
  suspended_.store(false);
  running_.store(true);
  thread_ = std::thread(&SoundOutput::playback_loop, this, device_name_, channel_, std::move(pull_samples));
}

void SoundOutput::playback_loop(std::string device_name, AudioChannel ch, PullCallback pull_samples)
{
  unsigned const channels = (ch == AudioChannel::Mono) ? 1u : 2u;
  snd_pcm_t * pcm = nullptr;
  int rc = snd_pcm_open(&pcm, device_name.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
  if (rc < 0) {
    if (on_error_) on_error_("ALSA playback open failed on '" + device_name + "': " + snd_strerror(rc));
    running_.store(false);
    return;
  }

  unsigned const latency_us = (frames_buffered_ > 0)
      ? static_cast<unsigned>((static_cast<uint64_t>(frames_buffered_) * 1000000ULL) / 48000ULL)
      : 100000u;

  rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                          channels, 48000u, 1, latency_us < 20000u ? 20000u : latency_us);
  if (rc < 0) {
    if (on_error_) on_error_("ALSA playback set_params failed on '" + device_name + "': " + snd_strerror(rc));
    snd_pcm_close(pcm);
    running_.store(false);
    return;
  }

  rc = snd_pcm_prepare(pcm);
  if (rc < 0) {
    if (on_error_) on_error_(std::string("ALSA playback prepare failed: ") + snd_strerror(rc));
    snd_pcm_close(pcm);
    running_.store(false);
    return;
  }

  if (on_status_) on_status_("Transmitting");

  constexpr snd_pcm_uframes_t kPeriodFrames = 1024;
  std::vector<int16_t> mono(kPeriodFrames);
  std::vector<int16_t> out(kPeriodFrames * channels);

  while (running_.load()) {
    if (suspended_.load()) {
      std::memset(out.data(), 0, out.size() * sizeof(int16_t));
    } else {
      size_t got = pull_samples(mono.data(), kPeriodFrames);
      if (got < kPeriodFrames) {
        std::memset(mono.data() + got, 0, (kPeriodFrames - got) * sizeof(int16_t));
      }
      double const vol = volume_.load();
      for (size_t i = 0; i < kPeriodFrames; ++i) {
        int16_t s = (vol < 0.9999)
            ? static_cast<int16_t>(std::lrint(static_cast<double>(mono[i]) * vol))
            : mono[i];
        if (channels == 1u) {
          out[i] = s;
        } else if (ch == AudioChannel::Left) {
          out[i * 2u] = s; out[i * 2u + 1u] = 0;
        } else if (ch == AudioChannel::Right) {
          out[i * 2u] = 0; out[i * 2u + 1u] = s;
        } else {
          out[i * 2u] = s; out[i * 2u + 1u] = s;
        }
      }
    }

    snd_pcm_uframes_t offset = 0;
    while (offset < kPeriodFrames && running_.load()) {
      snd_pcm_sframes_t n = snd_pcm_writei(pcm, out.data() + offset * channels, kPeriodFrames - offset);
      if (n == -EPIPE) {
        snd_pcm_prepare(pcm);
        continue;
      } else if (n == -ESTRPIPE) {
        while ((rc = snd_pcm_resume(pcm)) == -EAGAIN && running_.load()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (rc < 0) snd_pcm_prepare(pcm);
        continue;
      } else if (n < 0) {
        if (!running_.load()) break;
        int rec = snd_pcm_recover(pcm, static_cast<int>(n), 1);
        if (rec < 0) {
          if (on_error_) on_error_(std::string("ALSA playback write error: ") + snd_strerror(rec));
          running_.store(false);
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

void SoundOutput::suspend() { suspended_.store(true); }
void SoundOutput::resume()  { suspended_.store(false); }

void SoundOutput::stop()
{
  running_.store(false);
  if (thread_.joinable()) thread_.join();
}

double SoundOutput::attenuation() const
{
  double v = volume_.load();
  return (v <= 1e-6) ? 120.0 : (-20.0 * std::log10(v));
}

void SoundOutput::set_attenuation(double dB)
{
  if (dB < 0.0) dB = 0.0;
  volume_.store(std::pow(10.0, -dB / 20.0));
}

void SoundOutput::reset_attenuation()
{
  volume_.store(1.0);
}
