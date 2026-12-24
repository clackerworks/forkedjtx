// -*- Mode: C++ -*-
#ifndef SOUNDOUT_H__
#define SOUNDOUT_H__

#include <atomic>
#include <thread>
#include <QObject>
#include <QPointer>
#include <QString>

class QIODevice;

// Direct Linux ALSA playback stream pulling from a QIODevice source (zero QtMultimedia).
class SoundOutput : public QObject
{
  Q_OBJECT;

public:
  explicit SoundOutput (QObject * parent = nullptr);
  ~SoundOutput () override;

  qreal attenuation () const;

public Q_SLOTS:
  void setFormat (QString const& deviceName, unsigned channels, int frames_buffered = 0);
  void restart (QIODevice * source);
  void suspend ();
  void resume ();
  void reset ();
  void stop ();
  void setAttenuation (qreal);  // dB
  void resetAttenuation ();     // 0 dB

Q_SIGNALS:
  void error (QString message) const;
  void status (QString message) const;

private:
  void playback_loop (QString device_name, unsigned channels, QIODevice * source);

  QString m_deviceName;
  unsigned m_channels {1};
  int m_framesBuffered {0};
  std::atomic<double> m_volume {1.0};
  std::atomic<bool> m_running {false};
  std::atomic<bool> m_suspended {false};
  std::thread m_thread;
};

#endif
