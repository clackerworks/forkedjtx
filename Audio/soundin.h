// -*- Mode: C++ -*-
#ifndef SOUNDIN_H__
#define SOUNDIN_H__

#include <atomic>
#include <functional>
#include <string>
#include <thread>

#include "Audio/AudioDevice.hpp"

// Direct Linux ALSA capture stream feeding an AudioDevice sink (zero Qt).
class SoundInput
{
public:
  SoundInput() = default;
  ~SoundInput();

  SoundInput(SoundInput const&) = delete;
  SoundInput& operator=(SoundInput const&) = delete;

  void set_error_callback(std::function<void(std::string const&)> cb) { on_error_ = std::move(cb); }
  void set_status_callback(std::function<void(std::string const&)> cb) { on_status_ = std::move(cb); }

  void start(std::string const& deviceName, int framesPerBuffer, AudioDevice * sink,
             unsigned downSampleFactor, AudioDevice::Channel = AudioDevice::Mono);
  void suspend();
  void resume();
  void stop();
  void reset(bool report_dropped_frames);

private:
  void capture_loop(std::string device_name, unsigned sample_rate, unsigned channels);

  AudioDevice * m_sink {nullptr};
  std::atomic<bool> m_running {false};
  std::atomic<bool> m_suspended {false};
  std::thread m_thread;
  std::function<void(std::string const&)> on_error_;
  std::function<void(std::string const&)> on_status_;
};

#endif
