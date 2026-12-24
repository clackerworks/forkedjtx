#include "ForkedJTXEngine.hpp"

#include <cmath>
#include <cstring>
#include <fftw3.h>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>
#include <QtEndian>

#include "Decoder/decodedtext.h"

extern dec_data_t dec_data;

namespace forkedjtx {

QJsonObject DecodedMessage::to_json() const
{
  QJsonObject o {
    {QStringLiteral("utc"), utc},
    {QStringLiteral("snr"), snr},
    {QStringLiteral("dt"), dt},
    {QStringLiteral("freq_hz"), freq_hz},
    {QStringLiteral("mode"), mode},
    {QStringLiteral("message"), message},
    {QStringLiteral("dial_freq_hz"), static_cast<qint64>(dial_freq_hz)},
    {QStringLiteral("is_cq"), is_cq},
    {QStringLiteral("raw"), raw}
  };
  if (mode == QLatin1String("WSPR")) {
    o.insert(QStringLiteral("rf_freq_mhz"), rf_freq_mhz);
    o.insert(QStringLiteral("drift"), drift);
    o.insert(QStringLiteral("callsign"), callsign);
    o.insert(QStringLiteral("grid"), grid);
    o.insert(QStringLiteral("power_dbm"), power_dbm);
  }
  return o;
}

ForkedJTXEngine::ForkedJTXEngine(EngineConfig * config, QObject * parent)
  : QObject(parent)
  , config_(config)
  , rig_(config, this)
  , sound_in_(this)
  , detector_(12000u, 15.0, 4u, this)
  , tone_gen_(48000u, this)
{
  shm_key_ = QStringLiteral("forkedjtx_%1").arg(QCoreApplication::applicationPid());
  data_dir_ = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
              + QStringLiteral("/forkedjtx");

  init_spectrum_fft();

  connect(&detector_, &Detector::framesWritten, this, &ForkedJTXEngine::on_frames_written);
  connect(&sound_in_, &SoundInput::error, this, &ForkedJTXEngine::error_occurred);
  connect(&sound_in_, &SoundInput::status, this, &ForkedJTXEngine::status_message);
  connect(&sound_out_, &SoundOutput::error, this, &ForkedJTXEngine::error_occurred);

  connect(&proc_jt9_, &QProcess::readyReadStandardOutput, this, &ForkedJTXEngine::on_jt9_stdout);
  connect(&proc_jt9_, &QProcess::readyReadStandardError, this, &ForkedJTXEngine::on_jt9_stderr);
  connect(&proc_jt9_, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished),
          this, &ForkedJTXEngine::on_jt9_finished);

  connect(&proc_wsprd_, &QProcess::readyReadStandardOutput, this, &ForkedJTXEngine::on_wsprd_stdout);
  connect(&proc_wsprd_, &QProcess::readyReadStandardError, this, &ForkedJTXEngine::on_wsprd_stderr);
  connect(&proc_wsprd_, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished),
          this, &ForkedJTXEngine::on_wsprd_finished);

  connect(&rig_, &RigController::rig_update, this, &ForkedJTXEngine::on_rig_update);
  connect(&rig_, &RigController::rig_failure, this, &ForkedJTXEngine::on_rig_failure);
}

ForkedJTXEngine::~ForkedJTXEngine()
{
  stop();
  destroy_spectrum_fft();
}

void ForkedJTXEngine::init_spectrum_fft()
{
  fft_in_ = fftwf_alloc_real(kSpectrumFftSize);
  fft_out_ = reinterpret_cast<float (*)[2]>(fftwf_alloc_complex(kSpectrumFftSize / 2 + 1));
  fft_plan_ = fftwf_plan_dft_r2c_1d(kSpectrumFftSize, fft_in_,
                                    reinterpret_cast<fftwf_complex *>(fft_out_), FFTW_ESTIMATE);
  hann_win_.resize(kSpectrumFftSize);
  constexpr double kTwoPi = 6.28318530717958647692;
  for (int i = 0; i < kSpectrumFftSize; ++i) {
    hann_win_[i] = static_cast<float>(0.5 * (1.0 - std::cos(kTwoPi * i / (kSpectrumFftSize - 1))));
  }
}

void ForkedJTXEngine::destroy_spectrum_fft()
{
  if (fft_plan_) { fftwf_destroy_plan(fft_plan_); fft_plan_ = nullptr; }
  if (fft_in_) { fftwf_free(fft_in_); fft_in_ = nullptr; }
  if (fft_out_) { fftwf_free(fft_out_); fft_out_ = nullptr; }
}

