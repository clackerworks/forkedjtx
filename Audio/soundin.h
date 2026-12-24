#ifndef SOUNDIN_H__
#define SOUNDIN_H__

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#include "Audio/AudioChannel.hpp"

// Direct Linux ALSA capture delivering de-interleaved mono S16_LE PCM chunks via callback.
class SoundInput
{
public:
  using SampleCallback = std::function<void(int16_t const *, size_t)>;

  SoundInput() = default;
  ~SoundInput();

  SoundInput(SoundInput const&) = delete;
  SoundInput& operator=(SoundInput const&) = delete;

  void set_error_callback(std::function<void(std::string const&)> cb) { on_error_ = std::move(cb); }
  void set_status_callback(std::function<void(std::string const&)> cb) { on_status_ = std::move(cb); }

  void start(std::string const& device_name, unsigned sample_rate, AudioChannel ch, SampleCallback on_samples);
  void suspend();
  void resume();
  void stop();

private:
  void capture_loop(std::string device_name, unsigned sample_rate, AudioChannel ch, SampleCallback on_samples);

  std::atomic<bool> running_ {false};
  std::atomic<bool> suspended_ {false};
  std::thread thread_;
  std::function<void(std::string const&)> on_error_;
  std::function<void(std::string const&)> on_status_;
};

#endif
