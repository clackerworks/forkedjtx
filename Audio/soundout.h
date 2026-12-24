#ifndef SOUNDOUT_H__
#define SOUNDOUT_H__

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#include "Audio/AudioChannel.hpp"

// Direct Linux ALSA playback pulling mono S16_LE PCM frames from a callback.
class SoundOutput
{
public:
  using PullCallback = std::function<size_t(int16_t *, size_t)>;

  SoundOutput() = default;
  ~SoundOutput();

  SoundOutput(SoundOutput const&) = delete;
  SoundOutput& operator=(SoundOutput const&) = delete;

  void set_error_callback(std::function<void(std::string const&)> cb) { on_error_ = std::move(cb); }
  void set_status_callback(std::function<void(std::string const&)> cb) { on_status_ = std::move(cb); }

  void set_format(std::string const& device_name, AudioChannel ch, int frames_buffered = 0);
  void start(PullCallback pull_samples);
  void suspend();
  void resume();
  void stop();
  void set_attenuation(double dB);
  void reset_attenuation();
  double attenuation() const;

private:
  void playback_loop(std::string device_name, AudioChannel ch, PullCallback pull_samples);

  std::string device_name_ {"default"};
  AudioChannel channel_ {AudioChannel::Mono};
  int frames_buffered_ {0};
  std::atomic<double> volume_ {1.0};
  std::atomic<bool> running_ {false};
  std::atomic<bool> suspended_ {false};
  std::thread thread_;
  std::function<void(std::string const&)> on_error_;
  std::function<void(std::string const&)> on_status_;
};

#endif