void ForkedJTXEngine::compute_spectrum(int kin)
{
  if (!fft_plan_ || kin < kSpectrumFftSize) return;
  int start = kin - kSpectrumFftSize;
  for (int i = 0; i < kSpectrumFftSize; ++i) {
    fft_in_[i] = static_cast<float>(dec_data.d2[start + i]) * hann_win_[i];
  }
  fftwf_execute(fft_plan_);

  constexpr float kMinDb = 0.0f;
  constexpr float kMaxDb = 100.0f;
  constexpr float kNorm = 2.0f / static_cast<float>(kSpectrumFftSize);
  constexpr float kDfHz = 12000.0f / static_cast<float>(kSpectrumFftSize);

  QByteArray bins(kSpectrumBins, '\0');
  auto * out = reinterpret_cast<quint8 *>(bins.data());
  for (int b = 0; b < kSpectrumBins; ++b) {
    float re = fft_out_[b][0] * kNorm;
    float im = fft_out_[b][1] * kNorm;
    float pwr = re * re + im * im;
    float db = (pwr > 1.0e-6f) ? (10.0f * std::log10(pwr)) : 0.0f;
    float norm = (db - kMinDb) / (kMaxDb - kMinDb);
    int v = static_cast<int>(std::lround(norm * 255.0f));
    out[b] = static_cast<quint8>(qBound(0, v, 255));
  }
  Q_EMIT spectrum_frame(bins, kDfHz, kMinDb, kMaxDb);
}

void ForkedJTXEngine::set_mode_name(QString const& mode)
{
  auto m = mode.trimmed().toUpper();
  if (m == QLatin1String("FT4")) {
    mode_name_ = QStringLiteral("FT4");
    tr_period_ = 7.5;
    samples_per_fft_ = 3456;
  } else if (m == QLatin1String("WSPR")) {
    mode_name_ = QStringLiteral("WSPR");
    tr_period_ = 120.0;
    samples_per_fft_ = 3456;
  } else {
    mode_name_ = QStringLiteral("FT8");
    tr_period_ = 15.0;
    samples_per_fft_ = 3456;
  }
  has_pending_decode_ = false;
  last_wspr_slot_ = -1;
  detector_.setTRPeriod(tr_period_);
  detector_.setBlockSize(samples_per_fft_);
  if (running_) {
    detector_.reset();
    Q_EMIT status_message(QStringLiteral("Mode changed to %1 (period=%2 s)")
                              .arg(mode_name_).arg(tr_period_, 0, 'f', 1));
  }
}

void ForkedJTXEngine::set_decode_depth(int depth)
{
  decode_depth_ = qBound(1, depth, 3);
}

void ForkedJTXEngine::set_rx_tx_freq(int rx_hz, int tx_hz)
{
  rx_freq_hz_ = rx_hz;
  tx_freq_hz_ = tx_hz;
}

void ForkedJTXEngine::set_decode_band_limits(int low_hz, int high_hz)
{
  nfa_ = low_hz;
  nfb_ = high_hz;
}

QString ForkedJTXEngine::find_jt9_binary() const
{
  if (!jt9_path_.isEmpty() && QFileInfo::exists(jt9_path_)) {
    return jt9_path_;
  }
  QStringList candidates {
    QCoreApplication::applicationDirPath() + QStringLiteral("/jt9"),
    QStringLiteral("/usr/local/bin/jt9"),
    QDir::homePath() + QStringLiteral("/src/wsjtx-git/build/jt9"),
    QDir::homePath() + QStringLiteral("/src/ws-3.2.0/build/jt9"),
    QStringLiteral("/usr/bin/jt9")
  };
  for (auto const& c : candidates) {
    if (QFileInfo(c).isExecutable()) {
      return c;
    }
  }
  return QString();
}

QString ForkedJTXEngine::find_wsprd_binary() const
{
  if (!wsprd_path_.isEmpty() && QFileInfo::exists(wsprd_path_)) {
    return wsprd_path_;
  }
  QStringList candidates {
    QCoreApplication::applicationDirPath() + QStringLiteral("/wsprd"),
    QStringLiteral("/usr/local/bin/wsprd"),
    QDir::homePath() + QStringLiteral("/src/wsjtx-git/build/wsprd"),
    QDir::homePath() + QStringLiteral("/src/ws-3.2.0/build/wsprd"),
    QStringLiteral("/usr/bin/wsprd")
  };
  for (auto const& c : candidates) {
    if (QFileInfo(c).isExecutable()) {
      return c;
    }
  }
  return QString();
}

