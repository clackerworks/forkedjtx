#include "RigController.hpp"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <vector>

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

namespace forkedjtx {

namespace {

class RigBackend
{
public:
  virtual ~RigBackend() = default;
  virtual bool open(std::string & err) = 0;
  virtual void close() = 0;
  virtual bool get_freq(Frequency & hz) = 0;
  virtual bool set_freq(Frequency hz) = 0;
  virtual bool get_mode(RigMode & mode) = 0;
  virtual bool set_mode(RigMode mode) = 0;
  virtual bool get_ptt(bool & on) = 0;
  virtual bool set_ptt(bool on) = 0;
};

// ---------------------------------------------------------------------------
// 1. Dummy / None backend (VOX or no CAT)
// ---------------------------------------------------------------------------
class DummyRigBackend final : public RigBackend
{
public:
  bool open(std::string &) override { return true; }
  void close() override { ptt_ = false; }
  bool get_freq(Frequency & hz) override { hz = freq_; return true; }
  bool set_freq(Frequency hz) override { freq_ = hz; return true; }
  bool get_mode(RigMode & mode) override { mode = mode_; return true; }
  bool set_mode(RigMode mode) override { mode_ = mode; return true; }
  bool get_ptt(bool & on) override { on = ptt_; return true; }
  bool set_ptt(bool on) override { ptt_ = on; return true; }

private:
  Frequency freq_ {0};
  RigMode mode_ {RigMode::USB};
  bool ptt_ {false};
};

// ---------------------------------------------------------------------------
// Serial helpers
// ---------------------------------------------------------------------------
speed_t baud_to_speed(int baud)
{
  switch (baud) {
  case 1200: return B1200;
  case 2400: return B2400;
  case 4800: return B4800;
  case 9600: return B9600;
  case 19200: return B19200;
  case 38400: return B38400;
  case 57600: return B57600;
  case 115200: return B115200;
  default: return B4800;
  }
}

void set_modem_line(int fd, int bit, bool high)
{
  if (fd < 0) return;
  int status = 0;
  if (::ioctl(fd, TIOCMGET, &status) != 0) return;
  if (high) status |= bit;
  else status &= ~bit;
  ::ioctl(fd, TIOCMSET, &status);
}

int open_serial_port(std::string const& dev, RigParams const& params, std::string & err)
{
  int fd = ::open(dev.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    err = "Failed to open serial port '" + dev + "': " + std::strerror(errno);
    return -1;
  }

  struct termios tio {};
  if (::tcgetattr(fd, &tio) != 0) {
    err = "tcgetattr failed on '" + dev + "': " + std::strerror(errno);
    ::close(fd);
    return -1;
  }

  ::cfmakeraw(&tio);
  tio.c_cflag |= (CLOCAL | CREAD);

  tio.c_cflag &= ~CSIZE;
  tio.c_cflag |= (params.data_bits == DataBits::Seven) ? CS7 : CS8;

  if (params.stop_bits == StopBits::Two) tio.c_cflag |= CSTOPB;
  else tio.c_cflag &= ~CSTOPB;

  tio.c_cflag &= ~PARENB;

  if (params.handshake == Handshake::Hardware) tio.c_cflag |= CRTSCTS;
  else tio.c_cflag &= ~CRTSCTS;

  if (params.handshake == Handshake::XonXoff) tio.c_iflag |= (IXON | IXOFF);
  else tio.c_iflag &= ~(IXON | IXOFF | IXANY);

  speed_t spd = baud_to_speed(params.baud > 0 ? params.baud : 4800);
  ::cfsetispeed(&tio, spd);
  ::cfsetospeed(&tio, spd);

  if (::tcsetattr(fd, TCSANOW, &tio) != 0) {
    err = "tcsetattr failed on '" + dev + "': " + std::strerror(errno);
    ::close(fd);
    return -1;
  }

  ::tcflush(fd, TCIOFLUSH);

  if (params.force_dtr) set_modem_line(fd, TIOCM_DTR, params.dtr_high);
  if (params.force_rts) set_modem_line(fd, TIOCM_RTS, params.rts_high);
  return fd;
}

// ---------------------------------------------------------------------------
// 2. Native Kenwood / QRP Labs QDX/QMX/QCX / Elecraft serial CAT backend
// ---------------------------------------------------------------------------
class KenwoodSerialBackend final : public RigBackend
{
public:
  explicit KenwoodSerialBackend(RigParams const& params) : params_(params) {}
  ~KenwoodSerialBackend() override { close(); }

