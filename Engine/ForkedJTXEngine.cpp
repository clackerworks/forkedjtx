#include "ForkedJTXEngine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <fftw3.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern dec_data_t dec_data;

namespace forkedjtx {

namespace {

int64_t now_utc_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

struct tm utc_tm_from_ms(int64_t ms)
{
  std::time_t secs = static_cast<std::time_t>(ms / 1000LL);
  struct tm out {};
  gmtime_r(&secs, &out);
  return out;
}

std::string executable_dir()
{
  char buf[4096];
  ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return ".";
  buf[n] = '\0';
  return std::filesystem::path(buf).parent_path().string();
}

bool is_executable_file(std::string const& path)
{
  if (path.empty()) return false;
  struct stat st {};
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (::access(path.c_str(), X_OK) == 0);
}

std::vector<std::string> split_ws(std::string const& s)
{
  std::vector<std::string> out;
  std::istringstream iss(s);
  std::string tok;
  while (iss >> tok) out.push_back(tok);
  return out;
}

void write_le16(char * p, uint16_t v)
{
  p[0] = static_cast<char>(v & 0xFFu);
  p[1] = static_cast<char>((v >> 8) & 0xFFu);
}

void write_le32(char * p, uint32_t v)
{
  p[0] = static_cast<char>(v & 0xFFu);
  p[1] = static_cast<char>((v >> 8) & 0xFFu);
  p[2] = static_cast<char>((v >> 16) & 0xFFu);
  p[3] = static_cast<char>((v >> 24) & 0xFFu);
}

bool parse_jt9_decode_line(std::string const& line, DecodedMessage & msg)
{
  // Format: "HHMMSS SNR DT FREQ MODE MESSAGE..."
  // e.g.:   "164415 -13  0.1  598 ~  CQ N6BCC CM97"
  std::istringstream iss(line);
  std::string utc, snr_s, dt_s, freq_s, mode_ch;
  if (!(iss >> utc >> snr_s >> dt_s >> freq_s >> mode_ch)) return false;

  char * e1 = nullptr;
  char * e2 = nullptr;
  char * e3 = nullptr;
  long snr = std::strtol(snr_s.c_str(), &e1, 10);
  double dt = std::strtod(dt_s.c_str(), &e2);
  long freq = std::strtol(freq_s.c_str(), &e3, 10);
  if (!e1 || *e1 != '\0' || !e2 || *e2 != '\0' || !e3 || *e3 != '\0') return false;

  std::string rest;
  std::getline(iss, rest);
  rest = IniFile::trim(rest);

  msg.raw = line;
  msg.utc = utc;
  msg.snr = static_cast<int>(snr);
  msg.dt = std::round(dt * 10.0) / 10.0;
  msg.freq_hz = static_cast<int>(freq);
  msg.message = rest;
  msg.is_cq = (rest.rfind("CQ ", 0) == 0 || rest.rfind("CQDX ", 0) == 0 ||
               rest.rfind("DE ", 0) == 0 || rest.rfind("QRZ ", 0) == 0);
  return true;
}

} // namespace

static std::string clean_tsv(std::string s)
{
  for (char & c : s) {
    if (c == '\t' || c == '\r' || c == '\n') c = ' ';
  }
  return s;
}

std::string DecodedMessage::to_tsv() const
{
  char num[64];
  std::snprintf(num, sizeof(num), "%.1f", dt);
  std::ostringstream oss;
  oss << clean_tsv(mode) << '\t'
      << clean_tsv(utc) << '\t'
      << snr << '\t'
      << num << '\t'
      << freq_hz << '\t'
      << dial_freq_hz << '\t'
      << (is_cq ? 1 : 0) << '\t'
      << clean_tsv(message) << '\t'
      << clean_tsv(raw);
  if (mode == "WSPR") {
    char rf[32];
    std::snprintf(rf, sizeof(rf), "%.6f", rf_freq_mhz);
    oss << '\t' << rf
        << '\t' << drift
        << '\t' << clean_tsv(callsign)
        << '\t' << clean_tsv(grid)
        << '\t' << power_dbm;
  }
  return oss.str();
}

ForkedJTXEngine::ForkedJTXEngine(EngineConfig * config)
  : config_(config)
  , rig_(config)
  , detector_(12000u, 15.0, 4u)
  , tone_gen_(48000u)
{
  pid_t mypid = ::getpid();
  shm_key_ = "forkedjtx_" + std::to_string(mypid);
  temp_dir_ = "/tmp/forkedjtx_" + std::to_string(mypid);
  std::error_code ec;
  std::filesystem::create_directories(temp_dir_, ec);

  char const * xdg = std::getenv("XDG_DATA_HOME");
  char const * home = std::getenv("HOME");
  if (xdg && *xdg) {
    data_dir_ = std::string(xdg) + "/forkedjtx";
  } else {
    data_dir_ = (home ? std::string(home) : std::string(".")) + "/.local/share/forkedjtx";
  }

  init_spectrum_fft();

  detector_.set_frames_written_callback([this](int64_t kin) { on_frames_written(kin); });
  sound_in_.set_error_callback([this](std::string const& e) { emit_error(e); });
  sound_in_.set_status_callback([this](std::string const& s) { emit_status(s); });
  sound_out_.set_error_callback([this](std::string const& e) { emit_error(e); });
  rig_.set_update_callback([this](RigState const& st) { on_rig_update(st); });
  rig_.set_failure_callback([this](std::string const& r) { on_rig_failure(r); });
}

ForkedJTXEngine::~ForkedJTXEngine()
{
  stop();
  destroy_spectrum_fft();
  if (!temp_dir_.empty()) {
    std::error_code ec;
    std::filesystem::remove_all(temp_dir_, ec);
  }
}

void ForkedJTXEngine::emit_status(std::string const& msg)
{
  std::function<void(std::string const&)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_status_;
  }
  if (cb) cb(msg);
}