bool ForkedJTXEngine::init_shared_memory()
{
  if (mem_jt9_.isAttached()) {
    mem_jt9_.detach();
  }
  mem_jt9_.setKey(shm_key_);
  int sz = static_cast<int>(sizeof(dec_data_t));
  if (!mem_jt9_.create(sz)) {
    if (mem_jt9_.attach()) {
      mem_jt9_.detach();
    }
    if (!mem_jt9_.create(sz)) {
      Q_EMIT error_occurred(QStringLiteral("Failed to create QSharedMemory (%1): %2")
                                .arg(shm_key_, mem_jt9_.errorString()));
      return false;
    }
  }
  std::memset(&dec_data, 0, sizeof(dec_data));
  mem_jt9_.lock();
  std::memset(mem_jt9_.data(), 0, static_cast<size_t>(mem_jt9_.size()));
  mem_jt9_.unlock();
  return true;
}

bool ForkedJTXEngine::start_jt9_process()
{
  QString jt9_bin = find_jt9_binary();
  if (jt9_bin.isEmpty()) {
    Q_EMIT error_occurred(QStringLiteral("Could not locate jt9 decoder binary (pass --jt9 <path>)"));
    return false;
  }
  QDir().mkpath(data_dir_);
  QString app_dir = QFileInfo(jt9_bin).absolutePath();
  int fftw_threads = qMin(qMax(QThread::idealThreadCount() - 1, 1), 3);

  QStringList args {
    QStringLiteral("-s"), shm_key_,
    QStringLiteral("-w"), QStringLiteral("1"),
    QStringLiteral("-m"), QString::number(fftw_threads),
    QStringLiteral("-e"), app_dir,
    QStringLiteral("-a"), data_dir_,
    QStringLiteral("-t"), temp_dir_.path()
  };

  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QStringLiteral("OMP_STACKSIZE"), QStringLiteral("4M"));
  proc_jt9_.setProcessEnvironment(env);
  proc_jt9_.start(jt9_bin, args, QIODevice::ReadWrite | QIODevice::Unbuffered);
  if (!proc_jt9_.waitForStarted(5000)) {
    Q_EMIT error_occurred(QStringLiteral("Failed to start jt9 (%1): %2")
                              .arg(jt9_bin, proc_jt9_.errorString()));
    return false;
  }
  Q_EMIT status_message(QStringLiteral("Started jt9 (%1) shm=%2").arg(jt9_bin, shm_key_));
  return true;
}

void ForkedJTXEngine::stop_jt9_process()
{
  if (proc_jt9_.state() != QProcess::NotRunning) {
    to_jt9(0, 999, 1);
    if (!proc_jt9_.waitForFinished(2000)) {
      proc_jt9_.terminate();
      if (!proc_jt9_.waitForFinished(1000)) {
        proc_jt9_.kill();
        proc_jt9_.waitForFinished(1000);
      }
    }
  }
  if (mem_jt9_.isAttached()) {
    mem_jt9_.detach();
  }
}

void ForkedJTXEngine::stop_wsprd_process()
{
  if (proc_wsprd_.state() != QProcess::NotRunning) {
    proc_wsprd_.terminate();
    if (!proc_wsprd_.waitForFinished(1500)) {
      proc_wsprd_.kill();
      proc_wsprd_.waitForFinished(1000);
    }
  }
  if (!wspr_active_wav_.isEmpty()) {
    QFile::remove(wspr_active_wav_);
    wspr_active_wav_.clear();
  }
}

void ForkedJTXEngine::to_jt9(qint32 n, qint32 istart, qint32 idone)
{
  if (!mem_jt9_.isAttached()) return;
  if (auto * dd = reinterpret_cast<dec_data_t *>(mem_jt9_.data())) {
    mem_jt9_.lock();
    dd->ipc[0] = n;
    if (istart >= 0) dd->ipc[1] = istart;
    if (idone >= 0) dd->ipc[2] = idone;
    mem_jt9_.unlock();
  }
}

