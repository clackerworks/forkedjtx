#include "soundin.h"

#include <alsa/asoundlib.h>
#include <chrono>
#include <vector>

SoundInput::~SoundInput()
{
  stop();
}

void SoundInput::start(std::string const& device_name, unsigned sample_rate,
                       AudioChannel ch, SampleCallback on_samples)
{
  stop();
  if (!on_samples) {
    if (on_error_) on_error_("Audio input callback is empty");
    return;
  }
  std::string dev = device_name.empty() ? std::string("default") : device_name;
  suspended_.store(false);
  running_.store(true);
  thread_ = std::thread(&SoundInput::capture_loop, this, dev, sample_rate, ch, std::move(on_samples));
}

void SoundInput::capture_loop(std::string device_name, unsigned sample_rate,
                              AudioChannel ch, SampleCallback on_samples)
{
  unsigned const channels = (ch == AudioChannel::Mono) ? 1u : 2u;
  snd_pcm_t * pcm = nullptr;
  int rc = snd_pcm_open(&pcm, device_name.c_str(), SND_PCM_STREAM_CAPTURE, 0);
  if (rc < 0) {
    if (on_error_) on_error_("ALSA capture open failed on '" + device_name + "': " + snd_strerror(rc));
    running_.store(false);
    return;
  }

  rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                          channels, sample_rate, 1, 100000);
  if (rc < 0) {
    if (on_error_) on_error_("ALSA capture set_params failed on '" + device_name + "': " + snd_strerror(rc));
    snd_pcm_close(pcm);
    running_.store(false);
    return;
  }

  rc = snd_pcm_prepare(pcm);
  if (rc < 0) {
    if (on_error_) on_error_(std::string("ALSA capture prepare failed: ") + snd_strerror(rc));
    snd_pcm_close(pcm);
    running_.store(false);
    return;
  }

  if (on_status_) on_status_("Receiving");

  constexpr snd_pcm_uframes_t kPeriodFrames = 2048;
  std::vector<int16_t> raw(kPeriodFrames * channels);
  std::vector<int16_t> mono(kPeriodFrames);

  while (running_.load()) {
    snd_pcm_sframes_t n = snd_pcm_readi(pcm, raw.data(), kPeriodFrames);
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
        if (on_error_) on_error_(std::string("ALSA capture read error: ") + snd_strerror(rec));
        break;
      }
      continue;
    }

    if (n > 0 && !suspended_.load()) {
      size_t frames = static_cast<size_t>(n);
      if (channels == 1u) {
        on_samples(raw.data(), frames);
      } else {
        size_t offset = (ch == AudioChannel::Right) ? 1u : 0u;
        for (size_t i = 0; i < frames; ++i) mono[i] = raw[i * 2u + offset];
        on_samples(mono.data(), frames);
      }
    }
  }

  snd_pcm_drop(pcm);
  snd_pcm_close(pcm);
}

void SoundInput::suspend() { suspended_.store(true); }
void SoundInput::resume()  { suspended_.store(false); }

void SoundInput::stop()
{
  running_.store(false);
  if (thread_.joinable()) thread_.join();
}