void ForkedJTXEngine::emit_error(std::string const& err)
{
  std::function<void(std::string const&)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_error_;
  }
  if (cb) cb(err);
}

void ForkedJTXEngine::init_spectrum_fft()
{
  fft_in_ = fftwf_alloc_real(kSpectrumFftSize);
  fft_out_ = reinterpret_cast<float (*)[2]>(fftwf_alloc_complex(kSpectrumFftSize / 2 + 1));
  fft_plan_ = fftwf_plan_dft_r2c_1d(kSpectrumFftSize, fft_in_,
                                    reinterpret_cast<fftwf_complex *>(fft_out_), FFTW_ESTIMATE);
  hann_win_.resize(kSpectrumFftSize);
  constexpr double kTwoPi = 6.28318530717958647692;
  for (int i = 0; i < kSpectrumFftSize; ++i) {
    hann_win_[i] = static_cast<float>(0.5 * (1.0 - std::cos(kTwoPi * i / (kSpectrumFftSize - 1))));
  }
}

void ForkedJTXEngine::destroy_spectrum_fft()
{
  if (fft_plan_) { fftwf_destroy_plan(fft_plan_); fft_plan_ = nullptr; }
  if (fft_in_) { fftwf_free(fft_in_); fft_in_ = nullptr; }
  if (fft_out_) { fftwf_free(fft_out_); fft_out_ = nullptr; }
}

void ForkedJTXEngine::compute_spectrum(int kin)
{
  if (!fft_plan_ || kin < kSpectrumFftSize) return;
  int start = kin - kSpectrumFftSize;
  for (int i = 0; i < kSpectrumFftSize; ++i) {
    fft_in_[i] = static_cast<float>(dec_data.d2[start + i]) * hann_win_[i];
  }
  fftwf_execute(fft_plan_);

  constexpr float kMinDb = 0.0f;
  constexpr float kMaxDb = 100.0f;
  constexpr float kNorm = 2.0f / static_cast<float>(kSpectrumFftSize);
  constexpr float kDfHz = 12000.0f / static_cast<float>(kSpectrumFftSize);

  std::vector<uint8_t> bins(kSpectrumBins, 0);
  for (int b = 0; b < kSpectrumBins; ++b) {
    float re = fft_out_[b][0] * kNorm;
    float im = fft_out_[b][1] * kNorm;
    float pwr = re * re + im * im;
    float db = (pwr > 1.0e-6f) ? (10.0f * std::log10(pwr)) : 0.0f;
    float norm = (db - kMinDb) / (kMaxDb - kMinDb);
    int v = static_cast<int>(std::lround(norm * 255.0f));
    bins[b] = static_cast<uint8_t>(std::clamp(v, 0, 255));
  }

  std::function<void(std::vector<uint8_t> const&, float, float, float)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_spectrum_;
  }
  if (cb) cb(bins, kDfHz, kMinDb, kMaxDb);
}

std::string ForkedJTXEngine::mode_name() const
{
  std::lock_guard<std::mutex> lk(state_mu_);
  return mode_name_;
}

RigState ForkedJTXEngine::last_rig_state() const
{
  std::lock_guard<std::mutex> lk(state_mu_);
  return last_rig_state_;
}

std::vector<std::string> ForkedJTXEngine::cached_audio_inputs() const
{
  std::lock_guard<std::mutex> lk(state_mu_);
  return cached_audio_inputs_;
}

std::vector<std::string> ForkedJTXEngine::cached_audio_outputs() const
{
  std::lock_guard<std::mutex> lk(state_mu_);
  return cached_audio_outputs_;
}

void ForkedJTXEngine::set_mode_name(std::string const& mode)
{
  auto m = IniFile::to_upper(IniFile::trim(mode));
  std::string normalized;
  double period = 15.0;
  if (m == "FT4") {
    normalized = "FT4";
    period = 7.5;
  } else if (m == "WSPR") {
    normalized = "WSPR";
    period = 120.0;
  } else {
    normalized = "FT8";
    period = 15.0;
  }

  {
    std::lock_guard<std::mutex> lk(state_mu_);
    mode_name_ = normalized;
    samples_per_fft_ = 3456;
  }
  tr_period_.store(period);
  {
    std::lock_guard<std::mutex> lk(decode_mu_);
    has_pending_decode_ = false;
  }
  {
    std::lock_guard<std::mutex> lk(wspr_mu_);
    last_wspr_slot_ = -1;
  }
  detector_.setTRPeriod(period);
  detector_.setBlockSize(3456);
  if (running_.load()) {
    detector_.reset();
    char buf[128];
    std::snprintf(buf, sizeof(buf), "Mode changed to %s (period=%.1f s)", normalized.c_str(), period);
    emit_status(buf);
  }
}

