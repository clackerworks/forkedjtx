#ifndef RIG_CONTROLLER_HPP_
#define RIG_CONTROLLER_HPP_

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "Engine/EngineConfig.hpp"

namespace forkedjtx {

// Pure C++17 + POSIX rig controller (zero Qt, zero libhamlib).
// Built-in backends:
//   - Native Kenwood/TS-480 serial CAT (QRP Labs QDX/QMX/QCX, Kenwood, Elecraft, uSDX)
//   - Native rigctld TCP client (localhost:4532) for any other Hamlib-supported rig
//   - Direct serial DTR/RTS PTT via ioctl(TIOCMSET) and None/VOX mode
class RigController final
{
public:
  explicit RigController(EngineConfig const * config);
  ~RigController();

  RigController(RigController const&) = delete;
  RigController& operator=(RigController const&) = delete;

  void set_update_callback(std::function<void(RigState const&)> cb)
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    on_update_ = std::move(cb);
  }

  void set_failure_callback(std::function<void(std::string const&)> cb)
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    on_failure_ = std::move(cb);
  }

  bool is_online() const
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    return rig_active_ && cached_state_.online;
  }

  RigState cached_state() const
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    return cached_state_;
  }

  bool open(bool force = false);
  void close();

  void set_frequency(Frequency f);
  void set_tx_frequency(Frequency f);
  void set_mode(RigMode m);
  void set_ptt(bool on);

private:
  struct Command
  {
    enum class Kind { SetFreq, SetMode, SetPtt };
    Kind kind;
    Frequency freq {0};
    RigMode mode {RigMode::UNK};
    bool ptt {false};
  };

  void worker_loop(RigParams params, DataMode data_mode);
  void emit_update(RigState const& st);
  void emit_failure(std::string const& reason);

  EngineConfig const * config_;
  mutable std::mutex state_mu_;
  RigParams active_params_;
  RigState cached_state_;
  bool rig_active_ {false};

  std::mutex cb_mu_;
  std::function<void(RigState const&)> on_update_;
  std::function<void(std::string const&)> on_failure_;

  std::mutex cmd_mu_;
  std::condition_variable cmd_cv_;
  std::deque<Command> cmd_queue_;
  std::atomic<bool> stop_flag_ {false};
  std::thread worker_;
};

} // namespace forkedjtx

#endif // RIG_CONTROLLER_HPP_
