#include "RigController.hpp"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <hamlib/rig.h>

extern "C" {
  vfo_t hamlib_compat_get_tx_vfo(const RIG * rig);
  void hamlib_compat_set_tx_vfo(RIG * rig, vfo_t vfo);
  vfo_t hamlib_compat_get_vfo_list(const RIG * rig);
  ptt_type_t hamlib_compat_get_ptt_type(const RIG * rig);
}

namespace forkedjtx {

namespace {

void ensure_hamlib_loaded()
{
  static std::once_flag flag;
  std::call_once(flag, []() {
    rig_set_debug(RIG_DEBUG_ERR);
    rig_load_all_backends();
  });
}

struct ModelLookupCtx
{
  std::string target_lower;
  rig_model_t found {RIG_MODEL_NONE};
};

int lookup_rig_callback(rig_model_t model, void * data)
{
  auto * ctx = reinterpret_cast<ModelLookupCtx *>(data);
  if (!ctx) return 0;
  char const * mfg = rig_get_caps_cptr(model, RIG_CAPS_MFG_NAME_CPTR);
  char const * name = rig_get_caps_cptr(model, RIG_CAPS_MODEL_NAME_CPTR);
  if (!mfg || !name) return 1;
  std::string full = IniFile::trim(mfg) + " " + IniFile::trim(name);
  if (IniFile::to_lower(full) == ctx->target_lower) {
    ctx->found = model;
    return 0; // stop iteration
  }
  return 1;
}

rig_model_t resolve_rig_model(std::string const& rig_name)
{
  std::string trimmed = IniFile::trim(rig_name);
  std::string lower = IniFile::to_lower(trimmed);
  if (trimmed.empty() || lower == "none" || lower == "dummy") {
    return RIG_MODEL_DUMMY;
  }

  // Allow numeric Hamlib rig model ID directly (e.g. "2052")
  char * endp = nullptr;
  long num = std::strtol(trimmed.c_str(), &endp, 10);
  if (endp && *endp == '\0' && num > 0) {
    return static_cast<rig_model_t>(num);
  }

  ensure_hamlib_loaded();
  ModelLookupCtx ctx{lower, RIG_MODEL_NONE};
  rig_list_foreach_model(lookup_rig_callback, &ctx);
  return ctx.found;
}

rmode_t to_hamlib_mode(RigMode m)
{
  switch (m) {
  case RigMode::CW: return RIG_MODE_CW;
  case RigMode::CW_R: return RIG_MODE_CWR;
  case RigMode::USB: return RIG_MODE_USB;
  case RigMode::LSB: return RIG_MODE_LSB;
  case RigMode::FSK: return RIG_MODE_RTTY;
  case RigMode::FSK_R: return RIG_MODE_RTTYR;
  case RigMode::DIG_U: return RIG_MODE_PKTUSB;
  case RigMode::DIG_L: return RIG_MODE_PKTLSB;
  case RigMode::AM: return RIG_MODE_AM;
  case RigMode::FM: return RIG_MODE_FM;
  case RigMode::DIG_FM: return RIG_MODE_PKTFM;
  default: return RIG_MODE_NONE;
  }
}

RigMode from_hamlib_mode(rmode_t m)
{
  switch (m) {
  case RIG_MODE_CW: return RigMode::CW;
  case RIG_MODE_CWR: return RigMode::CW_R;
  case RIG_MODE_USB: return RigMode::USB;
  case RIG_MODE_LSB: return RigMode::LSB;
  case RIG_MODE_RTTY: return RigMode::FSK;
  case RIG_MODE_RTTYR: return RigMode::FSK_R;
  case RIG_MODE_PKTUSB: return RigMode::DIG_U;
  case RIG_MODE_PKTLSB: return RigMode::DIG_L;
  case RIG_MODE_AM: return RigMode::AM;
  case RIG_MODE_FM: return RigMode::FM;
  case RIG_MODE_PKTFM: return RigMode::DIG_FM;
  default: return RigMode::UNK;
  }
}

vfo_t fallback_vfo(RIG * rig)
{
  vfo_t list = hamlib_compat_get_vfo_list(rig);
  if (list & RIG_VFO_A) return RIG_VFO_A;
  if (list & RIG_VFO_MAIN) return RIG_VFO_MAIN;
  return RIG_VFO_CURR;
}

void set_conf_if_supported(RIG * rig, char const * name, std::string const& val)
{
  if (!rig || !name || val.empty()) return;
  hamlib_token_t tok = rig_token_lookup(rig, name);
  if (tok != RIG_CONF_END) {
    rig_set_conf(rig, tok, val.c_str());
  }
}

} // namespace

RigController::RigController(EngineConfig const * config)
  : config_(config)
{
}

RigController::~RigController()
{
  close();
}

bool RigController::open(bool force)
{
  if (!config_) return false;
  RigParams params = config_->rig_params();
  DataMode dmode = config_->data_mode();
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (!force && rig_active_ && params == active_params_) {
      return true;
    }
  }