void ForkedJTXEngine::set_decode_depth(int depth)
{
  decode_depth_.store(std::clamp(depth, 1, 3));
}

void ForkedJTXEngine::set_rx_tx_freq(int rx_hz, int tx_hz)
{
  rx_freq_hz_.store(rx_hz);
  tx_freq_hz_.store(tx_hz);
}

void ForkedJTXEngine::set_decode_band_limits(int low_hz, int high_hz)
{
  std::lock_guard<std::mutex> lk(state_mu_);
  nfa_ = low_hz;
  nfb_ = high_hz;
}

std::string ForkedJTXEngine::find_jt9_binary() const
{
  if (!jt9_path_.empty() && is_executable_file(jt9_path_)) return jt9_path_;
  std::string dir = executable_dir();
  std::vector<std::string> candidates {
    dir + "/jt9",
    "/usr/local/bin/jt9",
    "/usr/bin/jt9"
  };
  for (auto const& c : candidates) {
    if (is_executable_file(c)) return c;
  }
  return {};
}

std::string ForkedJTXEngine::find_wsprd_binary() const
{
  if (!wsprd_path_.empty() && is_executable_file(wsprd_path_)) return wsprd_path_;
  std::string dir = executable_dir();
  std::vector<std::string> candidates {
    dir + "/wsprd",
    "/usr/local/bin/wsprd",
    "/usr/bin/wsprd"
  };
  for (auto const& c : candidates) {
    if (is_executable_file(c)) return c;
  }
  return {};
}