  bool open(std::string & err) override
  {
    if (params_.serial_port.empty()) {
      err = "No CAT serial port configured for " + params_.rig_name;
      return false;
    }

    fd_ = open_serial_port(params_.serial_port, params_, err);
    if (fd_ < 0) return false;

    if ((params_.ptt_type == PTTMethod::DTR || params_.ptt_type == PTTMethod::RTS) &&
        !params_.ptt_port.empty() && params_.ptt_port != params_.serial_port) {
      ptt_fd_ = ::open(params_.ptt_port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
      if (ptt_fd_ < 0) {
        err = "Failed to open PTT port '" + params_.ptt_port + "': " + std::strerror(errno);
        close();
        return false;
      }
      // Ensure PTT line starts de-asserted
      set_modem_line(ptt_fd_, params_.ptt_type == PTTMethod::DTR ? TIOCM_DTR : TIOCM_RTS, false);
    } else if (params_.ptt_type == PTTMethod::DTR || params_.ptt_type == PTTMethod::RTS) {
      set_modem_line(fd_, params_.ptt_type == PTTMethod::DTR ? TIOCM_DTR : TIOCM_RTS, false);
    }

    // Verify rig responds to FA; (retry once after brief settle for CDC-ACM)
    Frequency f = 0;
    if (!get_freq(f)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(80));
      ::tcflush(fd_, TCIOFLUSH);
      if (!get_freq(f)) {
        err = "No Kenwood/QDX CAT response to 'FA;' on " + params_.serial_port +
              " (for non-Kenwood rigs, use rigctld at 127.0.0.1:4532)";
        close();
        return false;
      }
    }
    return true;
  }

