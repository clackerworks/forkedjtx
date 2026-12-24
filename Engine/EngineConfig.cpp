#include "EngineConfig.hpp"

#include <alsa/asoundlib.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace forkedjtx {

namespace {

std::string ptt_method_to_string(PTTMethod m)
{
  switch (m) {
  case PTTMethod::CAT: return "CAT";
  case PTTMethod::DTR: return "DTR";
  case PTTMethod::RTS: return "RTS";
  default: return "VOX";
  }
}

PTTMethod parse_ptt_method(std::string const& raw)
{
  std::string s = IniFile::to_lower(IniFile::decode_qvariant_ascii(raw));
  if (s.find("cat") != std::string::npos) return PTTMethod::CAT;
  if (s.find("dtr") != std::string::npos) return PTTMethod::DTR;
  if (s.find("rts") != std::string::npos) return PTTMethod::RTS;
  return PTTMethod::VOX;
}

std::string split_mode_to_string(SplitMode m)
{
  switch (m) {
  case SplitMode::Rig: return "Rig";
  case SplitMode::FakeIt: return "FakeIt";
  default: return "None";
  }
}

SplitMode parse_split_mode(std::string const& raw)
{
  std::string s = IniFile::to_lower(IniFile::decode_qvariant_ascii(raw));
  if (s.find("rig") != std::string::npos) return SplitMode::Rig;
  if (s.find("fakeit") != std::string::npos || s.find("emulate") != std::string::npos) {
    return SplitMode::FakeIt;
  }
  return SplitMode::None;
}

DataBits parse_data_bits(std::string const& raw)
{
  std::string s = IniFile::to_lower(IniFile::decode_qvariant_ascii(raw));
  if (s.find("seven") != std::string::npos || s == "7") return DataBits::Seven;
  if (s.find("eight") != std::string::npos || s == "8") return DataBits::Eight;
  return DataBits::Default;
}

std::string data_bits_to_string(DataBits b)
{
  switch (b) {
  case DataBits::Seven: return "7";
  case DataBits::Eight: return "8";
  default: return "default";
  }
}

StopBits parse_stop_bits(std::string const& raw)
{
  std::string s = IniFile::to_lower(IniFile::decode_qvariant_ascii(raw));
  if (s.find("one") != std::string::npos || s == "1") return StopBits::One;
  if (s.find("two") != std::string::npos || s == "2") return StopBits::Two;
  return StopBits::Default;
}

std::string stop_bits_to_string(StopBits b)
{
  switch (b) {
  case StopBits::One: return "1";
  case StopBits::Two: return "2";
  default: return "default";
  }
}

Handshake parse_handshake(std::string const& raw)
{
  std::string s = IniFile::to_lower(IniFile::decode_qvariant_ascii(raw));
  if (s.find("xon") != std::string::npos) return Handshake::XonXoff;
  if (s.find("hardware") != std::string::npos || s.find("rtscts") != std::string::npos) {
    return Handshake::Hardware;
  }
  if (s.find("none") != std::string::npos) return Handshake::None;
  return Handshake::Default;
}

std::string handshake_to_string(Handshake h)
{
  switch (h) {
  case Handshake::None: return "None";
  case Handshake::XonXoff: return "XonXoff";
  case Handshake::Hardware: return "Hardware";
  default: return "default";
  }
}

TXAudioSource parse_audio_source(std::string const& raw)
{
  std::string s = IniFile::to_lower(IniFile::decode_qvariant_ascii(raw));
  if (s.find("rear") != std::string::npos) return TXAudioSource::Rear;
  return TXAudioSource::Front;
}

DataMode parse_data_mode(std::string const& raw)
{
  std::string s = IniFile::to_lower(IniFile::decode_qvariant_ascii(raw));
  if (s.find("usb") != std::string::npos) return DataMode::USB;
  if (s.find("data") != std::string::npos) return DataMode::Data;
  return DataMode::None;
}

std::vector<std::string> enumerate_alsa_pcm(bool capture)
{
  std::vector<std::string> out;
  void ** hints = nullptr;
  if (snd_device_name_hint(-1, "pcm", &hints) != 0 || !hints) {
    out.push_back("default");
    return out;
  }
  char const * reject = capture ? "Output" : "Input";
  for (void ** p = hints; *p != nullptr; ++p) {
    char * name = snd_device_name_get_hint(*p, "NAME");
    char * ioid = snd_device_name_get_hint(*p, "IOID");
    if (name && std::strcmp(name, "null") != 0) {
      if (!ioid || std::strcmp(ioid, reject) != 0) {
        std::string sname(name);
        if (std::find(out.begin(), out.end(), sname) == out.end()) {
          out.push_back(std::move(sname));
        }
      }
    }
    if (name) std::free(name);
    if (ioid) std::free(ioid);
  }
  snd_device_name_free_hint(hints);
  if (out.empty()) out.push_back("default");
  return out;
}

} // namespace