bool ForkedJTXEngine::spawn_child(ChildProcess & proc, std::string const& exe,
                                  std::vector<std::string> const& args,
                                  bool set_omp_stacksize,
                                  std::function<void(std::string const&)> on_stdout_line,
                                  std::function<void(std::string const&)> on_stderr_line,
                                  std::function<void(int)> on_exit)
{
  stop_child(proc, 500);

  int out_pipe[2] {-1, -1};
  int err_pipe[2] {-1, -1};
  if (::pipe(out_pipe) != 0) return false;
  if (::pipe(err_pipe) != 0) {
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    return false;
  }

  std::vector<char *> argv;
  argv.reserve(args.size() + 2);
  argv.push_back(const_cast<char *>(exe.c_str()));
  for (auto const& a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);

  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    ::close(err_pipe[0]); ::close(err_pipe[1]);
    return false;
  }
  if (pid == 0) {
    // Child process
    ::dup2(out_pipe[1], STDOUT_FILENO);
    ::dup2(err_pipe[1], STDERR_FILENO);
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    ::close(err_pipe[0]); ::close(err_pipe[1]);
    if (set_omp_stacksize) {
      ::setenv("OMP_STACKSIZE", "4M", 1);
    }
    ::execvp(exe.c_str(), argv.data());
    ::_exit(127);
  }

  // Parent process
  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  ::fcntl(out_pipe[0], F_SETFL, O_NONBLOCK);
  ::fcntl(err_pipe[0], F_SETFL, O_NONBLOCK);
  ::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);

  proc.pid.store(pid);
  proc.stdout_fd = out_pipe[0];
  proc.stderr_fd = err_pipe[0];

  proc.reader_thread = std::thread([&proc, pid, on_stdout_line = std::move(on_stdout_line),
                                    on_stderr_line = std::move(on_stderr_line),
                                    on_exit = std::move(on_exit)]() {
    std::string out_buf, err_buf;
    int ofd = proc.stdout_fd;
    int efd = proc.stderr_fd;

    auto drain_lines = [](std::string & buf, std::function<void(std::string const&)> const& cb) {
      size_t pos = 0;
      while ((pos = buf.find('\n')) != std::string::npos) {
        std::string line = buf.substr(0, pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        buf.erase(0, pos + 1);
        if (cb) cb(line);
      }
    };

    char tmp[4096];
    while (ofd >= 0 || efd >= 0) {
      struct pollfd pfds[2];
      nfds_t nfds = 0;
      int out_idx = -1, err_idx = -1;
      if (ofd >= 0) {
        out_idx = static_cast<int>(nfds);
        pfds[nfds++] = {ofd, POLLIN, 0};
      }
      if (efd >= 0) {
        err_idx = static_cast<int>(nfds);
        pfds[nfds++] = {efd, POLLIN, 0};
      }
      int r = ::poll(pfds, nfds, 200);
      if (r < 0) {
        if (errno == EINTR) continue;
        break;
      }
      if (r == 0) continue;

      if (out_idx >= 0 && (pfds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
        ssize_t n = ::read(ofd, tmp, sizeof(tmp));
        if (n > 0) {
          out_buf.append(tmp, static_cast<size_t>(n));
          drain_lines(out_buf, on_stdout_line);
        } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
          ::close(ofd);
          ofd = -1;
        }
      }
      if (err_idx >= 0 && (pfds[err_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
        ssize_t n = ::read(efd, tmp, sizeof(tmp));
        if (n > 0) {
          err_buf.append(tmp, static_cast<size_t>(n));
          drain_lines(err_buf, on_stderr_line);
        } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
          ::close(efd);
          efd = -1;
        }
      }
    }

    if (!out_buf.empty() && on_stdout_line) on_stdout_line(out_buf);
    if (!err_buf.empty() && on_stderr_line) on_stderr_line(err_buf);
    if (ofd >= 0) ::close(ofd);
    if (efd >= 0) ::close(efd);
    proc.stdout_fd = -1;
    proc.stderr_fd = -1;

    int status = 0;
    ::waitpid(pid, &status, 0);
    proc.pid.store(-1);
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (on_exit) on_exit(code);
  });

  return true;
}

void ForkedJTXEngine::stop_child(ChildProcess & proc, int grace_ms)
{
  pid_t pid = proc.pid.load();
  if (pid > 0) {
    int waited = 0;
    while (waited < grace_ms && proc.pid.load() > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      waited += 20;
    }
    pid = proc.pid.load();
    if (pid > 0) {
      ::kill(pid, SIGTERM);
      int term_wait = 0;
      while (term_wait < 1000 && proc.pid.load() > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        term_wait += 20;
      }
      pid = proc.pid.load();
      if (pid > 0) {
        ::kill(pid, SIGKILL);
      }
    }
  }
  if (proc.reader_thread.joinable()) {
    proc.reader_thread.join();
  }
}

bool ForkedJTXEngine::init_shared_memory()
{
  mem_jt9_.set_key(shm_key_);
  if (!mem_jt9_.create(sizeof(dec_data_t))) {
    emit_error("Failed to create POSIX shared memory (" + shm_key_ + "): " + mem_jt9_.last_error());
    return false;
  }
  std::memset(&dec_data, 0, sizeof(dec_data));
  mem_jt9_.lock();
  std::memset(mem_jt9_.data(), 0, mem_jt9_.size());
  mem_jt9_.unlock();
  return true;
}

bool ForkedJTXEngine::start_jt9_process()
{
  std::string jt9_bin = find_jt9_binary();
  if (jt9_bin.empty()) {
    emit_error("Could not locate jt9 decoder binary (pass --jt9 <path>)");
    return false;
  }
  std::error_code ec;
  std::filesystem::create_directories(data_dir_, ec);
  std::string app_dir = std::filesystem::path(jt9_bin).parent_path().string();
  unsigned hw = std::thread::hardware_concurrency();
  int fftw_threads = std::clamp(static_cast<int>(hw) - 1, 1, 3);

  std::vector<std::string> args {
    "-s", shm_key_,
    "-w", "1",
    "-m", std::to_string(fftw_threads),
    "-e", app_dir,
    "-a", data_dir_,
    "-t", temp_dir_
  };

  bool ok = spawn_child(
      proc_jt9_, jt9_bin, args, true,
      [this](std::string const& line) { handle_jt9_line(line); },
      [this](std::string const& err) {
        auto t = IniFile::trim(err);
        if (!t.empty()) emit_status("jt9 stderr: " + t);
      },
      [this](int code) {
        {
          std::lock_guard<std::mutex> lk(decode_mu_);
          decoder_busy_ = false;
        }
        if (running_.load()) {
          emit_error("jt9 exited unexpectedly (code=" + std::to_string(code) + ")");
        }
      });

  if (!ok) {
    emit_error("Failed to spawn jt9 (" + jt9_bin + ")");
    return false;
  }
  emit_status("Started jt9 (" + jt9_bin + ") shm=" + shm_key_);
  return true;
}

void ForkedJTXEngine::stop_jt9_process()
{
  if (proc_jt9_.pid.load() > 0) {
    to_jt9(0, 999, 1);
  }
  stop_child(proc_jt9_, 1500);
  mem_jt9_.detach();
}

void ForkedJTXEngine::stop_wsprd_process()
{
  stop_child(proc_wsprd_, 500);
  std::lock_guard<std::mutex> lk(wspr_mu_);
  wspr_running_ = false;
  if (!wspr_active_wav_.empty()) {
    std::error_code ec;
    std::filesystem::remove(wspr_active_wav_, ec);
    wspr_active_wav_.clear();
  }
}

void ForkedJTXEngine::to_jt9(int32_t n, int32_t istart, int32_t idone)
{
  if (!mem_jt9_.is_attached()) return;
  if (auto * dd = reinterpret_cast<dec_data_t *>(mem_jt9_.data())) {
    mem_jt9_.lock();
    dd->ipc[0] = n;
    if (istart >= 0) dd->ipc[1] = istart;
    if (idone >= 0) dd->ipc[2] = idone;
    mem_jt9_.unlock();
  }
}

bool ForkedJTXEngine::start()
{
  if (running_.load()) return true;
  if (!config_) {
    emit_error("EngineConfig is null");
    return false;
  }

  if (!init_shared_memory()) return false;
  if (!start_jt9_process()) {
    stop_jt9_process();
    return false;
  }

  detector_.setTRPeriod(tr_period_.load());
  detector_.setBlockSize(samples_per_fft_);

  {
    std::lock_guard<std::mutex> lk(state_mu_);
    cached_audio_inputs_ = EngineConfig::available_audio_inputs();
    cached_audio_outputs_ = EngineConfig::available_audio_outputs();
  }

  std::string in_dev = config_->resolve_audio_input();
  std::string out_dev = config_->resolve_audio_output();
  sound_out_.set_format(out_dev, config_->audio_output_channel(), 4096);
  sound_out_.reset_attenuation();
  detector_.reset();

  emit_status("Opening RX audio (ALSA): " + in_dev + " (ch=" +
              audio_channel_to_string(config_->audio_input_channel()) + ")");
  sound_in_.start(in_dev, 48000u, config_->audio_input_channel(),
                  [this](int16_t const * samples, size_t n) {
                    detector_.process_samples(samples, n);
                  });

  if (use_rig_) {
    rig_.open(true);
  }

  {
    std::lock_guard<std::mutex> lk(decode_mu_);
    decoder_busy_ = false;
    has_pending_decode_ = false;
    active_period_utc_ = -1;
    decodes_in_period_ = 0;
    seen_in_period_.clear();
  }
  {
    std::lock_guard<std::mutex> lk(wspr_mu_);
    last_wspr_slot_ = -1;
  }
  last_ihsym_.store(0);
  running_.store(true);

  std::function<void()> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_started_;
  }
  if (cb) cb();
  return true;
}

