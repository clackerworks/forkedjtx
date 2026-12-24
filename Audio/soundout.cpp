#include "soundout.h"

#include <alsa/asoundlib.h>
#include <cmath>
#include <cstring>
#include <QIODevice>
#include <QMetaObject>
#include <vector>

SoundOutput::SoundOutput (QObject * parent)
  : QObject {parent}
{
}

SoundOutput::~SoundOutput ()
{
  stop ();
}

void SoundOutput::setFormat (QString const& deviceName, unsigned channels, int frames_buffered)
{
  Q_ASSERT (0 < channels && channels < 3);
  m_deviceName = deviceName.trimmed ().isEmpty () ? QStringLiteral ("default") : deviceName.trimmed ();
  m_channels = channels;
  m_framesBuffered = frames_buffered;
}

void SoundOutput::restart (QIODevice * source)
{
  stop ();
  if (!source) return;

  QString dev = m_deviceName.isEmpty () ? QStringLiteral ("default") : m_deviceName;
  m_suspended.store (false, std::memory_order_relaxed);
  m_running.store (true, std::memory_order_relaxed);
  m_thread = std::thread (&SoundOutput::playback_loop, this, dev, m_channels, source);
}

void SoundOutput::playback_loop (QString device_name, unsigned channels, QIODevice * source)
{
  snd_pcm_t * pcm = nullptr;
  QByteArray dev_bytes = device_name.toLocal8Bit ();
  int rc = snd_pcm_open (&pcm, dev_bytes.constData (), SND_PCM_STREAM_PLAYBACK, 0);
  if (rc < 0)
    {
      QString msg = QStringLiteral ("ALSA playback open failed (%1): %2")
                        .arg (device_name, QString::fromLocal8Bit (snd_strerror (rc)));
      m_running.store (false, std::memory_order_relaxed);
      QMetaObject::invokeMethod (this, [this, msg]() { Q_EMIT error (msg); }, Qt::QueuedConnection);
      return;
    }

  rc = snd_pcm_set_params (pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                           channels, 48000u, 1, 100000);
  if (rc < 0)
    {
      QString msg = QStringLiteral ("ALSA playback set_params failed (%1): %2")
                        .arg (device_name, QString::fromLocal8Bit (snd_strerror (rc)));
      snd_pcm_close (pcm);
      m_running.store (false, std::memory_order_relaxed);
      QMetaObject::invokeMethod (this, [this, msg]() { Q_EMIT error (msg); }, Qt::QueuedConnection);
      return;
    }

  QMetaObject::invokeMethod (this, [this]() { Q_EMIT status (tr ("Playing")); }, Qt::QueuedConnection);

  constexpr snd_pcm_uframes_t kChunkFrames = 1024;
  const size_t bytes_per_frame = channels * sizeof (qint16);
  std::vector<qint16> samples (kChunkFrames * channels);

  while (m_running.load (std::memory_order_relaxed))
    {
      if (m_suspended.load (std::memory_order_relaxed))
        {
          std::memset (samples.data (), 0, samples.size () * sizeof (qint16));
        }
      else
        {
          qint64 got = source->read (reinterpret_cast<char *> (samples.data ()),
                                     static_cast<qint64> (kChunkFrames * bytes_per_frame));
          if (got <= 0)
            {
              break;
            }
          size_t got_samples = static_cast<size_t> (got) / sizeof (qint16);
          if (got_samples < samples.size ())
            {
              std::memset (samples.data () + got_samples, 0,
                           (samples.size () - got_samples) * sizeof (qint16));
            }
          double vol = m_volume.load (std::memory_order_relaxed);
          if (vol < 0.9999)
            {
              for (size_t i = 0; i < got_samples; ++i)
                {
                  samples[i] = static_cast<qint16> (std::lround (samples[i] * vol));
                }
            }
        }

      snd_pcm_sframes_t written = snd_pcm_writei (pcm, samples.data (), kChunkFrames);
      if (written < 0)
        {
          if (!m_running.load (std::memory_order_relaxed)) break;
          int rec = snd_pcm_recover (pcm, static_cast<int> (written), 1);
          if (rec < 0)
            {
              QString msg = QStringLiteral ("ALSA playback write error: %1")
                                .arg (QString::fromLocal8Bit (snd_strerror (rec)));
              QMetaObject::invokeMethod (this, [this, msg]() { Q_EMIT error (msg); }, Qt::QueuedConnection);
              break;
            }
        }
    }

  snd_pcm_drop (pcm);
  snd_pcm_close (pcm);
}

void SoundOutput::suspend ()
{
  m_suspended.store (true, std::memory_order_relaxed);
  Q_EMIT status (tr ("Suspended"));
}

void SoundOutput::resume ()
{
  m_suspended.store (false, std::memory_order_relaxed);
  Q_EMIT status (tr ("Playing"));
}

void SoundOutput::reset ()
{
}

void SoundOutput::stop ()
{
  bool was_running = m_running.exchange (false, std::memory_order_relaxed);
  if (m_thread.joinable ())
    {
      m_thread.join ();
    }
  if (was_running)
    {
      Q_EMIT status (tr ("Stopped"));
    }
}

qreal SoundOutput::attenuation () const
{
  double vol = m_volume.load (std::memory_order_relaxed);
  return (vol > 1.0e-6) ? (-20.0 * std::log10 (vol)) : 99.0;
}

void SoundOutput::setAttenuation (qreal dB)
{
  double gain = std::pow (10.0, -0.05 * static_cast<double> (dB));
  m_volume.store (qBound (0.0, gain, 1.0), std::memory_order_relaxed);
}

void SoundOutput::resetAttenuation ()
{
  m_volume.store (1.0, std::memory_order_relaxed);
}