  void close() override
  {
    if (ptt_state_) {
      set_ptt(false);
    }
    if (ptt_fd_ >= 0) {
      ::close(ptt_fd_);
      ptt_fd_ = -1;
    }
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  bool get_freq(Frequency & hz) override
  {
    std::string resp;
    if (!query("FA;", resp, 400)) return false;
    auto pos = resp.find("FA");
    if (pos == std::string::npos || pos + 3 >= resp.size()) return false;
    std::string digits;
    for (size_t i = pos + 2; i < resp.size() && resp[i] != ';'; ++i) {
      if (resp[i] >= '0' && resp[i] <= '9') digits.push_back(resp[i]);
    }
    if (digits.empty()) return false;
    hz = std::strtoull(digits.c_str(), nullptr, 10);
    return hz > 0;
  }

  bool set_freq(Frequency hz) override
  {
    char cmd[32];
    std::snprintf(cmd, sizeof(cmd), "FA%011llu;", static_cast<unsigned long long>(hz));
    return write_cmd(cmd);
  }

  bool get_mode(RigMode & mode) override
  {
    std::string resp;
    if (!query("MD;", resp, 300)) return false;
    auto pos = resp.find("MD");
    if (pos == std::string::npos || pos + 2 >= resp.size()) return false;
    switch (resp[pos + 2]) {
    case '1': mode = RigMode::LSB; break;
    case '2': mode = RigMode::USB; break;
    case '3': mode = RigMode::CW; break;
    case '4': mode = RigMode::FM; break;
    case '5': mode = RigMode::AM; break;
    case '6': mode = RigMode::FSK; break;
    case '7': mode = RigMode::CW_R; break;
    case '9': mode = RigMode::FSK_R; break;
    default: mode = RigMode::UNK; break;
    }
    return true;
  }

  bool set_mode(RigMode mode) override
  {
    char code = '2';
    switch (mode) {
    case RigMode::LSB: code = '1'; break;
    case RigMode::USB:
    case RigMode::DIG_U: code = '2'; break;
    case RigMode::CW: code = '3'; break;
    case RigMode::FM:
    case RigMode::DIG_FM: code = '4'; break;
    case RigMode::AM: code = '5'; break;
    case RigMode::FSK:
    case RigMode::DIG_L: code = '6'; break;
    case RigMode::CW_R: code = '7'; break;
    case RigMode::FSK_R: code = '9'; break;
    default: return true;
    }
    char cmd[8] = {'M', 'D', code, ';', '\0'};
    return write_cmd(cmd);
  }

  bool get_ptt(bool & on) override
  {
    if (params_.ptt_type != PTTMethod::CAT) {
      on = ptt_state_;
      return true;
    }
    if (tq_supported_) {
      std::string resp;
      if (query("TQ;", resp, 250)) {
        auto pos = resp.find("TQ");
        if (pos != std::string::npos && pos + 2 < resp.size() &&
            (resp[pos + 2] == '0' || resp[pos + 2] == '1')) {
          on = (resp[pos + 2] == '1');
          ptt_state_ = on;
          return true;
        }
        if (resp.find("?;") != std::string::npos) {
          tq_supported_ = false;
        }
      }
    }
    // Fallback to IF; status word (byte 28 is '0' RX / '1' TX)
    std::string resp;
    if (query("IF;", resp, 300)) {
      auto pos = resp.find("IF");
      if (pos != std::string::npos && pos + 28 < resp.size()) {
        on = (resp[pos + 28] == '1');
        ptt_state_ = on;
        return true;
      }
    }
    on = ptt_state_;
    return true;
  }

  bool set_ptt(bool on) override
  {
    if (params_.ptt_type == PTTMethod::CAT) {
      bool ok = write_cmd(on ? "TX;" : "RX;");
      if (ok) ptt_state_ = on;
      return ok;
    }
    if (params_.ptt_type == PTTMethod::DTR || params_.ptt_type == PTTMethod::RTS) {
      int target_fd = (ptt_fd_ >= 0) ? ptt_fd_ : fd_;
      int bit = (params_.ptt_type == PTTMethod::DTR) ? TIOCM_DTR : TIOCM_RTS;
      set_modem_line(target_fd, bit, on);
      ptt_state_ = on;
      return true;
    }
    ptt_state_ = on;
    return true;
  }

private:
  bool write_cmd(char const * cmd)
  {
    if (fd_ < 0) return false;
    size_t len = std::strlen(cmd);
    size_t off = 0;
    while (off < len) {
      ssize_t n = ::write(fd_, cmd + off, len - off);
      if (n > 0) {
        off += static_cast<size_t>(n);
      } else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        struct pollfd pfd {fd_, POLLOUT, 0};
        if (::poll(&pfd, 1, 200) <= 0) return false;
      } else {
        return false;
      }
    }
    return true;
  }

  bool query(char const * cmd, std::string & out, int timeout_ms)
  {
    if (fd_ < 0) return false;
    ::tcflush(fd_, TCIFLUSH);
    if (!write_cmd(cmd)) return false;

    out.clear();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    char buf[128];
    while (true) {
      auto now = std::chrono::steady_clock::now();
      if (now >= deadline) break;
      int rem = static_cast<int>(
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
      if (rem < 1) rem = 1;

      struct pollfd pfd {fd_, POLLIN, 0};
      int r = ::poll(&pfd, 1, rem);
      if (r < 0) {
        if (errno == EINTR) continue;
        return false;
      }
      if (r == 0) break;
      if (pfd.revents & POLLIN) {
        ssize_t n = ::read(fd_, buf, sizeof(buf));
        if (n > 0) {
          out.append(buf, static_cast<size_t>(n));
          if (out.find(';') != std::string::npos) return true;
        } else if (n == 0) {
          return false;
        }
      } else if (pfd.revents & (POLLERR | POLLHUP)) {
        return false;
      }
    }
    return out.find(';') != std::string::npos;
  }

  RigParams params_;
  int fd_ {-1};
  int ptt_fd_ {-1};
  bool ptt_state_ {false};
  bool tq_supported_ {true};
};

// ---------------------------------------------------------------------------
// 3. Native rigctld TCP client backend (zero libhamlib link dependency!)
// ---------------------------------------------------------------------------
class RigctldTcpBackend final : public RigBackend
{
public:
  explicit RigctldTcpBackend(RigParams const& params) : params_(params) {}
  ~RigctldTcpBackend() override { close(); }

