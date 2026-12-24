// -*- Mode: C++ -*-
#ifndef SOUNDIN_H__
#define SOUNDIN_H__

#include <atomic>
#include <thread>
#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>

#include "Audio/AudioDevice.hpp"

// Direct Linux ALSA capture stream feeding an AudioDevice sink (zero QtMultimedia).
class SoundInput : public QObject
{
  Q_OBJECT;

public:
  explicit SoundInput (QObject * parent = nullptr);
  ~SoundInput () override;

  Q_SLOT void start (QString const& deviceName, int framesPerBuffer, AudioDevice * sink,
                     unsigned downSampleFactor, AudioDevice::Channel = AudioDevice::Mono);
  Q_SLOT void suspend ();
  Q_SLOT void resume ();
  Q_SLOT void stop ();
  Q_SLOT void reset (bool report_dropped_frames);

  Q_SIGNAL void error (QString message) const;
  Q_SIGNAL void status (QString message) const;

private:
  void capture_loop (QString device_name, unsigned sample_rate, unsigned channels);
  void deliver_chunk (QByteArray const& chunk);

  QPointer<AudioDevice> m_sink;
  std::atomic<bool> m_running {false};
  std::atomic<bool> m_suspended {false};
  std::thread m_thread;
};

#endif
