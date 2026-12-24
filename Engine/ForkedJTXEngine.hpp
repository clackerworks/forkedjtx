#ifndef FORKEDJTX_ENGINE_HPP_
#define FORKEDJTX_ENGINE_HPP_

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "commons.h"
#include "config.h"
#include "Engine/EngineConfig.hpp"
#include "Engine/PosixShm.hpp"
#include "Engine/RigController.hpp"
#include "Engine/ToneGenerator.hpp"
#include "Audio/soundin.h"
#include "Audio/soundout.h"
#include "Detector/Detector.hpp"

struct fftwf_plan_s;

namespace forkedjtx {

struct DecodedMessage
{
  std::string utc;
  int snr {0};
  double dt {0.0};
  int freq_hz {0};
  std::string mode;
  std::string message;
  Frequency dial_freq_hz {0};
  bool is_cq {false};
  std::string raw;

  // WSPR-specific metadata (populated when mode == "WSPR")
  double rf_freq_mhz {0.0};
  int drift {0};
  std::string callsign;
  std::string grid;
  int power_dbm {-1};

  // Tab-separated plain-text serialization
  std::string to_tsv() const;
};

struct EngineStatus
{
  bool running {false};
  std::string mode;
  int decode_depth {3};
  double tr_period {15.0};
  Frequency dial_freq_hz {0};
  int rx_freq_hz {FORKEDJTX_DEFAULT_RX_HZ};
  int tx_freq_hz {FORKEDJTX_DEFAULT_TX_HZ};
  double rx_level_db {0.0};
  bool transmitting {false};
  bool rig_online {false};
  bool ptt {false};
  size_t recent_decodes_count {0};
};

// Pure C++17 + POSIX headless digital-mode engine (zero Qt, zero Hamlib, zero JSON).
class ForkedJTXEngine final
{
public:
  static constexpr int kSpectrumFftSize = 2048;
  static constexpr int kSpectrumBins = 512;

  explicit ForkedJTXEngine(EngineConfig * config);
  ~ForkedJTXEngine();

  ForkedJTXEngine(ForkedJTXEngine const&) = delete;
  ForkedJTXEngine& operator=(ForkedJTXEngine const&) = delete;

  void set_jt9_path(std::string const& path) { jt9_path_ = path; }
  void set_wsprd_path(std::string const& path) { wsprd_path_ = path; }
  void set_data_dir(std::string const& dir) { data_dir_ = dir; }
  void set_mode_name(std::string const& mode);
  void set_decode_depth(int depth);
  void set_rx_tx_freq(int rx_hz, int tx_hz);
  void set_decode_band_limits(int low_hz, int high_hz);
  void set_use_rig(bool enable) { use_rig_ = enable; }

  std::string mode_name() const;
  int decode_depth() const { return decode_depth_.load(); }
  double tr_period() const { return tr_period_.load(); }
  bool is_running() const { return running_.load(); }
  bool is_transmitting() const { return transmitting_.load(); }
  double last_rx_db() const { return last_rx_db_.load(); }
  EngineConfig * config() { return config_; }
  RigController * rig_controller() { return &rig_; }
  RigState last_rig_state() const;

  std::vector<std::string> cached_audio_inputs() const;
  std::vector<std::string> cached_audio_outputs() const;

  EngineStatus status() const;
  std::vector<DecodedMessage> recent_decodes(int limit = 100) const;

  bool start();
  void stop();

  void set_dial_frequency(Frequency hz);
  void set_ptt(bool on);
  void start_tune(double audio_hz = 1500.0);
  void stop_tune();

  void set_started_callback(std::function<void()> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_started_ = std::move(cb); }
  void set_stopped_callback(std::function<void()> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_stopped_ = std::move(cb); }
  void set_rig_state_callback(std::function<void(RigState const&)> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_rig_state_ = std::move(cb); }
  void set_rx_level_callback(std::function<void(double)> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_rx_level_ = std::move(cb); }
  void set_spectrum_callback(std::function<void(std::vector<uint8_t> const&, float, float, float)> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_spectrum_ = std::move(cb); }
  void set_decode_callback(std::function<void(DecodedMessage const&)> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_decode_ = std::move(cb); }
  void set_decode_finished_callback(std::function<void(int)> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_decode_finished_ = std::move(cb); }
  void set_tx_state_callback(std::function<void(bool)> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_tx_state_ = std::move(cb); }
  void set_status_callback(std::function<void(std::string const&)> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_status_ = std::move(cb); }
  void set_error_callback(std::function<void(std::string const&)> cb) { std::lock_guard<std::mutex> lk(cb_mu_); on_error_ = std::move(cb); }

private:
  using ParamsBlock = decltype(dec_data_t::params);

  struct ChildProcess
  {
    std::atomic<pid_t> pid {-1};
    int stdout_fd {-1};
    int stderr_fd {-1};
    std::thread reader_thread;
  };