  close();
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    active_params_ = params;
    cached_state_ = RigState{};
    rig_active_ = true;
  }
  stop_flag_.store(false);
  worker_ = std::thread(&RigController::worker_loop, this, params, dmode);
  return true;
}

void RigController::close()
{
  stop_flag_.store(true);
  cmd_cv_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
  {
    std::lock_guard<std::mutex> lk(cmd_mu_);
    cmd_queue_.clear();
  }
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    rig_active_ = false;
    cached_state_.online = false;
    cached_state_.ptt = false;
  }
}

void RigController::set_frequency(Frequency f)
{
  Frequency cal_f = config_ ? config_->apply_calibration(f) : f;
  {
    std::lock_guard<std::mutex> lk(cmd_mu_);
    cmd_queue_.push_back(Command{Command::Kind::SetFreq, cal_f, RigMode::UNK, false});
  }
  cmd_cv_.notify_one();
}

void RigController::set_tx_frequency(Frequency /*f*/)
{
  // Reserved for future split TX support
}

void RigController::set_mode(RigMode m)
{
  {
    std::lock_guard<std::mutex> lk(cmd_mu_);
    cmd_queue_.push_back(Command{Command::Kind::SetMode, 0, m, false});
  }
  cmd_cv_.notify_one();
}

void RigController::set_ptt(bool on)
{
  {
    std::lock_guard<std::mutex> lk(cmd_mu_);
    cmd_queue_.push_back(Command{Command::Kind::SetPtt, 0, RigMode::UNK, on});
  }
  cmd_cv_.notify_one();
}

void RigController::emit_update(RigState const& st)
{
  RigState reported = st;
  if (config_ && reported.frequency > 0) {
    reported.frequency = config_->remove_calibration(reported.frequency);
  }
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    cached_state_ = st;
  }
  std::function<void(RigState const&)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_update_;
  }
  if (cb) cb(reported);
}

void RigController::emit_failure(std::string const& reason)
{
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    cached_state_.online = false;
    rig_active_ = false;
  }
  std::function<void(std::string const&)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_failure_;
  }
  if (cb) cb(reason);
}