std::string EngineConfig::default_ini_path()
{
  char const * home = std::getenv("HOME");
  return (home ? std::string(home) : std::string(".")) + "/.config/WSJT-X.ini";
}

EngineConfig::EngineConfig(std::string ini_path)
  : ini_path_(ini_path.empty() ? default_ini_path() : std::move(ini_path))
{
}

void EngineConfig::load()
{
  if (ini_path_.empty()) return;
  ini_.load(ini_path_);

  constexpr char const * kSec = "Configuration";
  my_callsign_ = IniFile::to_upper(IniFile::trim(ini_.get_string(kSec, "MyCall")));
  my_grid_ = IniFile::trim(ini_.get_string(kSec, "MyGrid"));

  rig_params_.rig_name = ini_.get_string(kSec, "Rig", "None");
  rig_params_.serial_port = ini_.get_string(kSec, "CATSerialPort");
  rig_params_.network_port = ini_.get_string(kSec, "CATNetworkPort");
  rig_params_.usb_port = ini_.get_string(kSec, "CATUSBPort");
  rig_params_.baud = ini_.get_int(kSec, "CATSerialRate", 4800);
  rig_params_.data_bits = parse_data_bits(ini_.get_string(kSec, "CATDataBits"));
  rig_params_.stop_bits = parse_stop_bits(ini_.get_string(kSec, "CATStopBits"));
  rig_params_.handshake = parse_handshake(ini_.get_string(kSec, "CATHandshake"));
  rig_params_.force_dtr = ini_.get_bool(kSec, "CATForceDTR", false);
  rig_params_.dtr_high = ini_.get_bool(kSec, "DTR", false);
  rig_params_.force_rts = ini_.get_bool(kSec, "CATForceRTS", false);
  rig_params_.rts_high = ini_.get_bool(kSec, "RTS", false);
  rig_params_.ptt_type = parse_ptt_method(ini_.get_string(kSec, "PTTMethod"));
  rig_params_.ptt_port = ini_.get_string(kSec, "PTTport");
  rig_params_.audio_source = parse_audio_source(ini_.get_string(kSec, "TXAudioSource"));
  rig_params_.split_mode = parse_split_mode(ini_.get_string(kSec, "SplitMode"));
  rig_params_.poll_interval = ini_.get_int(kSec, "Polling", 1);
  data_mode_ = parse_data_mode(ini_.get_string(kSec, "DataMode"));

  sound_in_name_ = ini_.get_string(kSec, "SoundInName", "default");
  sound_out_name_ = ini_.get_string(kSec, "SoundOutName", "default");
  audio_in_channel_ = AudioDevice::fromString(ini_.get_string(kSec, "AudioInputChannel", "Mono"));
  audio_out_channel_ = AudioDevice::fromString(ini_.get_string(kSec, "AudioOutputChannel", "Mono"));

  rx_bandwidth_ = ini_.get_int(kSec, "RxBandwidth", 2500);
  tx_delay_ = ini_.get_double(kSec, "TxDelay", 0.2);
  psk_reporter_ = ini_.get_bool(kSec, "PSKReporter", false);
  calibration_.intercept = ini_.get_double(kSec, "CalibrationIntercept", 0.0);
  calibration_.slope_ppm = ini_.get_double(kSec, "CalibrationSlopePPM", 0.0);
}