void ForkedJTXEngine::stop()
{
  if (!running_.exchange(false)) return;
  {
    std::lock_guard<std::mutex> lk(decode_mu_);
    has_pending_decode_ = false;
  }
  stop_tune();
  sound_in_.stop();
  if (use_rig_) {
    rig_.close();
  }
  stop_wsprd_process();
  stop_jt9_process();

  std::function<void()> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_stopped_;
  }
  if (cb) cb();
}

void ForkedJTXEngine::set_dial_frequency(Frequency hz)
{
  dial_freq_hz_.store(hz);
  if (use_rig_) {
    rig_.set_frequency(hz);
  }
}

void ForkedJTXEngine::set_ptt(bool on)
{
  if (use_rig_) {
    rig_.set_ptt(on);
  }
}

void ForkedJTXEngine::start_tune(double audio_hz)
{
  if (!running_.load() || transmitting_.load()) return;
  tone_gen_.set_frequency(audio_hz);
  tone_gen_.set_amplitude(0.95);
  tone_gen_.reset();
  if (use_rig_) {
    rig_.set_ptt(true);
  }
  sound_out_.start([this](int16_t * out, size_t frames) {
    return tone_gen_.generate(out, frames);
  });
  transmitting_.store(true);

  std::function<void(bool)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_tx_state_;
  }
  if (cb) cb(true);
}

void ForkedJTXEngine::stop_tune()
{
  if (!transmitting_.exchange(false)) return;
  sound_out_.stop();
  if (use_rig_) {
    rig_.set_ptt(false);
  }
  std::function<void(bool)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_tx_state_;
  }
  if (cb) cb(false);
}

void ForkedJTXEngine::compute_rx_level(int kin)
{
  int start = std::max(0, kin - samples_per_fft_);
  int count = kin - start;
  if (count <= 0) return;
  double sum_sq = 0.0;
  for (int i = start; i < kin; ++i) {
    double v = static_cast<double>(dec_data.d2[i]);
    sum_sq += v * v;
  }
  double rms = std::sqrt(sum_sq / static_cast<double>(count));
  double db = (rms > 1.0) ? (20.0 * std::log10(rms)) : 0.0;
  last_rx_db_.store(db);

  std::function<void(double)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_rx_level_;
  }
  if (cb) cb(db);
}

void ForkedJTXEngine::on_frames_written(int64_t kin64)
{
  int kin = static_cast<int>(kin64);
  if (kin <= 0 || !running_.load()) return;
  compute_rx_level(kin);
  compute_spectrum(kin);

  int ihsym = kin / samples_per_fft_;
  last_ihsym_.store(ihsym);

  std::string m = mode_name();
  if (m == "FT8") {
    to_jt9(ihsym, -1, -1);
    if (ihsym == 41 || ihsym == 47) {
      trigger_decode(ihsym, kin, false);
    } else if (ihsym == 50) {
      trigger_decode(ihsym, kin, true);
    }
  } else if (m == "FT4") {
    if (ihsym == 21) {
      trigger_decode(ihsym, kin, true);
    }
  } else if (m == "WSPR") {
    constexpr int kWsprSamples = 114 * 12000;
    if (kin >= kWsprSamples) {
      int64_t slot = now_utc_ms() / 120000LL;
      bool fire = false;
      {
        std::lock_guard<std::mutex> lk(wspr_mu_);
        if (slot != last_wspr_slot_) {
          last_wspr_slot_ = slot;
          fire = true;
        }
      }
      if (fire) {
        trigger_wspr_decode(kin);
      }
    }
  }
}

bool ForkedJTXEngine::write_wav_12k(std::string const& path, short int const * samples, int count) const
{
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f.is_open()) return false;

  uint32_t data_bytes = static_cast<uint32_t>(count) * 2u;
  uint32_t riff_size = 36u + data_bytes;
  char hdr[44] {};
  std::memcpy(hdr + 0, "RIFF", 4);
  write_le32(hdr + 4, riff_size);
  std::memcpy(hdr + 8, "WAVE", 4);
  std::memcpy(hdr + 12, "fmt ", 4);
  write_le32(hdr + 16, 16u);      // fmt chunk size
  write_le16(hdr + 20, 1u);       // PCM
  write_le16(hdr + 22, 1u);       // mono
  write_le32(hdr + 24, 12000u);   // sample rate
  write_le32(hdr + 28, 24000u);   // byte rate
  write_le16(hdr + 32, 2u);       // block align
  write_le16(hdr + 34, 16u);      // bits per sample
  std::memcpy(hdr + 36, "data", 4);
  write_le32(hdr + 40, data_bytes);

  f.write(hdr, 44);
  f.write(reinterpret_cast<char const *>(samples), static_cast<std::streamsize>(data_bytes));
  return f.good();
}

