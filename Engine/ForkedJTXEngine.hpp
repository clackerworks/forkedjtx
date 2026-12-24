#ifndef FORKEDJTX_ENGINE_HPP_
#define FORKEDJTX_ENGINE_HPP_

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QSharedMemory>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QVector>

#include "commons.h"
#include "Radio.hpp"
#include "EngineConfig.hpp"
#include "RigController.hpp"
#include "ToneGenerator.hpp"
#include "Audio/soundin.h"
#include "Audio/soundout.h"
#include "Detector/Detector.hpp"

struct fftwf_plan_s;

namespace forkedjtx {

struct DecodedMessage
{
  QString utc;
  int snr {0};
  double dt {0.0};
  int freq_hz {0};
  QString mode;
  QString message;
  Radio::Frequency dial_freq_hz {0};
  bool is_cq {false};
  QString raw;

  QJsonObject to_json() const;
};

// Headless digital-mode engine (QCoreApplication-compatible, zero QtWidgets).
// Owns EngineConfig, RigController, SoundInput/Detector, SoundOutput/ToneGenerator,
// FFT spectrum calculation, QSharedMemory (dec_data_t), and the jt9 subprocess.
class ForkedJTXEngine final : public QObject
{
  Q_OBJECT

public:
  static constexpr int kSpectrumFftSize = 2048;
  static constexpr int kSpectrumBins = 512; // 0 .. 3000 Hz at 12000/2048 = 5.859375 Hz/bin

  explicit ForkedJTXEngine(EngineConfig * config, QObject * parent = nullptr);
  ~ForkedJTXEngine() override;

  void set_jt9_path(QString const& path) { jt9_path_ = path; }
  void set_data_dir(QString const& dir) { data_dir_ = dir; }
  void set_mode_name(QString const& mode); // "FT8" or "FT4"
  void set_decode_depth(int depth);        // 1=Fast, 2=Normal, 3=Deep
  void set_rx_tx_freq(int rx_hz, int tx_hz);
  void set_decode_band_limits(int low_hz, int high_hz);
  void set_use_rig(bool enable) { use_rig_ = enable; }

  QString mode_name() const { return mode_name_; }
  int decode_depth() const { return decode_depth_; }
  double tr_period() const { return tr_period_; }
  bool is_running() const { return running_; }
  bool is_transmitting() const { return transmitting_; }
  double last_rx_db() const { return last_rx_db_; }
  EngineConfig * config() { return config_; }
  RigController * rig_controller() { return &rig_; }
  Transceiver::TransceiverState last_rig_state() const { return last_rig_state_; }

  // Cached before audio capture starts (calling QAudioDeviceInfo::availableDevices()
  // while ALSA capture is active breaks Qt5 libqtaudio_alsa).
  QStringList cached_audio_inputs() const { return cached_audio_inputs_; }
  QStringList cached_audio_outputs() const { return cached_audio_outputs_; }

  QJsonObject status_json() const;
  QJsonArray recent_decodes_json(int limit = 100) const;

public Q_SLOTS:
  bool start();
  void stop();

  void set_dial_frequency(Radio::Frequency hz);
  void set_ptt(bool on);
  void start_tune(double audio_hz = 1500.0);
  void stop_tune();

Q_SIGNALS:
  void started();
  void stopped();
  void rig_state_changed(Transceiver::TransceiverState const& state);
  void rx_level_changed(double db);
  void spectrum_frame(QByteArray const& bins_u8, float df_hz, float min_db, float max_db);
  void decode_received(DecodedMessage const& msg);
  void decode_cycle_finished(int total_in_period);
  void tx_state_changed(bool transmitting);
  void status_message(QString const& msg);
  void error_occurred(QString const& err);

private Q_SLOTS:
  void on_frames_written(qint64 kin);
  void on_jt9_stdout();
  void on_jt9_stderr();
  void on_jt9_finished(int exit_code, QProcess::ExitStatus status);
  void on_rig_update(Transceiver::TransceiverState const& state);
  void on_rig_failure(QString const& reason);

private:
  using ParamsBlock = decltype(dec_data_t::params);

  void init_spectrum_fft();
  void destroy_spectrum_fft();
  void compute_spectrum(int kin);

  QString find_jt9_binary() const;
  bool init_shared_memory();
  bool start_jt9_process();
  void stop_jt9_process();
  void to_jt9(qint32 n, qint32 istart, qint32 idone);
  void populate_params(ParamsBlock & p, int ihsym, int kin, int & nutc_out);
  void trigger_decode(int ihsym, int kin, bool queue_if_busy);
  void dispatch_decode(ParamsBlock const& p, short int const * samples, int kin, double rx_db);
  void compute_rx_level(int kin);

  EngineConfig * config_;
  RigController rig_;
  SoundInput sound_in_;
  Detector detector_;
  SoundOutput sound_out_;
  ToneGenerator tone_gen_;

  QSharedMemory mem_jt9_;
  QProcess proc_jt9_;
  QTemporaryDir temp_dir_;
  QString jt9_path_;
  QString data_dir_;
  QString shm_key_;

  QStringList cached_audio_inputs_;
  QStringList cached_audio_outputs_;

  QString mode_name_ {"FT8"};
  int decode_depth_ {3};
  double tr_period_ {15.0};
  int samples_per_fft_ {3456}; // FT8 half-symbol at 12 kHz (3456)
  int rx_freq_hz_ {1500};
  int tx_freq_hz_ {1500};
  int nfa_ {200};
  int nfb_ {3000};

  Radio::Frequency dial_freq_hz_ {0};
  Transceiver::TransceiverState last_rig_state_;
  double last_rx_db_ {-99.0};
  bool use_rig_ {true};
  bool running_ {false};
  bool transmitting_ {false};
  bool decoder_busy_ {false};
  int last_ihsym_ {0};
  int active_period_utc_ {-1};
  int decodes_in_period_ {0};
  QSet<QString> seen_in_period_;
  QVector<DecodedMessage> recent_decodes_;
  static constexpr int kMaxRecentDecodes = 200;

  bool has_pending_decode_ {false};
  ParamsBlock pending_params_ {};
  QVector<short int> pending_d2_;
  int pending_kin_ {0};
  double pending_rx_db_ {-99.0};

  float * fft_in_ {nullptr};
  float (*fft_out_)[2] {nullptr};
  fftwf_plan_s * fft_plan_ {nullptr};
  QVector<float> hann_win_;
};

} // namespace forkedjtx

#endif // FORKEDJTX_ENGINE_HPP_
