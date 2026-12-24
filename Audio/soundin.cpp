#include "soundin.h"

#include <alsa/asoundlib.h>
#include <QMetaObject>
#include <vector>

#include "Logger.hpp"

SoundInput::SoundInput (QObject * parent)
  : QObject {parent}
{
}

SoundInput::~SoundInput ()
{
  stop ();
}

void SoundInput::start (QString const& deviceName, int /*framesPerBuffer*/, AudioDevice * sink,
                        unsigned downSampleFactor, AudioDevice::Channel channel)
{
  Q_ASSERT (sink);
  stop ();

  m_sink = sink;
  if (!m_sink->initialize (QIODevice::WriteOnly, channel))
    {
      Q_EMIT error (tr ("Failed to initialize audio sink device"));
      return;
    }

  unsigned channels = (AudioDevice::Mono == channel) ? 1u : 2u;
  unsigned sample_rate = 12000u * downSampleFactor;
  QString dev = deviceName.trimmed ().isEmpty () ? QStringLiteral ("default") : deviceName.trimmed ();

  m_suspended.store (false, std::memory_order_relaxed);
  m_running.store (true, std::memory_order_relaxed);
  m_thread = std::thread (&SoundInput::capture_loop, this, dev, sample_rate, channels);
}

void SoundInput::capture_loop (QString device_name, unsigned sample_rate, unsigned channels)
{
  snd_pcm_t * pcm = nullptr;
  QByteArray dev_bytes = device_name.toLocal8Bit ();
  int rc = snd_pcm_open (&pcm, dev_bytes.constData (), SND_PCM_STREAM_CAPTURE, 0);
  if (rc < 0)
    {
      QString msg = QStringLiteral ("ALSA capture open failed (%1): %2")
                        .arg (device_name, QString::fromLocal8Bit (snd_strerror (rc)));
      m_running.store (false, std::memory_order_relaxed);
      QMetaObject::invokeMethod (this, [this, msg]() { Q_EMIT error (msg); }, Qt::QueuedConnection);
      return;
    }

  // 100 ms latency target with ALSA soft resampling & format conversion (handles QDX S24_3LE -> S16_LE)
  rc = snd_pcm_set_params (pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                           channels, sample_rate, 1, 100000);
  if (rc < 0)
    {
      QString msg = QStringLiteral ("ALSA capture set_params failed (%1 @ %2 Hz ch=%3): %4")
                        .arg (device_name).arg (sample_rate).arg (channels)
                        .arg (QString::fromLocal8Bit (snd_strerror (rc)));
      snd_pcm_close (pcm);
      m_running.store (false, std::memory_order_relaxed);
      QMetaObject::invokeMethod (this, [this, msg]() { Q_EMIT error (msg); }, Qt::QueuedConnection);
      return;
    }

  QMetaObject::invokeMethod (this, [this]() { Q_EMIT status (tr ("Receiving")); }, Qt::QueuedConnection);

  constexpr snd_pcm_uframes_t kPeriodFrames = 2048; // ~42.6 ms at 48 kHz
  const size_t bytes_per_frame = channels * sizeof (qint16);
  std::vector<char> buf (kPeriodFrames * bytes_per_frame);

  while (m_running.load (std::memory_order_relaxed))
    {
      snd_pcm_sframes_t n = snd_pcm_readi (pcm, buf.data (), kPeriodFrames);
      if (n < 0)
        {
          if (!m_running.load (std::memory_order_relaxed)) break;
          int rec = snd_pcm_recover (pcm, static_cast<int> (n), 1);
          if (rec < 0)
            {
              QString msg = QStringLiteral ("ALSA capture read error: %1")
                                .arg (QString::fromLocal8Bit (snd_strerror (rec)));
              QMetaObject::invokeMethod (this, [this, msg]() { Q_EMIT error (msg); }, Qt::QueuedConnection);
              break;
            }
          continue;
        }
      if (n > 0 && !m_suspended.load (std::memory_order_relaxed))
        {
          QByteArray chunk (buf.data (), static_cast<int> (static_cast<size_t> (n) * bytes_per_frame));
          QMetaObject::invokeMethod (this, [this, chunk]() { deliver_chunk (chunk); }, Qt::QueuedConnection);
        }
    }

  snd_pcm_drop (pcm);
  snd_pcm_close (pcm);
}

void SoundInput::deliver_chunk (QByteArray const& chunk)
{
  if (!m_running.load (std::memory_order_relaxed) || !m_sink || !m_sink->isOpen ()) return;
  m_sink->write (chunk);
}

void SoundInput::suspend ()
{
  m_suspended.store (true, std::memory_order_relaxed);
  Q_EMIT status (tr ("Suspended"));
}

void SoundInput::resume ()
{
  if (m_sink) m_sink->reset ();
  m_suspended.store (false, std::memory_order_relaxed);
  Q_EMIT status (tr ("Receiving"));
}

void SoundInput::reset (bool /*report_dropped_frames*/)
{
}

void SoundInput::stop ()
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