void EngineConfig::save() const
{
  if (ini_path_.empty()) return;
  constexpr char const * kSec = "Configuration";
  ini_.set_path(ini_path_);
  ini_.set_string(kSec, "MyCall", my_callsign_);
  ini_.set_string(kSec, "MyGrid", my_grid_);
  ini_.set_string(kSec, "Rig", rig_params_.rig_name);
  ini_.set_string(kSec, "CATSerialPort", rig_params_.serial_port);
  ini_.set_string(kSec, "CATNetworkPort", rig_params_.network_port);
  ini_.set_string(kSec, "CATUSBPort", rig_params_.usb_port);
  ini_.set_int(kSec, "CATSerialRate", rig_params_.baud);
  ini_.set_string(kSec, "CATDataBits", data_bits_to_string(rig_params_.data_bits));
  ini_.set_string(kSec, "CATStopBits", stop_bits_to_string(rig_params_.stop_bits));
  ini_.set_string(kSec, "CATHandshake", handshake_to_string(rig_params_.handshake));
  ini_.set_bool(kSec, "CATForceDTR", rig_params_.force_dtr);
  ini_.set_bool(kSec, "DTR", rig_params_.dtr_high);
  ini_.set_bool(kSec, "CATForceRTS", rig_params_.force_rts);
  ini_.set_bool(kSec, "RTS", rig_params_.rts_high);
  ini_.set_string(kSec, "PTTMethod", ptt_method_to_string(rig_params_.ptt_type));
  ini_.set_string(kSec, "PTTport", rig_params_.ptt_port);
  ini_.set_string(kSec, "TXAudioSource", rig_params_.audio_source == TXAudioSource::Rear ? "Rear" : "Front");
  ini_.set_string(kSec, "SplitMode", split_mode_to_string(rig_params_.split_mode));
  ini_.set_int(kSec, "Polling", rig_params_.poll_interval);
  ini_.set_string(kSec, "SoundInName", sound_in_name_);
  ini_.set_string(kSec, "SoundOutName", sound_out_name_);
  ini_.set_string(kSec, "AudioInputChannel", AudioDevice::toString(audio_in_channel_));
  ini_.set_string(kSec, "AudioOutputChannel", AudioDevice::toString(audio_out_channel_));
  ini_.set_int(kSec, "RxBandwidth", rx_bandwidth_);
  ini_.set_double(kSec, "TxDelay", tx_delay_);
  ini_.set_bool(kSec, "PSKReporter", psk_reporter_);
  ini_.set_double(kSec, "CalibrationIntercept", calibration_.intercept);
  ini_.set_double(kSec, "CalibrationSlopePPM", calibration_.slope_ppm);
  ini_.save(ini_path_);
}