  void emit_status(std::string const& msg);
  void emit_error(std::string const& err);

  void init_spectrum_fft();
  void destroy_spectrum_fft();
  void compute_spectrum(int kin);
  void compute_rx_level(int kin);

  std::string find_jt9_binary() const;
  std::string find_wsprd_binary() const;
  bool init_shared_memory();
  bool start_jt9_process();
  void stop_jt9_process();
  void stop_wsprd_process();
  void to_jt9(int32_t n, int32_t istart, int32_t idone);
  void populate_params(ParamsBlock & p, int ihsym, int kin, int & nutc_out);
  void trigger_decode(int ihsym, int kin, bool queue_if_busy);
  void dispatch_decode_locked(ParamsBlock const& p, short int const * samples, int kin, double rx_db);
  void handle_jt9_line(std::string const& line);

  void trigger_wspr_decode(int kin);
  void handle_wsprd_line(std::string const& line);
  bool write_wav_12k(std::string const& path, short int const * samples, int count) const;

  void on_frames_written(int64_t kin);
  void on_rig_update(RigState const& state);
  void on_rig_failure(std::string const& reason);

  static bool spawn_child(ChildProcess & proc, std::string const& exe,
                          std::vector<std::string> const& args,
                          bool set_omp_stacksize,
                          std::function<void(std::string const&)> on_stdout_line,
                          std::function<void(std::string const&)> on_stderr_line,
                          std::function<void(int)> on_exit);
  static void stop_child(ChildProcess & proc, int grace_ms);

  EngineConfig * config_;
  RigController rig_;
  SoundInput sound_in_;
  SoundOutput sound_out_;
  Detector detector_;
  ToneGenerator tone_gen_;

  PosixShm mem_jt9_;
  ChildProcess proc_jt9_;
  ChildProcess proc_wsprd_;
  std::string temp_dir_;
  std::string shm_key_;
  std::string jt9_path_;
  std::string wsprd_path_;
  std::string data_dir_;

  mutable std::mutex state_mu_;
  std::string mode_name_ {FORKEDJTX_DEFAULT_MODE};
  std::atomic<double> tr_period_ {15.0};
  std::atomic<int> decode_depth_ {FORKEDJTX_DEFAULT_DEPTH};
  std::atomic<int> rx_freq_hz_ {FORKEDJTX_DEFAULT_RX_HZ};
  std::atomic<int> tx_freq_hz_ {FORKEDJTX_DEFAULT_TX_HZ};
  int nfa_ {FORKEDJTX_DEFAULT_NFA};
  int nfb_ {FORKEDJTX_DEFAULT_NFB};
  int samples_per_fft_ {3456};
  std::atomic<Frequency> dial_freq_hz_ {0};
  RigState last_rig_state_;
  std::vector<std::string> cached_audio_inputs_;
  std::vector<std::string> cached_audio_outputs_;

  bool use_rig_ {true};
  std::atomic<bool> running_ {false};
  std::atomic<bool> transmitting_ {false};
  std::atomic<double> last_rx_db_ {0.0};
  std::atomic<int> last_ihsym_ {0};

  std::mutex decode_mu_;
  bool decoder_busy_ {false};
  int active_period_utc_ {-1};
  int decodes_in_period_ {0};
  std::unordered_set<std::string> seen_in_period_;
  bool has_pending_decode_ {false};
  ParamsBlock pending_params_ {};
  int pending_kin_ {0};
  double pending_rx_db_ {0.0};
  std::vector<short int> pending_d2_;

  std::mutex wspr_mu_;
  bool wspr_running_ {false};
  int64_t last_wspr_slot_ {-1};
  std::string wspr_active_wav_;
  Frequency wspr_decode_dial_hz_ {0};
  int wspr_decodes_in_cycle_ {0};

  static constexpr size_t kMaxRecentDecodes = 200;
  mutable std::mutex recent_mu_;
  std::vector<DecodedMessage> recent_decodes_;

  float * fft_in_ {nullptr};
  float (*fft_out_)[2] {nullptr};
  fftwf_plan_s * fft_plan_ {nullptr};
  std::vector<float> hann_win_;

  mutable std::mutex cb_mu_;
  std::function<void()> on_started_;
  std::function<void()> on_stopped_;
  std::function<void(RigState const&)> on_rig_state_;
  std::function<void(double)> on_rx_level_;
  std::function<void(std::vector<uint8_t> const&, float, float, float)> on_spectrum_;
  std::function<void(DecodedMessage const&)> on_decode_;
  std::function<void(int)> on_decode_finished_;
  std::function<void(bool)> on_tx_state_;
  std::function<void(std::string const&)> on_status_;
  std::function<void(std::string const&)> on_error_;
};

} // namespace forkedjtx

#endif