  bool open(std::string & err) override
  {
    std::string target = !params_.network_port.empty() ? params_.network_port : params_.serial_port;
    std::string host = "127.0.0.1";
    std::string port = "4532";
    if (!target.empty()) {
      auto colon = target.rfind(':');
      if (colon != std::string::npos) {
        if (colon > 0) host = target.substr(0, colon);
        if (colon + 1 < target.size()) port = target.substr(colon + 1);
      } else {
        host = target;
      }
    }

    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo * res = nullptr;
    int gai = ::getaddrinfo(host.c_str(), port.c_str(), &hints, &res);
    if (gai != 0 || !res) {
      err = "rigctld resolve failed for " + host + ":" + port + ": " + ::gai_strerror(gai);
      return false;
    }

    int fd = -1;
    for (struct addrinfo * ai = res; ai != nullptr; ai = ai->ai_next) {
      fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
      if (fd < 0) continue;
      int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
      if (rc == 0) break;
      if (errno == EINPROGRESS) {
        struct pollfd pfd {fd, POLLOUT, 0};
        if (::poll(&pfd, 1, 3000) > 0) {
          int soerr = 0;
          socklen_t slen = sizeof(soerr);
          if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) {
            break;
          }
        }
      }
      ::close(fd);
      fd = -1;
    }
    ::freeaddrinfo(res);

    if (fd < 0) {
      err = "Failed to connect to rigctld at " + host + ":" + port;
      return false;
    }
    fd_ = fd;

    Frequency f = 0;
    if (!get_freq(f)) {
      err = "rigctld at " + host + ":" + port + " did not respond to 'f'";
      close();
      return false;
    }
    return true;
  }

  void close() override
  {
    if (fd_ >= 0) {
      if (ptt_state_) set_ptt(false);
      char const * quit = "q\n";
      ssize_t ignored = ::send(fd_, quit, 2, MSG_NOSIGNAL);
      (void)ignored;
      ::close(fd_);
      fd_ = -1;
    }
  }

  bool get_freq(Frequency & hz) override
  {
    std::vector<std::string> lines;
    if (!cmd("f\n", 1, lines)) return false;
    if (lines[0].rfind("RPRT", 0) == 0) return false;
    hz = static_cast<Frequency>(std::llround(std::strtod(lines[0].c_str(), nullptr)));
    return hz > 0;
  }

  bool set_freq(Frequency hz) override
  {
    std::vector<std::string> lines;
    std::string req = "F " + std::to_string(hz) + "\n";
    return cmd(req, 1, lines) && lines[0].rfind("RPRT 0", 0) == 0;
  }

  bool get_mode(RigMode & mode) override
  {
    std::vector<std::string> lines;
    if (!cmd("m\n", 2, lines)) return false;
    auto m = IniFile::to_upper(IniFile::trim(lines[0]));
    if (m == "USB") mode = RigMode::USB;
    else if (m == "LSB") mode = RigMode::LSB;
    else if (m == "PKTUSB") mode = RigMode::DIG_U;
    else if (m == "PKTLSB") mode = RigMode::DIG_L;
    else if (m == "CW") mode = RigMode::CW;
    else if (m == "CWR") mode = RigMode::CW_R;
    else if (m == "AM") mode = RigMode::AM;
    else if (m == "FM") mode = RigMode::FM;
    else mode = RigMode::UNK;
    return true;
  }

  bool set_mode(RigMode mode) override
  {
    char const * m = "USB";
    switch (mode) {
    case RigMode::LSB: m = "LSB"; break;
    case RigMode::USB: m = "USB"; break;
    case RigMode::DIG_U: m = "PKTUSB"; break;
    case RigMode::DIG_L: m = "PKTLSB"; break;
    case RigMode::CW: m = "CW"; break;
    case RigMode::CW_R: m = "CWR"; break;
    case RigMode::AM: m = "AM"; break;
    case RigMode::FM: m = "FM"; break;
    default: return true;
    }
    std::vector<std::string> lines;
    return cmd(std::string("M ") + m + " 0\n", 1, lines) && lines[0].rfind("RPRT 0", 0) == 0;
  }