bool ForkedJTXEngine::start()
{
  if (running_) return true;
  if (!config_) {
    Q_EMIT error_occurred(QStringLiteral("EngineConfig is null"));
    return false;
  }

  if (!init_shared_memory()) return false;
  if (!start_jt9_process()) {
    stop_jt9_process();
    return false;
  }

  detector_.setTRPeriod(tr_period_);
  detector_.setBlockSize(samples_per_fft_);

  cached_audio_inputs_ = EngineConfig::available_audio_devices(QAudio::AudioInput);
  cached_audio_outputs_ = EngineConfig::available_audio_devices(QAudio::AudioOutput);

  auto in_dev = config_->resolve_audio_input();
  auto out_dev = config_->resolve_audio_output();
  sound_out_.setFormat(out_dev, config_->audio_output_channel() == AudioDevice::Mono ? 1u : 2u, 4096);
  sound_out_.resetAttenuation();

  Q_EMIT status_message(QStringLiteral("Opening RX audio: %1 (ch=%2)")
                            .arg(in_dev.deviceName())
                            .arg(static_cast<int>(config_->audio_input_channel())));
  sound_in_.start(in_dev, -1, &detector_, 4u, config_->audio_input_channel());

  if (use_rig_) {
    rig_.open(true);
  }

  running_ = true;
  decoder_busy_ = false;
  has_pending_decode_ = false;
  last_ihsym_ = 0;
  last_wspr_slot_ = -1;
  active_period_utc_ = -1;
  decodes_in_period_ = 0;
  seen_in_period_.clear();
  Q_EMIT started();
  return true;
}

void ForkedJTXEngine::stop()
{
  if (!running_) return;
  running_ = false;
  has_pending_decode_ = false;
  stop_tune();
  sound_in_.stop();
  detector_.close();
  if (use_rig_) {
    rig_.close();
  }
  stop_wsprd_process();
  stop_jt9_process();
  Q_EMIT stopped();
}

void ForkedJTXEngine::set_dial_frequency(Radio::Frequency hz)
{
  dial_freq_hz_ = hz;
  if (use_rig_) {
    rig_.set_frequency(hz);
  }
}

void ForkedJTXEngine::set_ptt(bool on)
{
  if (use_rig_) {
    rig_.set_ptt(on);
  }
}

void ForkedJTXEngine::start_tune(double audio_hz)
{
  if (!running_ || transmitting_) return;
  tone_gen_.set_frequency(audio_hz);
  tone_gen_.set_amplitude(0.95);
  tone_gen_.start(config_->audio_output_channel());
  if (use_rig_) {
    rig_.set_ptt(true);
  }
  sound_out_.restart(&tone_gen_);
  transmitting_ = true;
  Q_EMIT tx_state_changed(true);
}

void ForkedJTXEngine::stop_tune()
{
  if (!transmitting_) return;
  sound_out_.stop();
  tone_gen_.close();
  if (use_rig_) {
    rig_.set_ptt(false);
  }
  transmitting_ = false;
  Q_EMIT tx_state_changed(false);
}

void ForkedJTXEngine::compute_rx_level(int kin)
{
  int start = qMax(0, kin - samples_per_fft_);
  int count = kin - start;
  if (count <= 0) return;
  double sum_sq = 0.0;
  for (int i = start; i < kin; ++i) {
    double v = static_cast<double>(dec_data.d2[i]);
    sum_sq += v * v;
  }
  double rms = std::sqrt(sum_sq / static_cast<double>(count));
  double db = (rms > 1.0) ? (20.0 * std::log10(rms)) : 0.0;
  last_rx_db_ = db;
  Q_EMIT rx_level_changed(db);
}

void ForkedJTXEngine::on_frames_written(qint64 kin64)
{
  int kin = static_cast<int>(kin64);
  if (kin <= 0) return;
  compute_rx_level(kin);
  compute_spectrum(kin);

  int ihsym = kin / samples_per_fft_;
  last_ihsym_ = ihsym;

  if (mode_name_ == QLatin1String("FT8")) {
    to_jt9(ihsym, -1, -1);
    if (ihsym == 41 || ihsym == 47) {
      trigger_decode(ihsym, kin, false);
    } else if (ihsym == 50) {
      trigger_decode(ihsym, kin, true);
    }
  } else if (mode_name_ == QLatin1String("FT4")) {
    if (ihsym == 21) {
      trigger_decode(ihsym, kin, true);
    }
  } else if (mode_name_ == QLatin1String("WSPR")) {
    // WSPR-2 transmission is 110.6s; decode at 114s (1,368,000 samples @ 12 kHz)
    constexpr int kWsprSamples = 114 * 12000;
    if (kin >= kWsprSamples) {
      qint64 slot = QDateTime::currentMSecsSinceEpoch() / 120000LL;
      if (slot != last_wspr_slot_) {
        last_wspr_slot_ = slot;
        trigger_wspr_decode(kin);
      }
    }
  }
}

