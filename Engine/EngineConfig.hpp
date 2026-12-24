#ifndef ENGINE_CONFIG_HPP_
#define ENGINE_CONFIG_HPP_

#include <QObject>
#include <QString>
#include <QAudio>
#include <QAudioDeviceInfo>
#include <QJsonObject>

#include "Radio.hpp"
#include "Audio/AudioDevice.hpp"
#include "Transceiver/Transceiver.hpp"
#include "Transceiver/TransceiverFactory.hpp"

class QSettings;

namespace forkedjtx {

// Pure headless configuration store (QtCore + QtMultimedia only; zero QtWidgets/QtGui).
// Compatible with existing ~/.config/WSJT-X.ini [Configuration] keys.
class EngineConfig final : public QObject
{
  Q_OBJECT

public:
  enum DataMode { data_mode_none = 0, data_mode_USB, data_mode_data };
  Q_ENUM(DataMode)

  struct CalibrationParams
  {
    double intercept {0.0};
    double slope_ppm {0.0};
  };

  explicit EngineConfig(QSettings * settings, QObject * parent = nullptr);
  ~EngineConfig() override = default;

  void load();
  void save() const;

  // Station identity
  QString my_callsign() const { return my_callsign_; }
  void set_my_callsign(QString const& call);

  QString my_grid() const { return my_grid_; }
  void set_my_grid(QString const& grid);

  // Rig / CAT / PTT parameters
  TransceiverFactory::ParameterPack const& rig_params() const { return rig_params_; }
  void set_rig_params(TransceiverFactory::ParameterPack const& params);

  DataMode data_mode() const { return data_mode_; }
  void set_data_mode(DataMode mode);

  bool split_mode() const
  {
    return rig_params_.split_mode != TransceiverFactory::split_mode_none;
  }

  // Audio device names & channels (no QComboBox dependency)
  QString audio_input_name() const { return sound_in_name_; }
  void set_audio_input_name(QString const& name);
  AudioDevice::Channel audio_input_channel() const { return audio_in_channel_; }
  void set_audio_input_channel(AudioDevice::Channel ch);

  QString audio_output_name() const { return sound_out_name_; }
  void set_audio_output_name(QString const& name);
  AudioDevice::Channel audio_output_channel() const { return audio_out_channel_; }
  void set_audio_output_channel(AudioDevice::Channel ch);

  QAudioDeviceInfo resolve_audio_input() const;
  QAudioDeviceInfo resolve_audio_output() const;
  static QStringList available_audio_devices(QAudio::Mode mode);

  // Engine / DSP / Spotting parameters
  qint32 rx_bandwidth() const { return rx_bandwidth_; }
  void set_rx_bandwidth(qint32 hz);

  double tx_delay() const { return tx_delay_; }
  void set_tx_delay(double seconds);

  bool spot_to_psk_reporter() const { return psk_reporter_; }
  void set_spot_to_psk_reporter(bool enable);

  CalibrationParams calibration() const { return calibration_; }
  void set_calibration(CalibrationParams const& cal);

  Radio::Frequency apply_calibration(Radio::Frequency f) const;
  Radio::Frequency remove_calibration(Radio::Frequency f) const;

  // JSON serialization for thin frontends (Web / TUI / FLTK over RPC)
  QJsonObject to_json() const;
  bool apply_json(QJsonObject const& patch, QString * error = nullptr);

Q_SIGNALS:
  void config_changed();
  void rig_params_changed(TransceiverFactory::ParameterPack const& params, DataMode mode);
  void audio_input_changed(QString const& name, AudioDevice::Channel channel);
  void audio_output_changed(QString const& name, AudioDevice::Channel channel);

private:
  static QAudioDeviceInfo find_audio_device(QAudio::Mode mode, QString const& name);
  static QString channel_to_string(AudioDevice::Channel ch);
  static AudioDevice::Channel string_to_channel(QString const& s);

  QSettings * settings_;
  QString my_callsign_;
  QString my_grid_;
  TransceiverFactory::ParameterPack rig_params_;
  DataMode data_mode_ {data_mode_none};

  QString sound_in_name_ {"default"};
  QString sound_out_name_ {"default"};
  AudioDevice::Channel audio_in_channel_ {AudioDevice::Mono};
  AudioDevice::Channel audio_out_channel_ {AudioDevice::Mono};

  qint32 rx_bandwidth_ {2500};
  double tx_delay_ {0.2};
  bool psk_reporter_ {false};
  CalibrationParams calibration_;
};

} // namespace forkedjtx

#endif // ENGINE_CONFIG_HPP_
