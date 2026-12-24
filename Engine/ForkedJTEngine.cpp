#include "ForkedJTEngine.hpp"

#include <cmath>
#include <cstring>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QThread>

#include "Decoder/decodedtext.h"

extern dec_data_t dec_data;

namespace forkedjt {

QJsonObject DecodedMessage::to_json() const
{
  return QJsonObject {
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
}

ForkedJTEngine::ForkedJTEngine(EngineConfig * config, QObject * parent)
  : QObject(parent)
  , config_(config)
  , rig_(config, this)
  , sound_in_(this)
  , detector_(12000u, 15.0, 4u, this)
  , tone_gen_(48000u, this)
{
  shm_key_ = QStringLiteral("forkedjt_%1").arg(QCoreApplication::applicationPid());
  data_dir_ = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
              + QStringLiteral("/forkedjt");

  connect(&detector_, &Detector::framesWritten, this, &ForkedJTEngine::on_frames_written);
  connect(&sound_in_, &SoundInput::error, this, &ForkedJTEngine::error_occurred);
  connect(&sound_in_, &SoundInput::status, this, &ForkedJTEngine::status_message);
  connect(&sound_out_, &SoundOutput::error, this, &ForkedJTEngine::error_occurred);

  connect(&proc_jt9_, &QProcess::readyReadStandardOutput, this, &ForkedJTEngine::on_jt9_stdout);
  connect(&proc_jt9_, &QProcess::readyReadStandardError, this, &ForkedJTEngine::on_jt9_stderr);
  connect(&proc_jt9_, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished),
          this, &ForkedJTEngine::on_jt9_finished);

  connect(&rig_, &RigController::rig_update, this, &ForkedJTEngine::on_rig_update);
  connect(&rig_, &RigController::rig_failure, this, &ForkedJTEngine::on_rig_failure);
}

ForkedJTEngine::~ForkedJTEngine()
{
  stop();
}

void ForkedJTEngine::set_mode_name(QString const& mode)
{
  auto m = mode.trimmed().toUpper();
  if (m == QLatin1String("FT4")) {
    mode_name_ = QStringLiteral("FT4");
    tr_period_ = 7.5;
    samples_per_fft_ = 3456;
  } else {
    mode_name_ = QStringLiteral("FT8");
    tr_period_ = 15.0;
    samples_per_fft_ = 3456;
  }
  detector_.setTRPeriod(tr_period_);
  detector_.setBlockSize(samples_per_fft_);
}

void ForkedJTEngine::set_decode_depth(int depth)
{
  decode_depth_ = qBound(1, depth, 3);
}

void ForkedJTEngine::set_rx_tx_freq(int rx_hz, int tx_hz)
{
  rx_freq_hz_ = rx_hz;
  tx_freq_hz_ = tx_hz;
}

void ForkedJTEngine::set_decode_band_limits(int low_hz, int high_hz)
{
  nfa_ = low_hz;
  nfb_ = high_hz;
}

QString ForkedJTEngine::find_jt9_binary() const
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

bool ForkedJTEngine::init_shared_memory()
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

bool ForkedJTEngine::start_jt9_process()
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

void ForkedJTEngine::stop_jt9_process()
{
  if (proc_jt9_.state() != QProcess::NotRunning) {
    to_jt9(0, 999, 1); // signal jt9a.f90 clean exit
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

void ForkedJTEngine::to_jt9(qint32 n, qint32 istart, qint32 idone)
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

bool ForkedJTEngine::start()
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

  // Resolve both audio devices BEFORE starting capture: Qt5 libqtaudio_alsa
  // availableDevices() breaks an already-running QAlsaAudioInput stream.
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
  active_period_utc_ = -1;
  decodes_in_period_ = 0;
  seen_in_period_.clear();
  Q_EMIT started();
  return true;
}

void ForkedJTEngine::stop()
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
  stop_jt9_process();
  Q_EMIT stopped();
}

void ForkedJTEngine::set_dial_frequency(Radio::Frequency hz)
{
  dial_freq_hz_ = hz;
  if (use_rig_) {
    rig_.set_frequency(hz);
  }
}

void ForkedJTEngine::start_tune(double audio_hz)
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

void ForkedJTEngine::stop_tune()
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

void ForkedJTEngine::compute_rx_level(int kin)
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

void ForkedJTEngine::on_frames_written(qint64 kin64)
{
  int kin = static_cast<int>(kin64);
  if (kin <= 0) return;
  compute_rx_level(kin);

  int ihsym = kin / samples_per_fft_;
  last_ihsym_ = ihsym;

  if (mode_name_ == QLatin1String("FT8")) {
    to_jt9(ihsym, -1, -1);
    if (ihsym == 41 || ihsym == 47) {
      trigger_decode(ihsym, kin, false);
    } else if (ihsym == 50) {
      trigger_decode(ihsym, kin, true); // queue full-slot pass if earlier pass still running
    }
  } else if (mode_name_ == QLatin1String("FT4")) {
    if (ihsym == 21) {
      trigger_decode(ihsym, kin, true);
    }
  }
}

void ForkedJTEngine::populate_params(ParamsBlock & p, int ihsym, int kin, int & nutc_out)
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

void ForkedJTEngine::trigger_decode(int ihsym, int kin, bool queue_if_busy)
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

void ForkedJTEngine::dispatch_decode(ParamsBlock const& p, short int const * samples, int kin, double rx_db)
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

void ForkedJTEngine::on_jt9_stdout()
{
  while (proc_jt9_.canReadLine()) {
    QByteArray raw = proc_jt9_.readLine();
    while (!raw.isEmpty() && (raw.endsWith('\n') || raw.endsWith('\r'))) {
      raw.chop(1);
    }
    QString line = QString::fromLatin1(raw);
    if (line.contains(QStringLiteral("<DecodeFinished>"))) {
      to_jt9(last_ihsym_, -1, 1); // acknowledge completion to jt9a.f90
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
    msg.message = dt.messageWords().join(QChar(' '));
    msg.dial_freq_hz = dial_freq_hz_;
    msg.is_cq = !dt.CQersCall().isEmpty();
    Q_EMIT decode_received(msg);
  }
}

void ForkedJTEngine::on_jt9_stderr()
{
  auto err = QString::fromLocal8Bit(proc_jt9_.readAllStandardError()).trimmed();
  if (!err.isEmpty()) {
    Q_EMIT status_message(QStringLiteral("jt9 stderr: %1").arg(err));
  }
}

void ForkedJTEngine::on_jt9_finished(int exit_code, QProcess::ExitStatus status)
{
  decoder_busy_ = false;
  if (running_) {
    Q_EMIT error_occurred(QStringLiteral("jt9 exited unexpectedly (code=%1 status=%2)")
                              .arg(exit_code).arg(static_cast<int>(status)));
  }
}

void ForkedJTEngine::on_rig_update(Transceiver::TransceiverState const& state)
{
  if (state.online() && state.frequency() > 0) {
    dial_freq_hz_ = state.frequency();
  }
  Q_EMIT rig_state_changed(state);
}

void ForkedJTEngine::on_rig_failure(QString const& reason)
{
  Q_EMIT error_occurred(QStringLiteral("Rig failure: %1").arg(reason));
}

QJsonObject ForkedJTEngine::status_json() const
{
  return QJsonObject {
    {QStringLiteral("running"), running_},
    {QStringLiteral("mode"), mode_name_},
    {QStringLiteral("decode_depth"), decode_depth_},
    {QStringLiteral("tr_period"), tr_period_},
    {QStringLiteral("dial_freq_hz"), static_cast<qint64>(dial_freq_hz_)},
    {QStringLiteral("rx_freq_hz"), rx_freq_hz_},
    {QStringLiteral("tx_freq_hz"), tx_freq_hz_},
    {QStringLiteral("rx_level_db"), last_rx_db_},
    {QStringLiteral("transmitting"), transmitting_},
    {QStringLiteral("rig_online"), rig_.is_online()}
  };
}

} // namespace forkedjt
