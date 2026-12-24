// -*- Mode: C++ -*-
#ifndef SOUNDOUT_H__
#define SOUNDOUT_H__

#include <atomic>
#include <functional>
#include <string>
#include <thread>

#include "Audio/AudioDevice.hpp"

// Direct Linux ALSA playback stream pulling from an AudioDevice source (zero Qt).
class SoundOutput
{
public:
  SoundOutput() = default;
  ~SoundOutput();

  SoundOutput(SoundOutput const&) = delete;
  SoundOutput& operator=(SoundOutput const&) = delete;

  void set_error_callback(std::function<void(std::string const&)> cb) { on_error_ = std::move(cb); }
  void set_status_callback(std::function<void(std::string const&)> cb) { on_status_ = std::move(cb); }

  double attenuation() const;

  void setFormat(std::string const& deviceName, unsigned channels, int frames_buffered = 0);
  void restart(AudioDevice * source);
  void suspend();
  void resume();
  void reset();
  void stop();
  void setAttenuation(double dB);
  void resetAttenuation();

private:
  void playback_loop(std::string device_name, unsigned channels, AudioDevice * source);

  std::string m_deviceName {"default"};
  unsigned m_channels {1};
  int m_framesBuffered {0};
  std::atomic<double> m_volume {1.0};
  std::atomic<bool> m_running {false};
  std::atomic<bool> m_suspended {false};
  std::thread m_thread;
  std::function<void(std::string const&)> on_error_;
  std::function<void(std::string const&)> on_status_;
};

#endif