void EngineConfig::set_my_callsign(std::string const& call)
{
  auto norm = IniFile::to_upper(IniFile::trim(call));
  if (norm != my_callsign_) { my_callsign_ = std::move(norm); if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_my_grid(std::string const& grid)
{
  auto norm = IniFile::trim(grid);
  if (norm != my_grid_) { my_grid_ = std::move(norm); if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_rig_params(RigParams const& params)
{
  if (params != rig_params_) { rig_params_ = params; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_data_mode(DataMode mode)
{
  if (mode != data_mode_) { data_mode_ = mode; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_audio_input_name(std::string const& name)
{
  if (name != sound_in_name_) { sound_in_name_ = name; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_audio_input_channel(AudioDevice::Channel ch)
{
  if (ch != audio_in_channel_) { audio_in_channel_ = ch; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_audio_output_name(std::string const& name)
{
  if (name != sound_out_name_) { sound_out_name_ = name; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_audio_output_channel(AudioDevice::Channel ch)
{
  if (ch != audio_out_channel_) { audio_out_channel_ = ch; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_rx_bandwidth(int32_t hz)
{
  if (hz != rx_bandwidth_) { rx_bandwidth_ = hz; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_tx_delay(double seconds)
{
  if (seconds != tx_delay_) { tx_delay_ = seconds; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_spot_to_psk_reporter(bool enable)
{
  if (enable != psk_reporter_) { psk_reporter_ = enable; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_calibration(CalibrationParams const& cal)
{
  calibration_ = cal;
  if (on_config_changed_) on_config_changed_();
}

Frequency EngineConfig::apply_calibration(Frequency f) const
{
  return static_cast<Frequency>(std::llround(
      calibration_.intercept + (1.0 + calibration_.slope_ppm / 1.0e6) * static_cast<double>(f)));
}

Frequency EngineConfig::remove_calibration(Frequency f) const
{
  return static_cast<Frequency>(std::llround(
      (static_cast<double>(f) - calibration_.intercept) / (1.0 + calibration_.slope_ppm / 1.0e6)));
}

std::string EngineConfig::resolve_audio_input() const
{
  auto s = IniFile::trim(sound_in_name_);
  return s.empty() ? std::string("default") : s;
}

std::string EngineConfig::resolve_audio_output() const
{
  auto s = IniFile::trim(sound_out_name_);
  return s.empty() ? std::string("default") : s;
}

std::vector<std::string> EngineConfig::available_audio_inputs()
{
  return enumerate_alsa_pcm(true);
}

std::vector<std::string> EngineConfig::available_audio_outputs()
{
  return enumerate_alsa_pcm(false);
}

JsonValue EngineConfig::to_json() const
{
  JsonValue o = JsonValue::object();
  o.set("my_callsign", my_callsign_);
  o.set("my_grid", my_grid_);
  o.set("rig_name", rig_params_.rig_name);
  o.set("serial_port", rig_params_.serial_port);
  o.set("baud", rig_params_.baud);
  o.set("ptt_method", ptt_method_to_string(rig_params_.ptt_type));
  o.set("split_mode", split_mode_to_string(rig_params_.split_mode));
  o.set("poll_interval", rig_params_.poll_interval);
  o.set("sound_in", sound_in_name_);
  o.set("sound_out", sound_out_name_);
  o.set("audio_in_channel", std::string(AudioDevice::toString(audio_in_channel_)));
  o.set("audio_out_channel", std::string(AudioDevice::toString(audio_out_channel_)));
  o.set("rx_bandwidth", rx_bandwidth_);
  o.set("tx_delay", tx_delay_);
  o.set("psk_reporter", psk_reporter_);
  return o;
}

bool EngineConfig::apply_json(JsonValue const& patch, std::string * /*error*/)
{
  if (!patch.is_object()) return false;
  auto rig = rig_params_;
  bool rig_dirty = false;

  if (patch.contains("my_callsign")) set_my_callsign(patch.value("my_callsign").as_string());
  if (patch.contains("my_grid")) set_my_grid(patch.value("my_grid").as_string());
  if (patch.contains("rig_name")) { rig.rig_name = patch.value("rig_name").as_string(); rig_dirty = true; }
  if (patch.contains("serial_port")) { rig.serial_port = patch.value("serial_port").as_string(); rig_dirty = true; }
  if (patch.contains("baud")) { rig.baud = patch.value("baud").as_int(rig.baud); rig_dirty = true; }
  if (patch.contains("ptt_method")) { rig.ptt_type = parse_ptt_method(patch.value("ptt_method").as_string()); rig_dirty = true; }
  if (patch.contains("split_mode")) { rig.split_mode = parse_split_mode(patch.value("split_mode").as_string()); rig_dirty = true; }
  if (patch.contains("poll_interval")) { rig.poll_interval = patch.value("poll_interval").as_int(rig.poll_interval); rig_dirty = true; }
  if (rig_dirty) set_rig_params(rig);

  if (patch.contains("sound_in")) set_audio_input_name(patch.value("sound_in").as_string());
  if (patch.contains("sound_out")) set_audio_output_name(patch.value("sound_out").as_string());
  if (patch.contains("audio_in_channel")) set_audio_input_channel(AudioDevice::fromString(patch.value("audio_in_channel").as_string()));
  if (patch.contains("audio_out_channel")) set_audio_output_channel(AudioDevice::fromString(patch.value("audio_out_channel").as_string()));
  if (patch.contains("rx_bandwidth")) set_rx_bandwidth(patch.value("rx_bandwidth").as_int(rx_bandwidth_));
  if (patch.contains("tx_delay")) set_tx_delay(patch.value("tx_delay").as_double(tx_delay_));
  if (patch.contains("psk_reporter")) set_spot_to_psk_reporter(patch.value("psk_reporter").as_bool(psk_reporter_));
  return true;
}

} // namespace forkedjtx