  bool get_ptt(bool & on) override
  {
    std::vector<std::string> lines;
    if (!cmd("t\n", 1, lines)) return false;
    if (lines[0].rfind("RPRT", 0) == 0) return false;
    on = (std::atoi(lines[0].c_str()) != 0);
    ptt_state_ = on;
    return true;
  }

  bool set_ptt(bool on) override
  {
    std::vector<std::string> lines;
    bool ok = cmd(on ? "T 1\n" : "T 0\n", 1, lines) && lines[0].rfind("RPRT 0", 0) == 0;
    if (ok) ptt_state_ = on;
    return ok;
  }

private:
  bool cmd(std::string const& req, size_t want_lines, std::vector<std::string> & out)
  {
    if (fd_ < 0) return false;
    size_t off = 0;
    while (off < req.size()) {
      ssize_t n = ::send(fd_, req.data() + off, req.size() - off, MSG_NOSIGNAL);
      if (n > 0) off += static_cast<size_t>(n);
      else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        struct pollfd pfd {fd_, POLLOUT, 0};
        if (::poll(&pfd, 1, 500) <= 0) return false;
      } else {
        return false;
      }
    }

    out.clear();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
    char tmp[256];
    while (out.size() < want_lines) {
      size_t nl;
      while ((nl = rx_buf_.find('\n')) != std::string::npos) {
        std::string line = rx_buf_.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        rx_buf_.erase(0, nl + 1);
        out.push_back(std::move(line));
        if (out.size() >= want_lines) return true;
        if (out.back().rfind("RPRT", 0) == 0) return true;
      }

      auto now = std::chrono::steady_clock::now();
      if (now >= deadline) return false;
      int rem = static_cast<int>(
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
      struct pollfd pfd {fd_, POLLIN, 0};
      int r = ::poll(&pfd, 1, rem > 0 ? rem : 1);
      if (r <= 0) {
        if (r < 0 && errno == EINTR) continue;
        return false;
      }
      ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
      if (n <= 0) return false;
      rx_buf_.append(tmp, static_cast<size_t>(n));
    }
    return true;
  }

  RigParams params_;
  int fd_ {-1};
  std::string rx_buf_;
  bool ptt_state_ {false};
};

std::unique_ptr<RigBackend> create_backend(RigParams const& params)
{
  std::string lower = IniFile::to_lower(IniFile::trim(params.rig_name));
  if (lower.empty() || lower == "none" || lower == "dummy") {
    return std::make_unique<DummyRigBackend>();
  }
  bool wants_rigctld =
      (lower.find("rigctld") != std::string::npos) ||
      (lower.find("net rigctl") != std::string::npos) ||
      (lower.find("hamlib net") != std::string::npos) ||
      (params.serial_port.empty() && !params.network_port.empty()) ||
      (params.serial_port.find(':') != std::string::npos);
  if (wants_rigctld) {
    return std::make_unique<RigctldTcpBackend>(params);
  }
  return std::make_unique<KenwoodSerialBackend>(params);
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
  auto backend = create_backend(params);
  std::string err;
  if (!backend->open(err)) {
    emit_failure(err);
    return;
  }

  RigState st;
  st.online = true;

  auto poll_rig = [&](RigState & out) -> bool {
    Frequency f = 0;
    if (!backend->get_freq(f)) return false;
    out.frequency = f;
    RigMode m = out.mode;
    if (backend->get_mode(m)) out.mode = m;
    bool ptt = out.ptt;
    if (backend->get_ptt(ptt)) out.ptt = ptt;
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
        if (backend->set_freq(cmd.freq)) {
          st.frequency = cmd.freq;
          state_touched = true;
          if (data_mode == DataMode::USB) backend->set_mode(RigMode::USB);
          else if (data_mode == DataMode::Data) backend->set_mode(RigMode::DIG_U);
        }
      } else if (cmd.kind == Command::Kind::SetMode && cmd.mode != RigMode::UNK) {
        if (backend->set_mode(cmd.mode)) {
          st.mode = cmd.mode;
          state_touched = true;
        }
      } else if (cmd.kind == Command::Kind::SetPtt) {
        if (backend->set_ptt(cmd.ptt)) {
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
          backend->close();
          emit_failure("Lost CAT communication with rig after 5 consecutive poll failures");
          return;
        }
      }
    }
  }

  backend->close();
}

} // namespace forkedjtx