void ForkedJTXEngine::trigger_wspr_decode(int kin)
{
  {
    std::lock_guard<std::mutex> lk(wspr_mu_);
    if (wspr_running_) {
      emit_status("WSPR decode skipped: previous wsprd still running");
      return;
    }
  }
  std::string wsprd_bin = find_wsprd_binary();
  if (wsprd_bin.empty()) {
    emit_error("Could not locate wsprd binary (pass --wsprd <path>)");
    return;
  }

  constexpr int kWsprSamples = 114 * 12000;
  int copy_n = std::min(kin, kWsprSamples);

  int64_t now_ms = now_utc_ms();
  int64_t slot_start_ms = (now_ms / 120000LL) * 120000LL;
  struct tm t = utc_tm_from_ms(slot_start_ms);

  char stamp[32];
  std::snprintf(stamp, sizeof(stamp), "%02d%02d%02d_%02d%02d",
                (t.tm_year + 1900) % 100, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
  std::string wav_path = temp_dir_ + "/" + stamp + ".wav";

  if (!write_wav_12k(wav_path, dec_data.d2, copy_n)) {
    emit_error("Failed to write WSPR WAV file: " + wav_path);
    return;
  }

  std::error_code ec;
  std::filesystem::create_directories(data_dir_, ec);

  Frequency dial_hz = dial_freq_hz_.load();
  {
    std::lock_guard<std::mutex> lk(wspr_mu_);
    wspr_running_ = true;
    wspr_active_wav_ = wav_path;
    wspr_decode_dial_hz_ = dial_hz;
    wspr_decodes_in_cycle_ = 0;
  }

  int depth = decode_depth_.load();
  std::vector<std::string> args;
  if (depth == 1) {
    args.push_back("-qB");
  } else if (depth == 2) {
    args.insert(args.end(), {"-C", "500", "-o", "4"});
  } else {
    args.insert(args.end(), {"-C", "500", "-o", "4", "-d"});
  }

  char dial_str[32];
  std::snprintf(dial_str, sizeof(dial_str), "%.6f", static_cast<double>(dial_hz) / 1.0e6);
  args.insert(args.end(), {"-w", "-a", data_dir_, "-f", dial_str, wav_path});

  char status_buf[160];
  std::snprintf(status_buf, sizeof(status_buf),
                "Decode pass: WSPR utc=%02d%02d dial=%s MHz depth=%d rx=%.1f dB",
                t.tm_hour, t.tm_min, dial_str, depth, last_rx_db_.load());
  emit_status(status_buf);

  bool ok = spawn_child(
      proc_wsprd_, wsprd_bin, args, false,
      [this](std::string const& line) { handle_wsprd_line(line); },
      [this](std::string const& err) {
        auto tr = IniFile::trim(err);
        if (!tr.empty()) emit_status("wsprd stderr: " + tr);
      },
      [this](int code) {
        std::string wav;
        {
          std::lock_guard<std::mutex> lk(wspr_mu_);
          wspr_running_ = false;
          wav = wspr_active_wav_;
          wspr_active_wav_.clear();
        }
        if (!wav.empty()) {
          std::error_code rm_ec;
          std::filesystem::remove(wav, rm_ec);
        }
        if (running_.load() && code != 0) {
          emit_error("wsprd exited abnormally (code=" + std::to_string(code) + ")");
        }
      });

  if (!ok) {
    std::lock_guard<std::mutex> lk(wspr_mu_);
    wspr_running_ = false;
    emit_error("Failed to spawn wsprd");
  }
}

void ForkedJTXEngine::handle_wsprd_line(std::string const& raw_line)
{
  std::string line = IniFile::trim(raw_line);
  if (line.empty()) return;
  if (line.find("<DecodeFinished>") != std::string::npos) {
    int count = 0;
    {
      std::lock_guard<std::mutex> lk(wspr_mu_);
      count = wspr_decodes_in_cycle_;
    }
    emit_status("WSPR decode finished (" + std::to_string(count) + " spots)");
    std::function<void(int)> cb;
    {
      std::lock_guard<std::mutex> lk(cb_mu_);
      cb = on_decode_finished_;
    }
    if (cb) cb(count);
    return;
  }

  auto f = split_ws(line);
  if (f.size() < 6) return;

  char * e1 = nullptr; char * e2 = nullptr; char * e3 = nullptr; char * e4 = nullptr;
  long snr = std::strtol(f[1].c_str(), &e1, 10);
  double dt = std::strtod(f[2].c_str(), &e2);
  double rf_mhz = std::strtod(f[3].c_str(), &e3);
  long drift = std::strtol(f[4].c_str(), &e4, 10);
  if (!e1 || *e1 != '\0' || !e2 || *e2 != '\0' || !e3 || *e3 != '\0' || !e4 || *e4 != '\0') return;

  Frequency dial_hz = 0;
  {
    std::lock_guard<std::mutex> lk(wspr_mu_);
    dial_hz = wspr_decode_dial_hz_;
    ++wspr_decodes_in_cycle_;
  }

  DecodedMessage msg;
  msg.mode = "WSPR";
  msg.utc = f[0];
  msg.snr = static_cast<int>(snr);
  msg.dt = std::round(dt * 10.0) / 10.0;
  msg.rf_freq_mhz = rf_mhz;
  msg.drift = static_cast<int>(drift);
  msg.dial_freq_hz = dial_hz;
  msg.freq_hz = (dial_hz > 0)
      ? static_cast<int>(std::lround(rf_mhz * 1.0e6 - static_cast<double>(dial_hz)))
      : 1500;
  msg.callsign = f[5];
  if (f.size() >= 8) {
    msg.grid = f[6];
    msg.power_dbm = std::atoi(f[7].c_str());
  } else if (f.size() == 7) {
    char * ep = nullptr;
    long p = std::strtol(f[6].c_str(), &ep, 10);
    if (ep && *ep == '\0') msg.power_dbm = static_cast<int>(p);
    else msg.grid = f[6];
  }
  std::ostringstream oss;
  for (size_t i = 5; i < f.size(); ++i) {
    if (i > 5) oss << ' ';
    oss << f[i];
  }
  msg.message = oss.str();
  msg.is_cq = false;
  msg.raw = line;

  {
    std::lock_guard<std::mutex> lk(recent_mu_);
    recent_decodes_.push_back(msg);
    if (recent_decodes_.size() > kMaxRecentDecodes) {
      recent_decodes_.erase(recent_decodes_.begin(),
                            recent_decodes_.begin() + (recent_decodes_.size() - kMaxRecentDecodes));
    }
  }

  std::function<void(DecodedMessage const&)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_decode_;
  }
  if (cb) cb(msg);
}

