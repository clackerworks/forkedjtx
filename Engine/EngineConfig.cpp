#include "EngineConfig.hpp"

#include <alsa/asoundlib.h>
#include <cstdlib>
#include <cstring>

#include <cmath>
#include <QSettings>
#include <QStringList>
#include "SettingsGroup.hpp"

namespace forkedjtx {

namespace {

QString ptt_method_to_string(TransceiverFactory::PTTMethod m)
{
  switch (m) {
  case TransceiverFactory::PTT_method_CAT: return QStringLiteral("CAT");
  case TransceiverFactory::PTT_method_DTR: return QStringLiteral("DTR");
  case TransceiverFactory::PTT_method_RTS: return QStringLiteral("RTS");
  default: return QStringLiteral("VOX");
  }
}

TransceiverFactory::PTTMethod string_to_ptt_method(QString const& s)
{
  auto u = s.trimmed().toUpper();
  if (u == QLatin1String("CAT")) return TransceiverFactory::PTT_method_CAT;
  if (u == QLatin1String("DTR")) return TransceiverFactory::PTT_method_DTR;
  if (u == QLatin1String("RTS")) return TransceiverFactory::PTT_method_RTS;
  return TransceiverFactory::PTT_method_VOX;
}

QString split_mode_to_string(TransceiverFactory::SplitMode m)
{
  switch (m) {
  case TransceiverFactory::split_mode_rig: return QStringLiteral("Rig");
  case TransceiverFactory::split_mode_emulate: return QStringLiteral("FakeIt");
  default: return QStringLiteral("None");
  }
}

TransceiverFactory::SplitMode string_to_split_mode(QString const& s)
{
  auto u = s.trimmed().toLower();
  if (u == QLatin1String("rig")) return TransceiverFactory::split_mode_rig;
  if (u == QLatin1String("fakeit") || u == QLatin1String("emulate")) return TransceiverFactory::split_mode_emulate;
  return TransceiverFactory::split_mode_none;
}

} // namespace

EngineConfig::EngineConfig(QSettings * settings, QObject * parent)
  : QObject(parent)
  , settings_(settings)
{
  rig_params_.rig_name = QString::fromLatin1(TransceiverFactory::basic_transceiver_name_);
  rig_params_.baud = 4800;
  rig_params_.data_bits = TransceiverFactory::default_data_bits;
  rig_params_.stop_bits = TransceiverFactory::default_stop_bits;
  rig_params_.handshake = TransceiverFactory::handshake_default;
  rig_params_.force_dtr = false;
  rig_params_.dtr_high = false;
  rig_params_.force_rts = false;
  rig_params_.rts_high = false;
  rig_params_.ptt_type = TransceiverFactory::PTT_method_VOX;
  rig_params_.audio_source = TransceiverFactory::TX_audio_source_front;
  rig_params_.split_mode = TransceiverFactory::split_mode_none;
  rig_params_.poll_interval = 1;
}

void EngineConfig::load()
{
  if (!settings_) return;
  SettingsGroup g {settings_, QStringLiteral("Configuration")};

  my_callsign_ = settings_->value(QStringLiteral("MyCall")).toString().trimmed().toUpper();
  my_grid_ = settings_->value(QStringLiteral("MyGrid")).toString().trimmed();

  rig_params_.rig_name = settings_->value(
      QStringLiteral("Rig"),
      QString::fromLatin1(TransceiverFactory::basic_transceiver_name_)).toString();
  rig_params_.serial_port = settings_->value(QStringLiteral("CATSerialPort")).toString();
  rig_params_.network_port = settings_->value(QStringLiteral("CATNetworkPort")).toString();
  rig_params_.usb_port = settings_->value(QStringLiteral("CATUSBPort")).toString();
  rig_params_.baud = settings_->value(QStringLiteral("CATSerialRate"), 4800).toInt();
  rig_params_.data_bits = settings_->value(
      QStringLiteral("CATDataBits"),
      QVariant::fromValue(TransceiverFactory::default_data_bits)).value<TransceiverFactory::DataBits>();
  rig_params_.stop_bits = settings_->value(
      QStringLiteral("CATStopBits"),
      QVariant::fromValue(TransceiverFactory::default_stop_bits)).value<TransceiverFactory::StopBits>();
  rig_params_.handshake = settings_->value(
      QStringLiteral("CATHandshake"),
      QVariant::fromValue(TransceiverFactory::handshake_default)).value<TransceiverFactory::Handshake>();
  rig_params_.force_dtr = settings_->value(QStringLiteral("CATForceDTR"), false).toBool();
  rig_params_.dtr_high = settings_->value(QStringLiteral("DTR"), false).toBool();
  rig_params_.force_rts = settings_->value(QStringLiteral("CATForceRTS"), false).toBool();
  rig_params_.rts_high = settings_->value(QStringLiteral("RTS"), false).toBool();
  rig_params_.ptt_type = settings_->value(
      QStringLiteral("PTTMethod"),
      QVariant::fromValue(TransceiverFactory::PTT_method_VOX)).value<TransceiverFactory::PTTMethod>();
  rig_params_.ptt_port = settings_->value(QStringLiteral("PTTport")).toString();
  rig_params_.audio_source = settings_->value(
      QStringLiteral("TXAudioSource"),
      QVariant::fromValue(TransceiverFactory::TX_audio_source_front)).value<TransceiverFactory::TXAudioSource>();
  rig_params_.split_mode = settings_->value(
      QStringLiteral("SplitMode"),
      QVariant::fromValue(TransceiverFactory::split_mode_none)).value<TransceiverFactory::SplitMode>();
  rig_params_.poll_interval = settings_->value(QStringLiteral("Polling"), 1).toInt();

  // Read WSJT-X Configuration::DataMode compatibly (int fallback if QVariant enum differs)
  auto dm = settings_->value(QStringLiteral("DataMode"));
  if (dm.canConvert<int>()) {
    auto v = dm.toInt();
    if (v >= data_mode_none && v <= data_mode_data) {
      data_mode_ = static_cast<DataMode>(v);
    }
  }

  sound_in_name_ = settings_->value(QStringLiteral("SoundInName"), QStringLiteral("default")).toString();
  sound_out_name_ = settings_->value(QStringLiteral("SoundOutName"), QStringLiteral("default")).toString();
  audio_in_channel_ = string_to_channel(settings_->value(QStringLiteral("AudioInputChannel"), QStringLiteral("Mono")).toString());
  audio_out_channel_ = string_to_channel(settings_->value(QStringLiteral("AudioOutputChannel"), QStringLiteral("Mono")).toString());

  rx_bandwidth_ = settings_->value(QStringLiteral("RxBandwidth"), 2500).toInt();
  tx_delay_ = settings_->value(QStringLiteral("TxDelay"), 0.2).toDouble();
  psk_reporter_ = settings_->value(QStringLiteral("PSKReporter"), false).toBool();
  calibration_.intercept = settings_->value(QStringLiteral("CalibrationIntercept"), 0.0).toDouble();
  calibration_.slope_ppm = settings_->value(QStringLiteral("CalibrationSlopePPM"), 0.0).toDouble();
}

void EngineConfig::save() const
{
  if (!settings_) return;
  SettingsGroup g {settings_, QStringLiteral("Configuration")};

  settings_->setValue(QStringLiteral("MyCall"), my_callsign_);
  settings_->setValue(QStringLiteral("MyGrid"), my_grid_);
  settings_->setValue(QStringLiteral("Rig"), rig_params_.rig_name);
  settings_->setValue(QStringLiteral("CATSerialPort"), rig_params_.serial_port);
  settings_->setValue(QStringLiteral("CATNetworkPort"), rig_params_.network_port);
  settings_->setValue(QStringLiteral("CATUSBPort"), rig_params_.usb_port);
  settings_->setValue(QStringLiteral("CATSerialRate"), rig_params_.baud);
  settings_->setValue(QStringLiteral("CATDataBits"), QVariant::fromValue(rig_params_.data_bits));
  settings_->setValue(QStringLiteral("CATStopBits"), QVariant::fromValue(rig_params_.stop_bits));
  settings_->setValue(QStringLiteral("CATHandshake"), QVariant::fromValue(rig_params_.handshake));
  settings_->setValue(QStringLiteral("CATForceDTR"), rig_params_.force_dtr);
  settings_->setValue(QStringLiteral("DTR"), rig_params_.dtr_high);
  settings_->setValue(QStringLiteral("CATForceRTS"), rig_params_.force_rts);
  settings_->setValue(QStringLiteral("RTS"), rig_params_.rts_high);
  settings_->setValue(QStringLiteral("PTTMethod"), QVariant::fromValue(rig_params_.ptt_type));
  settings_->setValue(QStringLiteral("PTTport"), rig_params_.ptt_port);
  settings_->setValue(QStringLiteral("TXAudioSource"), QVariant::fromValue(rig_params_.audio_source));
  settings_->setValue(QStringLiteral("SplitMode"), QVariant::fromValue(rig_params_.split_mode));
  settings_->setValue(QStringLiteral("Polling"), rig_params_.poll_interval);
  settings_->setValue(QStringLiteral("SoundInName"), sound_in_name_);
  settings_->setValue(QStringLiteral("SoundOutName"), sound_out_name_);
  settings_->setValue(QStringLiteral("AudioInputChannel"), channel_to_string(audio_in_channel_));
  settings_->setValue(QStringLiteral("AudioOutputChannel"), channel_to_string(audio_out_channel_));
  settings_->setValue(QStringLiteral("RxBandwidth"), rx_bandwidth_);
  settings_->setValue(QStringLiteral("TxDelay"), tx_delay_);
  settings_->setValue(QStringLiteral("PSKReporter"), psk_reporter_);
  settings_->setValue(QStringLiteral("CalibrationIntercept"), calibration_.intercept);
  settings_->setValue(QStringLiteral("CalibrationSlopePPM"), calibration_.slope_ppm);
  settings_->sync();
}

void EngineConfig::set_my_callsign(QString const& call)
{
  auto norm = call.trimmed().toUpper();
  if (norm != my_callsign_) { my_callsign_ = norm; Q_EMIT config_changed(); }
}

void EngineConfig::set_my_grid(QString const& grid)
{
  auto norm = grid.trimmed();
  if (norm != my_grid_) { my_grid_ = norm; Q_EMIT config_changed(); }
}

void EngineConfig::set_rig_params(TransceiverFactory::ParameterPack const& params)
{
  if (params != rig_params_) {
    rig_params_ = params;
    Q_EMIT rig_params_changed(rig_params_, data_mode_);
    Q_EMIT config_changed();
  }
}

void EngineConfig::set_data_mode(DataMode mode)
{
  if (mode != data_mode_) {
    data_mode_ = mode;
    Q_EMIT rig_params_changed(rig_params_, data_mode_);
    Q_EMIT config_changed();
  }
}

void EngineConfig::set_audio_input_name(QString const& name)
{
  if (name != sound_in_name_) {
    sound_in_name_ = name;
    Q_EMIT audio_input_changed(sound_in_name_, audio_in_channel_);
    Q_EMIT config_changed();
  }
}

void EngineConfig::set_audio_input_channel(AudioDevice::Channel ch)
{
  if (ch != audio_in_channel_) {
    audio_in_channel_ = ch;
    Q_EMIT audio_input_changed(sound_in_name_, audio_in_channel_);
    Q_EMIT config_changed();
  }
}

void EngineConfig::set_audio_output_name(QString const& name)
{
  if (name != sound_out_name_) {
    sound_out_name_ = name;
    Q_EMIT audio_output_changed(sound_out_name_, audio_out_channel_);
    Q_EMIT config_changed();
  }
}

void EngineConfig::set_audio_output_channel(AudioDevice::Channel ch)
{
  if (ch != audio_out_channel_) {
    audio_out_channel_ = ch;
    Q_EMIT audio_output_changed(sound_out_name_, audio_out_channel_);
    Q_EMIT config_changed();
  }
}

void EngineConfig::set_rx_bandwidth(qint32 hz)
{
  if (hz != rx_bandwidth_) { rx_bandwidth_ = hz; Q_EMIT config_changed(); }
}

void EngineConfig::set_tx_delay(double seconds)
{
  if (seconds != tx_delay_) { tx_delay_ = seconds; Q_EMIT config_changed(); }
}

void EngineConfig::set_spot_to_psk_reporter(bool enable)
{
  if (enable != psk_reporter_) { psk_reporter_ = enable; Q_EMIT config_changed(); }
}

void EngineConfig::set_calibration(CalibrationParams const& cal)
{
  calibration_ = cal;
  Q_EMIT config_changed();
}

Radio::Frequency EngineConfig::apply_calibration(Radio::Frequency f) const
{
  return std::llround(calibration_.intercept + (1.0 + calibration_.slope_ppm / 1.0e6) * static_cast<double>(f));
}

Radio::Frequency EngineConfig::remove_calibration(Radio::Frequency f) const
{
  return std::llround((static_cast<double>(f) - calibration_.intercept) / (1.0 + calibration_.slope_ppm / 1.0e6));
}

namespace {
QStringList enumerate_alsa_pcm(bool capture)
{
  QStringList out;
  void ** hints = nullptr;
  if (snd_device_name_hint(-1, "pcm", &hints) != 0 || !hints) {
    out << QStringLiteral("default");
    return out;
  }
  char const * reject = capture ? "Output" : "Input";
  for (void ** p = hints; *p != nullptr; ++p) {
    char * name = snd_device_name_get_hint(*p, "NAME");
    char * ioid = snd_device_name_get_hint(*p, "IOID");
    if (name && std::strcmp(name, "null") != 0) {
      if (!ioid || std::strcmp(ioid, reject) != 0) {
        QString qname = QString::fromLocal8Bit(name);
        if (!out.contains(qname)) out << qname;
      }
    }
    if (name) std::free(name);
    if (ioid) std::free(ioid);
  }
  snd_device_name_free_hint(hints);
  if (out.isEmpty()) out << QStringLiteral("default");
  return out;
}
} // namespace

QString EngineConfig::resolve_audio_input() const
{
  return sound_in_name_.trimmed().isEmpty() ? QStringLiteral("default") : sound_in_name_.trimmed();
}

QString EngineConfig::resolve_audio_output() const
{
  return sound_out_name_.trimmed().isEmpty() ? QStringLiteral("default") : sound_out_name_.trimmed();
}

QStringList EngineConfig::available_audio_inputs()
{
  return enumerate_alsa_pcm(true);
}

QStringList EngineConfig::available_audio_outputs()
{
  return enumerate_alsa_pcm(false);
}

QString EngineConfig::channel_to_string(AudioDevice::Channel ch)
{
  switch (ch) {
  case AudioDevice::Left: return QStringLiteral("Left");
  case AudioDevice::Right: return QStringLiteral("Right");
  case AudioDevice::Both: return QStringLiteral("Both");
  default: return QStringLiteral("Mono");
  }
}

AudioDevice::Channel EngineConfig::string_to_channel(QString const& s)
{
  if (s.compare(QLatin1String("Left"), Qt::CaseInsensitive) == 0) return AudioDevice::Left;
  if (s.compare(QLatin1String("Right"), Qt::CaseInsensitive) == 0) return AudioDevice::Right;
  if (s.compare(QLatin1String("Both"), Qt::CaseInsensitive) == 0) return AudioDevice::Both;
  return AudioDevice::Mono;
}

QJsonObject EngineConfig::to_json() const
{
  return QJsonObject {
    {QStringLiteral("my_callsign"), my_callsign_},
    {QStringLiteral("my_grid"), my_grid_},
    {QStringLiteral("rig_name"), rig_params_.rig_name},
    {QStringLiteral("serial_port"), rig_params_.serial_port},
    {QStringLiteral("baud"), rig_params_.baud},
    {QStringLiteral("ptt_method"), ptt_method_to_string(rig_params_.ptt_type)},
    {QStringLiteral("split_mode"), split_mode_to_string(rig_params_.split_mode)},
    {QStringLiteral("poll_interval"), rig_params_.poll_interval},
    {QStringLiteral("sound_in"), sound_in_name_},
    {QStringLiteral("sound_out"), sound_out_name_},
    {QStringLiteral("audio_in_channel"), channel_to_string(audio_in_channel_)},
    {QStringLiteral("audio_out_channel"), channel_to_string(audio_out_channel_)},
    {QStringLiteral("rx_bandwidth"), rx_bandwidth_},
    {QStringLiteral("tx_delay"), tx_delay_},
    {QStringLiteral("psk_reporter"), psk_reporter_}
  };
}

bool EngineConfig::apply_json(QJsonObject const& patch, QString * error)
{
  Q_UNUSED(error);
  auto rig = rig_params_;
  bool rig_dirty = false;

  if (patch.contains(QStringLiteral("my_callsign"))) set_my_callsign(patch.value(QStringLiteral("my_callsign")).toString());
  if (patch.contains(QStringLiteral("my_grid"))) set_my_grid(patch.value(QStringLiteral("my_grid")).toString());
  if (patch.contains(QStringLiteral("rig_name"))) { rig.rig_name = patch.value(QStringLiteral("rig_name")).toString(); rig_dirty = true; }
  if (patch.contains(QStringLiteral("serial_port"))) { rig.serial_port = patch.value(QStringLiteral("serial_port")).toString(); rig_dirty = true; }
  if (patch.contains(QStringLiteral("baud"))) { rig.baud = patch.value(QStringLiteral("baud")).toInt(rig.baud); rig_dirty = true; }
  if (patch.contains(QStringLiteral("ptt_method"))) { rig.ptt_type = string_to_ptt_method(patch.value(QStringLiteral("ptt_method")).toString()); rig_dirty = true; }
  if (patch.contains(QStringLiteral("split_mode"))) { rig.split_mode = string_to_split_mode(patch.value(QStringLiteral("split_mode")).toString()); rig_dirty = true; }
  if (patch.contains(QStringLiteral("poll_interval"))) { rig.poll_interval = patch.value(QStringLiteral("poll_interval")).toInt(rig.poll_interval); rig_dirty = true; }
  if (rig_dirty) set_rig_params(rig);

  if (patch.contains(QStringLiteral("sound_in"))) set_audio_input_name(patch.value(QStringLiteral("sound_in")).toString());
  if (patch.contains(QStringLiteral("sound_out"))) set_audio_output_name(patch.value(QStringLiteral("sound_out")).toString());
  if (patch.contains(QStringLiteral("audio_in_channel"))) set_audio_input_channel(string_to_channel(patch.value(QStringLiteral("audio_in_channel")).toString()));
  if (patch.contains(QStringLiteral("audio_out_channel"))) set_audio_output_channel(string_to_channel(patch.value(QStringLiteral("audio_out_channel")).toString()));
  if (patch.contains(QStringLiteral("rx_bandwidth"))) set_rx_bandwidth(patch.value(QStringLiteral("rx_bandwidth")).toInt(rx_bandwidth_));
  if (patch.contains(QStringLiteral("tx_delay"))) set_tx_delay(patch.value(QStringLiteral("tx_delay")).toDouble(tx_delay_));
  if (patch.contains(QStringLiteral("psk_reporter"))) set_spot_to_psk_reporter(patch.value(QStringLiteral("psk_reporter")).toBool(psk_reporter_));
  return true;
}

} // namespace forkedjtx