bool ForkedJTXEngine::write_wav_12k(QString const& path, short int const * samples, int count) const
{
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    return false;
  }
  quint32 data_bytes = static_cast<quint32>(count) * 2u;
  quint32 riff_size = 36u + data_bytes;
  quint16 audio_fmt = 1u;   // PCM
  quint16 channels = 1u;    // Mono
  quint32 sample_rate = 12000u;
  quint32 byte_rate = sample_rate * channels * 2u;
  quint16 block_align = channels * 2u;
  quint16 bits_per_sample = 16u;
  quint32 fmt_chunk_size = 16u;

  QByteArray hdr(44, '\0');
  char * p = hdr.data();
  std::memcpy(p + 0, "RIFF", 4);
  qToLittleEndian(riff_size, reinterpret_cast<uchar *>(p + 4));
  std::memcpy(p + 8, "WAVE", 4);
  std::memcpy(p + 12, "fmt ", 4);
  qToLittleEndian(fmt_chunk_size, reinterpret_cast<uchar *>(p + 16));
  qToLittleEndian(audio_fmt, reinterpret_cast<uchar *>(p + 20));
  qToLittleEndian(channels, reinterpret_cast<uchar *>(p + 22));
  qToLittleEndian(sample_rate, reinterpret_cast<uchar *>(p + 24));
  qToLittleEndian(byte_rate, reinterpret_cast<uchar *>(p + 28));
  qToLittleEndian(block_align, reinterpret_cast<uchar *>(p + 32));
  qToLittleEndian(bits_per_sample, reinterpret_cast<uchar *>(p + 34));
  std::memcpy(p + 36, "data", 4);
  qToLittleEndian(data_bytes, reinterpret_cast<uchar *>(p + 40));

  if (f.write(hdr) != 44) return false;
  qint64 bytes = static_cast<qint64>(data_bytes);
  return f.write(reinterpret_cast<char const *>(samples), bytes) == bytes;
}

void ForkedJTXEngine::trigger_wspr_decode(int kin)
{
  if (proc_wsprd_.state() != QProcess::NotRunning) {
    Q_EMIT status_message(QStringLiteral("WSPR decode skipped: previous wsprd still running"));
    return;
  }
  QString wsprd_bin = find_wsprd_binary();
  if (wsprd_bin.isEmpty()) {
    Q_EMIT error_occurred(QStringLiteral("Could not locate wsprd binary (pass --wsprd <path>)"));
    return;
  }

  constexpr int kWsprSamples = 114 * 12000;
  int copy_n = qMin(kin, kWsprSamples);

  qint64 now_ms = QDateTime::currentMSecsSinceEpoch();
  qint64 slot_start_ms = (now_ms / 120000LL) * 120000LL;
  QDateTime slot_dt = QDateTime::fromMSecsSinceEpoch(slot_start_ms, Qt::UTC);
  // wsprd parses YYMMDD_HHMM directly from the 11 chars before ".wav"
  QString stamp = slot_dt.toString(QStringLiteral("yyMMdd_HHmm"));
  QString wav_path = temp_dir_.path() + QLatin1Char('/') + stamp + QStringLiteral(".wav");

  if (!write_wav_12k(wav_path, dec_data.d2, copy_n)) {
    Q_EMIT error_occurred(QStringLiteral("Failed to write WSPR WAV file: %1").arg(wav_path));
    return;
  }

  QDir().mkpath(data_dir_);
  wspr_active_wav_ = wav_path;
  wspr_decode_dial_hz_ = dial_freq_hz_;
  wspr_decodes_in_cycle_ = 0;

  QStringList args;
  if (decode_depth_ == 1) {
    args << QStringLiteral("-qB");
  } else if (decode_depth_ == 2) {
    args << QStringLiteral("-C") << QStringLiteral("500") << QStringLiteral("-o") << QStringLiteral("4");
  } else {
    args << QStringLiteral("-C") << QStringLiteral("500") << QStringLiteral("-o") << QStringLiteral("4") << QStringLiteral("-d");
  }
  args << QStringLiteral("-w") // wideband +/- 150 Hz around 1500 Hz
       << QStringLiteral("-a") << data_dir_
       << QStringLiteral("-f") << QString::number(static_cast<double>(wspr_decode_dial_hz_) / 1.0e6, 'f', 6)
       << wav_path;

  Q_EMIT status_message(QStringLiteral("Decode pass: WSPR utc=%1 dial=%2 MHz depth=%3 rx=%4 dB")
                            .arg(slot_dt.toString(QStringLiteral("HHmm")))
                            .arg(static_cast<double>(wspr_decode_dial_hz_) / 1.0e6, 0, 'f', 6)
                            .arg(decode_depth_)
                            .arg(last_rx_db_, 0, 'f', 1));
  proc_wsprd_.start(wsprd_bin, args, QIODevice::ReadOnly | QIODevice::Unbuffered);
}

