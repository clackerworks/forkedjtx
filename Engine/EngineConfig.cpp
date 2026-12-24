#include "EngineConfig.hpp"

#include <alsa/asoundlib.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>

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

std::string sanitize_field(std::string s)
{
  for (char & c : s) {
    if (c == '\t' || c == '\r' || c == '\n') c = ' ';
  }
  return s;
}

bool parse_bool_str(std::string const& raw)
{
  auto s = IniFile::to_lower(IniFile::trim(raw));
  return s == "1" || s == "true" || s == "yes" || s == "on";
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
  rig_params_.baud = ini_.get_int(kSec, "CATSerialRate", FORKEDJTX_DEFAULT_BAUD);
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
  rig_params_.poll_interval = ini_.get_int(kSec, "Polling", FORKEDJTX_DEFAULT_POLL);
  data_mode_ = parse_data_mode(ini_.get_string(kSec, "DataMode"));

  sound_in_name_ = ini_.get_string(kSec, "SoundInName", FORKEDJTX_DEFAULT_IN_DEV);
  sound_out_name_ = ini_.get_string(kSec, "SoundOutName", FORKEDJTX_DEFAULT_OUT_DEV);
  audio_in_channel_ = audio_channel_from_string(ini_.get_string(kSec, "AudioInputChannel", "Mono"));
  audio_out_channel_ = audio_channel_from_string(ini_.get_string(kSec, "AudioOutputChannel", "Mono"));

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
  ini_.set_string(kSec, "AudioInputChannel", audio_channel_to_string(audio_in_channel_));
  ini_.set_string(kSec, "AudioOutputChannel", audio_channel_to_string(audio_out_channel_));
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

void EngineConfig::set_audio_input_channel(AudioChannel ch)
{
  if (ch != audio_in_channel_) { audio_in_channel_ = ch; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_audio_output_name(std::string const& name)
{
  if (name != sound_out_name_) { sound_out_name_ = name; if (on_config_changed_) on_config_changed_(); }
}

void EngineConfig::set_audio_output_channel(AudioChannel ch)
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

std::string EngineConfig::to_kv_line(char sep) const
{
  std::ostringstream oss;
  oss << "my_callsign=" << sanitize_field(my_callsign_)
      << sep << "my_grid=" << sanitize_field(my_grid_)
      << sep << "rig_name=" << sanitize_field(rig_params_.rig_name)
      << sep << "serial_port=" << sanitize_field(rig_params_.serial_port)
      << sep << "baud=" << rig_params_.baud
      << sep << "ptt_method=" << ptt_method_to_string(rig_params_.ptt_type)
      << sep << "split_mode=" << split_mode_to_string(rig_params_.split_mode)
      << sep << "poll_interval=" << rig_params_.poll_interval
      << sep << "sound_in=" << sanitize_field(sound_in_name_)
      << sep << "sound_out=" << sanitize_field(sound_out_name_)
      << sep << "audio_in_channel=" << audio_channel_to_string(audio_in_channel_)
      << sep << "audio_out_channel=" << audio_channel_to_string(audio_out_channel_)
      << sep << "rx_bandwidth=" << rx_bandwidth_
      << sep << "tx_delay=" << tx_delay_
      << sep << "psk_reporter=" << (psk_reporter_ ? 1 : 0);
  return oss.str();
}

bool EngineConfig::set_key_value(std::string const& key, std::string const& val)
{
  auto rig = rig_params_;
  if (key == "my_callsign")       { set_my_callsign(val); return true; }
  if (key == "my_grid")           { set_my_grid(val); return true; }
  if (key == "rig_name")          { rig.rig_name = val; set_rig_params(rig); return true; }
  if (key == "serial_port")       { rig.serial_port = val; set_rig_params(rig); return true; }
  if (key == "network_port")      { rig.network_port = val; set_rig_params(rig); return true; }
  if (key == "baud")              { rig.baud = std::atoi(val.c_str()); set_rig_params(rig); return true; }
  if (key == "ptt_method")        { rig.ptt_type = parse_ptt_method(val); set_rig_params(rig); return true; }
  if (key == "split_mode")        { rig.split_mode = parse_split_mode(val); set_rig_params(rig); return true; }
  if (key == "poll_interval")     { rig.poll_interval = std::atoi(val.c_str()); set_rig_params(rig); return true; }
  if (key == "sound_in")          { set_audio_input_name(val); return true; }
  if (key == "sound_out")         { set_audio_output_name(val); return true; }
  if (key == "audio_in_channel")  { set_audio_input_channel(audio_channel_from_string(val)); return true; }
  if (key == "audio_out_channel") { set_audio_output_channel(audio_channel_from_string(val)); return true; }
  if (key == "rx_bandwidth")      { set_rx_bandwidth(std::atoi(val.c_str())); return true; }
  if (key == "tx_delay")          { set_tx_delay(std::atof(val.c_str())); return true; }
  if (key == "psk_reporter")      { set_spot_to_psk_reporter(parse_bool_str(val)); return true; }
  return false;
}

} // namespace forkedjtx