void RigController::worker_loop(RigParams params, DataMode data_mode)
{
  ensure_hamlib_loaded();
  rig_model_t model = resolve_rig_model(params.rig_name);
  if (model == RIG_MODEL_NONE) {
    emit_failure("Unknown Hamlib rig model: " + params.rig_name);
    return;
  }

  RIG * rig = rig_init(model);
  if (!rig) {
    emit_failure("rig_init failed for model " + std::to_string(model));
    return;
  }

  bool const is_dummy = (model == RIG_MODEL_DUMMY);
  if (!is_dummy) {
    std::string port = !params.serial_port.empty() ? params.serial_port
                     : (!params.network_port.empty() ? params.network_port : params.usb_port);
    if (!port.empty()) set_conf_if_supported(rig, "rig_pathname", port);
    if (!params.serial_port.empty() && params.baud > 0) {
      set_conf_if_supported(rig, "serial_speed", std::to_string(params.baud));
    }
    if (params.data_bits == DataBits::Seven) set_conf_if_supported(rig, "data_bits", "7");
    else if (params.data_bits == DataBits::Eight) set_conf_if_supported(rig, "data_bits", "8");

    if (params.stop_bits == StopBits::One) set_conf_if_supported(rig, "stop_bits", "1");
    else if (params.stop_bits == StopBits::Two) set_conf_if_supported(rig, "stop_bits", "2");

    if (params.handshake == Handshake::None) set_conf_if_supported(rig, "serial_handshake", "None");
    else if (params.handshake == Handshake::XonXoff) set_conf_if_supported(rig, "serial_handshake", "XONXOFF");
    else if (params.handshake == Handshake::Hardware) set_conf_if_supported(rig, "serial_handshake", "Hardware");

    if (params.force_dtr) set_conf_if_supported(rig, "dtr_state", params.dtr_high ? "ON" : "OFF");
    if (params.force_rts) set_conf_if_supported(rig, "rts_state", params.rts_high ? "ON" : "OFF");

    switch (params.ptt_type) {
    case PTTMethod::CAT:
      set_conf_if_supported(rig, "ptt_type", "RIG");
      break;
    case PTTMethod::DTR:
      set_conf_if_supported(rig, "ptt_type", "DTR");
      if (!params.ptt_port.empty()) set_conf_if_supported(rig, "ptt_pathname", params.ptt_port);
      break;
    case PTTMethod::RTS:
      set_conf_if_supported(rig, "ptt_type", "RTS");
      if (!params.ptt_port.empty()) set_conf_if_supported(rig, "ptt_pathname", params.ptt_port);
      break;
    case PTTMethod::VOX:
    default:
      set_conf_if_supported(rig, "ptt_type", "NONE");
      break;
    }
  }

  int rc = rig_open(rig);
  if (rc != RIG_OK) {
    std::string msg = std::string("Hamlib rig_open failed (") + params.rig_name + "): " + rigerror(rc);
    rig_cleanup(rig);
    emit_failure(msg);
    return;
  }

  vfo_t const primary_vfo = fallback_vfo(rig);
  RigState st;
  st.online = true;

  auto poll_rig = [&](RigState & out) -> bool {
    freq_t f = 0.0;
    int r = rig_get_freq(rig, RIG_VFO_CURR, &f);
    if (r == -RIG_EINVAL || r == -RIG_ENAVAIL) {
      r = rig_get_freq(rig, primary_vfo, &f);
    }
    if (r != RIG_OK) {
      return false;
    }
    out.frequency = static_cast<Frequency>(std::llround(f));

    rmode_t m = RIG_MODE_NONE;
    pbwidth_t w = 0;
    r = rig_get_mode(rig, RIG_VFO_CURR, &m, &w);
    if (r == RIG_OK) {
      out.mode = from_hamlib_mode(m);
    }

    if (RIG_PTT_NONE != hamlib_compat_get_ptt_type(rig) &&
        rig_get_function_ptr(model, RIG_FUNCTION_GET_PTT)) {
      ptt_t p = RIG_PTT_OFF;
      r = rig_get_ptt(rig, RIG_VFO_CURR, &p);
      if (r == RIG_OK) {
        out.ptt = (p != RIG_PTT_OFF);
      }
    }
    return true;
  };

  if (poll_rig(st)) {
    emit_update(st);
  }

  int poll_sec = params.poll_interval > 0 ? params.poll_interval : 1;
  auto next_poll = std::chrono::steady_clock::now() + std::chrono::seconds(poll_sec);
  int consecutive_poll_errors = 0;

  while (!stop_flag_.load()) {
    std::deque<Command> batch;
    {
      std::unique_lock<std::mutex> lk(cmd_mu_);
      if (cmd_queue_.empty()) {
        cmd_cv_.wait_until(lk, next_poll, [&]() {
          return stop_flag_.load() || !cmd_queue_.empty();
        });
      }
      if (stop_flag_.load()) break;
      batch.swap(cmd_queue_);
    }

    bool state_touched = false;
    for (auto const& cmd : batch) {
      if (cmd.kind == Command::Kind::SetFreq && cmd.freq > 0) {
        int r = rig_set_freq(rig, RIG_VFO_CURR, static_cast<freq_t>(cmd.freq));
        if (r == -RIG_EINVAL || r == -RIG_ENAVAIL) {
          r = rig_set_freq(rig, primary_vfo, static_cast<freq_t>(cmd.freq));
        }
        if (r == RIG_OK) {
          st.frequency = cmd.freq;
          state_touched = true;
          if (data_mode == DataMode::USB) {
            rig_set_mode(rig, RIG_VFO_CURR, RIG_MODE_USB, RIG_PASSBAND_NOCHANGE);
          } else if (data_mode == DataMode::Data) {
            rig_set_mode(rig, RIG_VFO_CURR, RIG_MODE_PKTUSB, RIG_PASSBAND_NOCHANGE);
          }
        }
      } else if (cmd.kind == Command::Kind::SetMode && cmd.mode != RigMode::UNK) {
        rmode_t hm = to_hamlib_mode(cmd.mode);
        if (hm != RIG_MODE_NONE) {
          int r = rig_set_mode(rig, RIG_VFO_CURR, hm, RIG_PASSBAND_NOCHANGE);
          if (r == -RIG_EINVAL || r == -RIG_ENAVAIL) {
            r = rig_set_mode(rig, primary_vfo, hm, RIG_PASSBAND_NOCHANGE);
          }
          if (r == RIG_OK) {
            st.mode = cmd.mode;
            state_touched = true;
          }
        }
      } else if (cmd.kind == Command::Kind::SetPtt) {
        if (RIG_PTT_NONE != hamlib_compat_get_ptt_type(rig)) {
          ptt_t val = RIG_PTT_OFF;
          if (cmd.ptt) {
            auto caps_ptt = rig_get_caps_int(model, RIG_CAPS_PTT_TYPE);
            val = (params.audio_source == TXAudioSource::Rear && caps_ptt == RIG_PTT_RIG_MICDATA)
                    ? RIG_PTT_ON_DATA
                    : RIG_PTT_ON;
          }
          int r = rig_set_ptt(rig, RIG_VFO_CURR, val);
          if (r == -RIG_EINVAL || r == -RIG_ENAVAIL) {
            r = rig_set_ptt(rig, primary_vfo, val);
          }
          if (r == RIG_OK) {
            st.ptt = cmd.ptt;
            state_touched = true;
          }
        } else {
          st.ptt = cmd.ptt;
          state_touched = true;
        }
      }
    }

    if (state_touched) {
      emit_update(st);
    }

    auto now = std::chrono::steady_clock::now();
    if (now >= next_poll) {
      next_poll = now + std::chrono::seconds(poll_sec);
      RigState polled = st;
      if (poll_rig(polled)) {
        consecutive_poll_errors = 0;
        if (polled != st) {
          st = polled;
          emit_update(st);
        }
      } else {
        ++consecutive_poll_errors;
        if (consecutive_poll_errors >= 5) {
          rig_close(rig);
          rig_cleanup(rig);
          emit_failure("Lost CAT communication with rig after 5 consecutive poll failures");
          return;
        }
      }
    }
  }

  // Ensure PTT is OFF on clean shutdown
  if (st.ptt && RIG_PTT_NONE != hamlib_compat_get_ptt_type(rig)) {
    rig_set_ptt(rig, RIG_VFO_CURR, RIG_PTT_OFF);
  }
  rig_close(rig);
  rig_cleanup(rig);
}

} // namespace forkedjtx