void ForkedJTXEngine::on_wsprd_stdout()
{
  static const QRegularExpression ws_re(QStringLiteral("\\s+"));
  while (proc_wsprd_.canReadLine()) {
    QString line = QString::fromLatin1(proc_wsprd_.readLine()).trimmed();
    if (line.isEmpty()) continue;
    if (line.contains(QStringLiteral("<DecodeFinished>"))) {
      Q_EMIT status_message(QStringLiteral("WSPR decode finished (%1 spots)").arg(wspr_decodes_in_cycle_));
      Q_EMIT decode_cycle_finished(wspr_decodes_in_cycle_);
      continue;
    }

    // Format from wsprd.c: "HHMM SNR DT FREQ_MHZ DRIFT CALL GRID PWR" (7 or 8 tokens)
    QStringList f = line.split(ws_re, Qt::SkipEmptyParts);
    if (f.size() < 6) continue;

    bool ok_snr = false, ok_dt = false, ok_freq = false, ok_drift = false;
    int snr = f[1].toInt(&ok_snr);
    double dt = f[2].toDouble(&ok_dt);
    double rf_mhz = f[3].toDouble(&ok_freq);
    int drift = f[4].toInt(&ok_drift);
    if (!ok_snr || !ok_dt || !ok_freq || !ok_drift) continue;

    DecodedMessage msg;
    msg.mode = QStringLiteral("WSPR");
    msg.utc = f[0];
    msg.snr = snr;
    msg.dt = std::round(dt * 10.0) / 10.0;
    msg.rf_freq_mhz = rf_mhz;
    msg.drift = drift;
    msg.dial_freq_hz = wspr_decode_dial_hz_;
    if (wspr_decode_dial_hz_ > 0) {
      msg.freq_hz = static_cast<int>(std::lround(rf_mhz * 1.0e6 - static_cast<double>(wspr_decode_dial_hz_)));
    } else {
      msg.freq_hz = 1500;
    }
    msg.callsign = f[5];
    if (f.size() >= 8) {
      msg.grid = f[6];
      msg.power_dbm = f[7].toInt();
    } else if (f.size() == 7) {
      bool ok_pwr = false;
      int p = f[6].toInt(&ok_pwr);
      if (ok_pwr) msg.power_dbm = p; else msg.grid = f[6];
    }
    msg.message = f.mid(5).join(QChar(' '));
    msg.is_cq = false;
    msg.raw = line;

    ++wspr_decodes_in_cycle_;
    recent_decodes_.append(msg);
    if (recent_decodes_.size() > kMaxRecentDecodes) {
      recent_decodes_.remove(0, recent_decodes_.size() - kMaxRecentDecodes);
    }
    Q_EMIT decode_received(msg);
  }
}

void ForkedJTXEngine::on_wsprd_stderr()
{
  auto err = QString::fromLocal8Bit(proc_wsprd_.readAllStandardError()).trimmed();
  if (!err.isEmpty()) {
    Q_EMIT status_message(QStringLiteral("wsprd stderr: %1").arg(err));
  }
}

void ForkedJTXEngine::on_wsprd_finished(int exit_code, QProcess::ExitStatus status)
{
  if (!wspr_active_wav_.isEmpty()) {
    QFile::remove(wspr_active_wav_);
    wspr_active_wav_.clear();
  }
  if (running_ && (status != QProcess::NormalExit || exit_code != 0)) {
    Q_EMIT error_occurred(QStringLiteral("wsprd exited abnormally (code=%1 status=%2)")
                              .arg(exit_code).arg(static_cast<int>(status)));
  }
}