void ForkedJTXEngine::populate_params(ParamsBlock & p, int ihsym, int kin, int & nutc_out)
{
  double trp = tr_period_.load();
  int64_t period_ms = static_cast<int64_t>(trp * 1000.0);
  int64_t now_ms = now_utc_ms();
  int64_t seq_start_ms = (now_ms / period_ms) * period_ms;
  struct tm t = utc_tm_from_ms(seq_start_ms);
  int nutc = (t.tm_hour * 100 + t.tm_min) * 100 + t.tm_sec;
  nutc_out = nutc;

  std::string m;
  int nfa = 200, nfb = 3000;
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    m = mode_name_;
    nfa = nfa_;
    nfb = nfb_;
  }

  std::memset(&p, 0, sizeof(p));
  p.nutc = nutc;
  p.ndiskdat = false;
  p.ntrperiod = static_cast<int>(std::lround(trp));
  p.nQSOProgress = 0;
  p.nfqso = rx_freq_hz_.load();
  p.nftx = tx_freq_hz_.load();
  p.newdat = true;
  p.npts8 = (ihsym * samples_per_fft_) / 8;
  p.nfa = nfa;
  p.nfSplit = 2700;
  p.nfb = nfb;
  p.ntol = 20;
  p.kin = kin;
  p.nzhsym = ihsym;
  p.nsubmode = 0;
  p.nagain = false;
  p.ndepth = decode_depth_.load();
  p.lft8apon = true;
  p.lapcqonly = true;
  p.ljt65apon = false;
  p.napwid = 50;
  p.nmode = (m == "FT4") ? 5 : 8;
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

  auto copy_padded = [](char * dst, size_t dst_len, std::string const& src) {
    std::memset(dst, ' ', dst_len);
    std::memcpy(dst, src.data(), std::min(src.size(), dst_len));
  };

  char dt_str[32];
  std::snprintf(dt_str, sizeof(dt_str), "%02d%02d%02d_%02d%02d%02d",
                (t.tm_year + 1900) % 100, t.tm_mon + 1, t.tm_mday,
                t.tm_hour, t.tm_min, t.tm_sec);
  copy_padded(p.datetime, sizeof(p.datetime), dt_str);
  copy_padded(p.mycall, sizeof(p.mycall), config_ ? config_->my_callsign() : std::string());
  copy_padded(p.mygrid, sizeof(p.mygrid), config_ ? config_->my_grid() : std::string());
  copy_padded(p.hiscall, sizeof(p.hiscall), "");
  copy_padded(p.hisgrid, sizeof(p.hisgrid), "");
}

void ForkedJTXEngine::trigger_decode(int ihsym, int kin, bool queue_if_busy)
{
  if (!mem_jt9_.is_attached()) return;

  ParamsBlock p;
  int nutc = 0;
  populate_params(p, ihsym, kin, nutc);
  double rx_db = last_rx_db_.load();

  std::string status_msg;
  {
    std::lock_guard<std::mutex> lk(decode_mu_);
    if (decoder_busy_) {
      if (queue_if_busy) {
        int copy_n = std::min(kin, NTMAX * RX_SAMPLE_RATE);
        pending_params_ = p;
        pending_kin_ = copy_n;
        pending_rx_db_ = rx_db;
        pending_d2_.resize(static_cast<size_t>(copy_n));
        std::memcpy(pending_d2_.data(), dec_data.d2, static_cast<size_t>(copy_n) * sizeof(short int));
        has_pending_decode_ = true;
      }
      return;
    }
    dispatch_decode_locked(p, dec_data.d2, kin, rx_db);
    char buf[160];
    std::snprintf(buf, sizeof(buf), "Decode pass: %s utc=%06d ihsym=%d kin=%d depth=%d rx=%.1f dB",
                  mode_name().c_str(), p.nutc, p.nzhsym,
                  std::min(kin, static_cast<int>(tr_period_.load() * 12000.0)), p.ndepth, rx_db);
    status_msg = buf;
  }
  if (!status_msg.empty()) emit_status(status_msg);
}

