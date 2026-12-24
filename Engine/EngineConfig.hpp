#ifndef ENGINE_CONFIG_HPP_
#define ENGINE_CONFIG_HPP_

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "config.h"
#include "Audio/AudioChannel.hpp"
#include "Engine/IniFile.hpp"

namespace forkedjtx {

using Frequency = uint64_t;

enum class DataBits { Default = 0, Seven = 7, Eight = 8 };
enum class StopBits { Default = 0, One = 1, Two = 2 };
enum class Handshake { Default = 0, None, XonXoff, Hardware };
enum class PTTMethod { VOX = 0, CAT, DTR, RTS };
enum class TXAudioSource { Front = 0, Rear };
enum class SplitMode { None = 0, Rig, FakeIt };
enum class DataMode { None = 0, USB, Data };
enum class RigMode { UNK = 0, CW, CW_R, USB, LSB, FSK, FSK_R, DIG_U, DIG_L, AM, FM, DIG_FM };

struct RigParams
{
  std::string rig_name {"None"};
  std::string serial_port;
  std::string network_port;
  std::string usb_port;
  int baud {FORKEDJTX_DEFAULT_BAUD};
  DataBits data_bits {DataBits::Default};
  StopBits stop_bits {StopBits::Default};
  Handshake handshake {Handshake::Default};
  bool force_dtr {false};
  bool dtr_high {false};
  bool force_rts {false};
  bool rts_high {false};
  PTTMethod ptt_type {PTTMethod::VOX};
  std::string ptt_port;
  TXAudioSource audio_source {TXAudioSource::Front};
  SplitMode split_mode {SplitMode::None};
  int poll_interval {FORKEDJTX_DEFAULT_POLL};

  bool operator==(RigParams const& o) const
  {
    return rig_name == o.rig_name && serial_port == o.serial_port &&
           network_port == o.network_port && usb_port == o.usb_port &&
           baud == o.baud && data_bits == o.data_bits && stop_bits == o.stop_bits &&
           handshake == o.handshake && force_dtr == o.force_dtr && dtr_high == o.dtr_high &&
           force_rts == o.force_rts && rts_high == o.rts_high && ptt_type == o.ptt_type &&
           ptt_port == o.ptt_port && audio_source == o.audio_source &&
           split_mode == o.split_mode && poll_interval == o.poll_interval;
  }
  bool operator!=(RigParams const& o) const { return !(*this == o); }
};

struct RigState
{
  bool online {false};
  Frequency frequency {0};
  Frequency tx_frequency {0};
  RigMode mode {RigMode::UNK};
  bool split {false};
  bool ptt {false};

  bool operator==(RigState const& o) const
  {
    return online == o.online && frequency == o.frequency &&
           tx_frequency == o.tx_frequency && mode == o.mode &&
           split == o.split && ptt == o.ptt;
  }
  bool operator!=(RigState const& o) const { return !(*this == o); }
};

// Pure C++17 headless configuration store (ALSA + IniFile; zero Qt, zero JSON).
class EngineConfig final
{
public:
  struct CalibrationParams
  {
    double intercept {0.0};
    double slope_ppm {0.0};
  };

  explicit EngineConfig(std::string ini_path = {});
  ~EngineConfig() = default;

  std::string const& ini_path() const { return ini_path_; }
  void set_ini_path(std::string const& path) { ini_path_ = path; }

  void load();
  void save() const;

  std::string const& my_callsign() const { return my_callsign_; }
  void set_my_callsign(std::string const& call);

  std::string const& my_grid() const { return my_grid_; }
  void set_my_grid(std::string const& grid);

  RigParams const& rig_params() const { return rig_params_; }
  void set_rig_params(RigParams const& params);

  DataMode data_mode() const { return data_mode_; }
  void set_data_mode(DataMode mode);

  bool split_mode() const { return rig_params_.split_mode != SplitMode::None; }

  std::string const& audio_input_name() const { return sound_in_name_; }
  void set_audio_input_name(std::string const& name);
  AudioChannel audio_input_channel() const { return audio_in_channel_; }
  void set_audio_input_channel(AudioChannel ch);

  std::string const& audio_output_name() const { return sound_out_name_; }
  void set_audio_output_name(std::string const& name);
  AudioChannel audio_output_channel() const { return audio_out_channel_; }
  void set_audio_output_channel(AudioChannel ch);

  std::string resolve_audio_input() const;
  std::string resolve_audio_output() const;
  static std::vector<std::string> available_audio_inputs();
  static std::vector<std::string> available_audio_outputs();

  int32_t rx_bandwidth() const { return rx_bandwidth_; }
  void set_rx_bandwidth(int32_t hz);

  double tx_delay() const { return tx_delay_; }
  void set_tx_delay(double seconds);

  bool spot_to_psk_reporter() const { return psk_reporter_; }
  void set_spot_to_psk_reporter(bool enable);

  CalibrationParams calibration() const { return calibration_; }
  void set_calibration(CalibrationParams const& cal);

  Frequency apply_calibration(Frequency f) const;
  Frequency remove_calibration(Frequency f) const;

  // Plain-text key/value interface for line-oriented UNIX socket & CLI
  std::string to_kv_line(char sep = '\t') const;
  bool set_key_value(std::string const& key, std::string const& val);

  void set_config_changed_callback(std::function<void()> cb) { on_config_changed_ = std::move(cb); }

  static std::string default_ini_path();

private:
  std::string ini_path_;
  mutable IniFile ini_;

  std::string my_callsign_;
  std::string my_grid_;
  RigParams rig_params_;
  DataMode data_mode_ {DataMode::None};

  std::string sound_in_name_ {FORKEDJTX_DEFAULT_IN_DEV};
  std::string sound_out_name_ {FORKEDJTX_DEFAULT_OUT_DEV};
  AudioChannel audio_in_channel_ {AudioChannel::Mono};
  AudioChannel audio_out_channel_ {AudioChannel::Mono};

  int32_t rx_bandwidth_ {2500};
  double tx_delay_ {0.2};
  bool psk_reporter_ {false};
  CalibrationParams calibration_;

  std::function<void()> on_config_changed_;
};

} // namespace forkedjtx

#endif // ENGINE_CONFIG_HPP_