void ForkedJTXEngine::populate_params(ParamsBlock & p, int ihsym, int kin, int & nutc_out)
{
  qint64 period_ms = static_cast<qint64>(tr_period_ * 1000.0);
  qint64 now_ms = QDateTime::currentMSecsSinceEpoch();
  qint64 seq_start_ms = (now_ms / period_ms) * period_ms;
  QDateTime seq_dt = QDateTime::fromMSecsSinceEpoch(seq_start_ms, Qt::UTC);
  QTime t = seq_dt.time();
  int nutc = (t.hour() * 100 + t.minute()) * 100 + t.second();
  nutc_out = nutc;

  std::memset(&p, 0, sizeof(p));
  p.nutc = nutc;
  p.ndiskdat = false;
  p.ntrperiod = static_cast<int>(std::lround(tr_period_));
  p.nQSOProgress = 0;
  p.nfqso = rx_freq_hz_;
  p.nftx = tx_freq_hz_;
  p.newdat = true;
  p.npts8 = (ihsym * samples_per_fft_) / 8;
  p.nfa = nfa_;
  p.nfSplit = 2700;
  p.nfb = nfb_;
  p.ntol = 20;
  p.kin = kin;
  p.nzhsym = ihsym;
  p.nsubmode = 0;
  p.nagain = false;
  p.ndepth = decode_depth_;
  p.lft8apon = true;
  p.lapcqonly = true;
  p.ljt65apon = false;
  p.napwid = 50;
  p.nmode = (mode_name_ == QLatin1String("FT4")) ? 5 : 8;
  p.ntxmode = p.nmode;
  p.minw = 0;
  p.nclearave = false;
  p.minSync = 0;
  p.emedelay = 0.0f;
  p.dttol = 3.0f;
  p.nlist = 0;
  p.n2pass = 2;
  p.nranera = 6;
  p.naggressive = 0;
  p.nrobust = false;
  p.nexp_decode = 0;
  p.max_drift = 0;
  p.b_even_seq = (nutc % 10) == 0;
  p.b_superfox = false;
  p.yymmdd = -1;

  auto copy_padded = [](char * dst, size_t dst_len, QString const& src) {
    std::memset(dst, ' ', dst_len);
    QByteArray b = src.toLatin1();
    std::memcpy(dst, b.constData(), qMin(static_cast<size_t>(b.size()), dst_len));
  };
  copy_padded(p.datetime, sizeof(p.datetime),
              seq_dt.toString(QStringLiteral("yyMMdd_HHmmss")));
  copy_padded(p.mycall, sizeof(p.mycall),
              config_ ? config_->my_callsign() : QString());
  copy_padded(p.mygrid, sizeof(p.mygrid),
              config_ ? config_->my_grid() : QString());
  copy_padded(p.hiscall, sizeof(p.hiscall), QString());
  copy_padded(p.hisgrid, sizeof(p.hisgrid), QString());
}

void ForkedJTXEngine::trigger_decode(int ihsym, int kin, bool queue_if_busy)
{
  if (!mem_jt9_.isAttached()) return;

  ParamsBlock p;
  int nutc = 0;
  populate_params(p, ihsym, kin, nutc);

  if (decoder_busy_) {
    if (queue_if_busy) {
      int copy_n = qMin(kin, NTMAX * RX_SAMPLE_RATE);
      pending_params_ = p;
      pending_kin_ = copy_n;
      pending_rx_db_ = last_rx_db_;
      pending_d2_.resize(copy_n);
      std::memcpy(pending_d2_.data(), dec_data.d2, static_cast<size_t>(copy_n) * sizeof(short int));
      has_pending_decode_ = true;
    }
    return;
  }

  dispatch_decode(p, dec_data.d2, kin, last_rx_db_);
}

void ForkedJTXEngine::dispatch_decode(ParamsBlock const& p, short int const * samples, int kin, double rx_db)
{
  if (!mem_jt9_.isAttached()) return;

  if (p.nutc != active_period_utc_) {
    active_period_utc_ = p.nutc;
    seen_in_period_.clear();
    decodes_in_period_ = 0;
  }

  int max_samples = qMin(static_cast<int>(tr_period_ * 12000.0), NTMAX * RX_SAMPLE_RATE);
  int copy_n = qMin(kin, max_samples);

  mem_jt9_.lock();
  auto * shm_dd = reinterpret_cast<dec_data_t *>(mem_jt9_.data());
  shm_dd->params = p;
  if (copy_n > 0) {
    std::memcpy(shm_dd->d2, samples, static_cast<size_t>(copy_n) * sizeof(short int));
  }
  if (copy_n < max_samples) {
    std::memset(&shm_dd->d2[copy_n], 0, static_cast<size_t>(max_samples - copy_n) * sizeof(short int));
  }
  mem_jt9_.unlock();

  Q_EMIT status_message(QStringLiteral("Decode pass: %1 utc=%2 ihsym=%3 kin=%4 depth=%5 rx=%6 dB")
                            .arg(mode_name_).arg(p.nutc, 6, 10, QChar('0'))
                            .arg(p.nzhsym).arg(copy_n).arg(p.ndepth).arg(rx_db, 0, 'f', 1));
  decoder_busy_ = true;
  to_jt9(p.nzhsym, 1, -1);
}