void ForkedJTXEngine::dispatch_decode_locked(ParamsBlock const& p, short int const * samples, int kin, double /*rx_db*/)
{
  if (!mem_jt9_.is_attached()) return;

  if (p.nutc != active_period_utc_) {
    active_period_utc_ = p.nutc;
    seen_in_period_.clear();
    decodes_in_period_ = 0;
  }

  int max_samples = std::min(static_cast<int>(tr_period_.load() * 12000.0), NTMAX * RX_SAMPLE_RATE);
  int copy_n = std::min(kin, max_samples);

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

  decoder_busy_ = true;
  to_jt9(p.nzhsym, 1, -1);
}

void ForkedJTXEngine::handle_jt9_line(std::string const& line)
{
  if (line.find("<DecodeFinished>") != std::string::npos) {
    to_jt9(last_ihsym_.load(), -1, 1);
    int total = 0;
    std::string pending_status;
    {
      std::lock_guard<std::mutex> lk(decode_mu_);
      decoder_busy_ = false;
      total = decodes_in_period_;
      if (has_pending_decode_ && running_.load()) {
        has_pending_decode_ = false;
        dispatch_decode_locked(pending_params_, pending_d2_.data(), pending_kin_, pending_rx_db_);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "Decode pass: %s utc=%06d ihsym=%d kin=%d depth=%d rx=%.1f dB",
                      mode_name().c_str(), pending_params_.nutc, pending_params_.nzhsym,
                      pending_kin_, pending_params_.ndepth, pending_rx_db_);
        pending_status = buf;
      }
    }
    std::function<void(int)> cb;
    {
      std::lock_guard<std::mutex> lk(cb_mu_);
      cb = on_decode_finished_;
    }
    if (cb) cb(total);
    if (!pending_status.empty()) emit_status(pending_status);
    return;
  }

  if (IniFile::trim(line).empty()) return;

  {
    std::lock_guard<std::mutex> lk(decode_mu_);
    if (!seen_in_period_.insert(line).second) return;
    ++decodes_in_period_;
  }

  DecodedMessage msg;
  if (!parse_jt9_decode_line(line, msg)) return;
  msg.mode = mode_name();
  msg.dial_freq_hz = dial_freq_hz_.load();

  {
    std::lock_guard<std::mutex> lk(recent_mu_);
    recent_decodes_.push_back(msg);
    if (recent_decodes_.size() > kMaxRecentDecodes) {
      recent_decodes_.erase(recent_decodes_.begin(),
                            recent_decodes_.begin() + (recent_decodes_.size() - kMaxRecentDecodes));
    }
  }

  std::function<void(DecodedMessage const&)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_decode_;
  }
  if (cb) cb(msg);
}

void ForkedJTXEngine::on_rig_update(RigState const& state)
{
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    last_rig_state_ = state;
  }
  if (state.online && state.frequency > 0) {
    dial_freq_hz_.store(state.frequency);
  }
  std::function<void(RigState const&)> cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = on_rig_state_;
  }
  if (cb) cb(state);
}

void ForkedJTXEngine::on_rig_failure(std::string const& reason)
{
  emit_error("Rig failure: " + reason);
}

EngineStatus ForkedJTXEngine::status() const
{
  RigState rs = last_rig_state();
  size_t recent_cnt = 0;
  {
    std::lock_guard<std::mutex> lk(recent_mu_);
    recent_cnt = recent_decodes_.size();
  }
  EngineStatus st;
  st.running = running_.load();
  st.mode = mode_name();
  st.decode_depth = decode_depth_.load();
  st.tr_period = tr_period_.load();
  st.dial_freq_hz = dial_freq_hz_.load();
  st.rx_freq_hz = rx_freq_hz_.load();
  st.tx_freq_hz = tx_freq_hz_.load();
  st.rx_level_db = std::round(last_rx_db_.load() * 10.0) / 10.0;
  st.transmitting = transmitting_.load();
  st.rig_online = rig_.is_online();
  st.ptt = rs.ptt;
  st.recent_decodes_count = recent_cnt;
  return st;
}

std::vector<DecodedMessage> ForkedJTXEngine::recent_decodes(int limit) const
{
  std::lock_guard<std::mutex> lk(recent_mu_);
  int lim = std::max(0, limit);
  size_t start = (recent_decodes_.size() > static_cast<size_t>(lim))
                   ? (recent_decodes_.size() - static_cast<size_t>(lim))
                   : 0u;
  return std::vector<DecodedMessage>(recent_decodes_.begin() + start, recent_decodes_.end());
}

} // namespace forkedjtx