void ForkedJTXEngine::on_jt9_stdout()
{
  while (proc_jt9_.canReadLine()) {
    QByteArray raw = proc_jt9_.readLine();
    while (!raw.isEmpty() && (raw.endsWith('\n') || raw.endsWith('\r'))) {
      raw.chop(1);
    }
    QString line = QString::fromLatin1(raw);
    if (line.contains(QStringLiteral("<DecodeFinished>"))) {
      to_jt9(last_ihsym_, -1, 1);
      decoder_busy_ = false;
      Q_EMIT decode_cycle_finished(decodes_in_period_);
      if (has_pending_decode_ && running_) {
        has_pending_decode_ = false;
        dispatch_decode(pending_params_, pending_d2_.constData(), pending_kin_, pending_rx_db_);
      }
      continue;
    }
    if (line.trimmed().isEmpty()) continue;

    if (seen_in_period_.contains(line)) continue;
    seen_in_period_.insert(line);
    ++decodes_in_period_;

    DecodedText dt(line);
    DecodedMessage msg;
    msg.raw = line;
    msg.utc = line.left(6).trimmed();
    msg.snr = dt.snr();
    msg.dt = std::round(static_cast<double>(dt.dt()) * 10.0) / 10.0;
    msg.freq_hz = dt.frequencyOffset();
    msg.mode = mode_name_;
    auto words = dt.messageWords();
    msg.message = words.isEmpty() ? line.mid(24).trimmed() : words.first().trimmed();
    msg.dial_freq_hz = dial_freq_hz_;
    msg.is_cq = !dt.CQersCall().isEmpty();

    recent_decodes_.append(msg);
    if (recent_decodes_.size() > kMaxRecentDecodes) {
      recent_decodes_.remove(0, recent_decodes_.size() - kMaxRecentDecodes);
    }
    Q_EMIT decode_received(msg);
  }
}

void ForkedJTXEngine::on_jt9_stderr()
{
  auto err = QString::fromLocal8Bit(proc_jt9_.readAllStandardError()).trimmed();
  if (!err.isEmpty()) {
    Q_EMIT status_message(QStringLiteral("jt9 stderr: %1").arg(err));
  }
}

void ForkedJTXEngine::on_jt9_finished(int exit_code, QProcess::ExitStatus status)
{
  decoder_busy_ = false;
  if (running_) {
    Q_EMIT error_occurred(QStringLiteral("jt9 exited unexpectedly (code=%1 status=%2)")
                              .arg(exit_code).arg(static_cast<int>(status)));
  }
}

void ForkedJTXEngine::on_rig_update(Transceiver::TransceiverState const& state)
{
  last_rig_state_ = state;
  if (state.online() && state.frequency() > 0) {
    dial_freq_hz_ = state.frequency();
  }
  Q_EMIT rig_state_changed(state);
}

void ForkedJTXEngine::on_rig_failure(QString const& reason)
{
  Q_EMIT error_occurred(QStringLiteral("Rig failure: %1").arg(reason));
}

QJsonObject ForkedJTXEngine::status_json() const
{
  return QJsonObject {
    {QStringLiteral("running"), running_},
    {QStringLiteral("mode"), mode_name_},
    {QStringLiteral("decode_depth"), decode_depth_},
    {QStringLiteral("tr_period"), tr_period_},
    {QStringLiteral("dial_freq_hz"), static_cast<qint64>(dial_freq_hz_)},
    {QStringLiteral("rx_freq_hz"), rx_freq_hz_},
    {QStringLiteral("tx_freq_hz"), tx_freq_hz_},
    {QStringLiteral("rx_level_db"), std::round(last_rx_db_ * 10.0) / 10.0},
    {QStringLiteral("transmitting"), transmitting_},
    {QStringLiteral("rig_online"), rig_.is_online()},
    {QStringLiteral("ptt"), last_rig_state_.ptt()},
    {QStringLiteral("recent_decodes_count"), recent_decodes_.size()}
  };
}

QJsonArray ForkedJTXEngine::recent_decodes_json(int limit) const
{
  QJsonArray arr;
  int start = qMax(0, recent_decodes_.size() - qMax(0, limit));
  for (int i = start; i < recent_decodes_.size(); ++i) {
    arr.append(recent_decodes_[i].to_json());
  }
  return arr;
}

} // namespace forkedjtx
