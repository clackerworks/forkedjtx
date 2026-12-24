#include "DaemonServer.hpp"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "config.h"

namespace forkedjtx {

namespace {

int64_t now_utc_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string clean_line(std::string s)
{
  for (char & c : s) {
    if (c == '\t' || c == '\r' || c == '\n') c = ' ';
  }
  return s;
}

bool parse_on_off(std::string const& s, bool def)
{
  auto l = IniFile::to_lower(IniFile::trim(s));
  if (l.empty()) return def;
  if (l == "1" || l == "on" || l == "true" || l == "yes") return true;
  if (l == "0" || l == "off" || l == "false" || l == "no") return false;
  return def;
}

std::string base64_encode(uint8_t const * data, size_t len)
{
  static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    uint32_t v = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
    out.push_back(kTab[(v >> 18) & 0x3Fu]);
    out.push_back(kTab[(v >> 12) & 0x3Fu]);
    out.push_back((i + 1 < len) ? kTab[(v >> 6) & 0x3Fu] : '=');
    out.push_back((i + 2 < len) ? kTab[v & 0x3Fu] : '=');
  }
  return out;
}

std::string join_pipe(std::vector<std::string> const& items)
{
  std::string out;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0) out.push_back('|');
    out += clean_line(items[i]);
  }
  return out;
}

} // namespace

DaemonServer::DaemonServer(ForkedJTXEngine * engine)
  : engine_(engine)
{
  wakeup_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

  if (engine_) {
    engine_->set_rig_state_callback([this](RigState const& st) { on_rig_state(st); });
    engine_->set_rx_level_callback([this](double db) { on_rx_level(db); });
    engine_->set_spectrum_callback([this](std::vector<uint8_t> const& b, float df, float mn, float mx) {
      on_spectrum_frame(b, df, mn, mx);
    });
    engine_->set_decode_callback([this](DecodedMessage const& m) { on_decode(m); });
    engine_->set_decode_finished_callback([this](int tot) { on_decode_finished(tot); });
    engine_->set_tx_state_callback([this](bool tx) { on_tx_state(tx); });
    engine_->set_status_callback([this](std::string const& s) { on_status(s); });
    engine_->set_error_callback([this](std::string const& e) { on_error(e); });
  }
}

DaemonServer::~DaemonServer()
{
  close();
  if (wakeup_fd_ >= 0) {
    ::close(wakeup_fd_);
    wakeup_fd_ = -1;
  }
}

void DaemonServer::log(std::string const& msg)
{
  if (on_log_) on_log_(msg);
}

void DaemonServer::poke_wakeup()
{
  if (wakeup_fd_ >= 0) {
    uint64_t one = 1;
    ssize_t ignored = ::write(wakeup_fd_, &one, sizeof(one));
    (void)ignored;
  }
}

void DaemonServer::request_stop()
{
  stop_requested_.store(true);
  poke_wakeup();
}

bool DaemonServer::listen(std::string const& socket_path)
{
  close();
  socket_path_ = socket_path;
  if (socket_path_.empty()) {
    log("Empty UNIX socket path");
    return false;
  }

  struct sockaddr_un addr {};
  if (socket_path_.size() >= sizeof(addr.sun_path)) {
    log("UNIX socket path too long: " + socket_path_);
    return false;
  }

  ::unlink(socket_path_.c_str());

  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    log(std::string("socket(AF_UNIX) failed: ") + std::strerror(errno));
    return false;
  }

  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, socket_path_.c_str(), socket_path_.size() + 1);

  if (::bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
    log(std::string("bind(") + socket_path_ + ") failed: " + std::strerror(errno));
    ::close(fd);
    return false;
  }

  ::chmod(socket_path_.c_str(), 0600);

  if (::listen(fd, 16) != 0) {
    log(std::string("listen(") + socket_path_ + ") failed: " + std::strerror(errno));
    ::close(fd);
    ::unlink(socket_path_.c_str());
    return false;
  }

  listen_fd_ = fd;
  stop_requested_.store(false);
  log("forkedjtxd listening on unix://" + socket_path_);
  return true;
}

void DaemonServer::close()
{
  for (auto & kv : clients_) {
    if (kv.second.fd >= 0) ::close(kv.second.fd);
  }
  clients_.clear();

  if (listen_fd_ >= 0) {
    ::close(listen_fd_);
    listen_fd_ = -1;
  }
  if (!socket_path_.empty()) {
    ::unlink(socket_path_.c_str());
    socket_path_.clear();
  }
}

void DaemonServer::run()
{
  while (!stop_requested_.load() && listen_fd_ >= 0) {
    std::vector<struct pollfd> pfds;
    pfds.reserve(2 + clients_.size());
    pfds.push_back({listen_fd_, POLLIN, 0});
    if (wakeup_fd_ >= 0) pfds.push_back({wakeup_fd_, POLLIN, 0});
    for (auto const& kv : clients_) {
      short ev = POLLIN;
      if (!kv.second.tx_buf.empty()) ev |= POLLOUT;
      pfds.push_back({kv.first, ev, 0});
    }

    int r = ::poll(pfds.data(), pfds.size(), 250);
    if (r < 0) {
      if (errno == EINTR) continue;
      break;
    }

    size_t idx = 0;
    if (pfds[idx].revents & POLLIN) accept_clients();
    ++idx;

    if (wakeup_fd_ >= 0) {
      if (pfds[idx].revents & POLLIN) {
        uint64_t val = 0;
        while (::read(wakeup_fd_, &val, sizeof(val)) > 0) {}
        drain_events();
      }
      ++idx;
    }

    std::vector<int> to_drop;
    for (; idx < pfds.size(); ++idx) {
      int cfd = pfds[idx].fd;
      auto it = clients_.find(cfd);
      if (it == clients_.end()) continue;
      bool alive = true;
      if (pfds[idx].revents & (POLLERR | POLLNVAL)) alive = false;
      if (alive && (pfds[idx].revents & (POLLIN | POLLHUP))) alive = read_client(it->second);
      if (alive && !it->second.tx_buf.empty() && (pfds[idx].revents & POLLOUT)) alive = flush_client(it->second);
      if (!alive) to_drop.push_back(cfd);
    }

    drain_events();
    for (auto & kv : clients_) {
      if (!kv.second.tx_buf.empty()) {
        if (!flush_client(kv.second)) to_drop.push_back(kv.first);
      }
    }

    for (int cfd : to_drop) drop_client(cfd);
  }
}

void DaemonServer::accept_clients()
{
  while (true) {
    int cfd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (cfd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      if (errno == EINTR) continue;
      break;
    }
    ClientState st;
    st.fd = cfd;
    clients_.emplace(cfd, std::move(st));
    log("Local client connected (total=" + std::to_string(clients_.size()) + ")");
  }
}

void DaemonServer::drop_client(int fd)
{
  auto it = clients_.find(fd);
  if (it == clients_.end()) return;
  ::close(fd);
  clients_.erase(it);
  log("Local client disconnected (total=" + std::to_string(clients_.size()) + ")");
}

bool DaemonServer::read_client(ClientState & st)
{
  char tmp[4096];
  bool saw_eof = false;
  while (true) {
    ssize_t n = ::read(st.fd, tmp, sizeof(tmp));
    if (n > 0) {
      st.rx_buf.append(tmp, static_cast<size_t>(n));
      if (st.rx_buf.size() > kMaxLineBytes * 4) return false;
    } else if (n == 0) {
      saw_eof = true;
      break;
    } else {
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      if (errno == EINTR) continue;
      return false;
    }
  }

  size_t nl = 0;
  while ((nl = st.rx_buf.find('\n')) != std::string::npos) {
    std::string line = st.rx_buf.substr(0, nl);
    st.rx_buf.erase(0, nl + 1);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (IniFile::trim(line).empty()) continue;
    if (!handle_command(st, line)) {
      flush_client(st);
      return false;
    }
  }

  // Handle one-shot clients (e.g. printf "status" | nc -U) that close write half
  if (saw_eof) {
    if (!IniFile::trim(st.rx_buf).empty()) {
      handle_command(st, st.rx_buf);
      st.rx_buf.clear();
    }
    flush_client(st);
    return false;
  }
  return true;
}

bool DaemonServer::flush_client(ClientState & st)
{
  while (!st.tx_buf.empty()) {
    ssize_t n = ::send(st.fd, st.tx_buf.data(), st.tx_buf.size(), MSG_NOSIGNAL);
    if (n > 0) {
      st.tx_buf.erase(0, static_cast<size_t>(n));
    } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      break;
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      return false;
    }
  }
  return true;
}

void DaemonServer::send_line(ClientState & st, std::string const& line, bool droppable)
{
  if (droppable && st.tx_buf.size() > 65536) return;
  st.tx_buf.append(line);
  st.tx_buf.push_back('\n');
}

void DaemonServer::enqueue_event(bool is_spectrum, std::string line)
{
  {
    std::lock_guard<std::mutex> lk(out_mu_);
    if (out_queue_.size() > 512) {
      if (is_spectrum) return;
      out_queue_.pop_front();
    }
    out_queue_.push_back(OutboundEvent{is_spectrum, std::move(line)});
  }
  poke_wakeup();
}

void DaemonServer::drain_events()
{
  std::deque<OutboundEvent> batch;
  {
    std::lock_guard<std::mutex> lk(out_mu_);
    batch.swap(out_queue_);
  }
  if (clients_.empty() || batch.empty()) return;
  for (auto const& ev : batch) {
    for (auto & kv : clients_) {
      if (ev.is_spectrum) {
        if (kv.second.spectrum_subscribed) send_line(kv.second, ev.line, true);
      } else {
        if (kv.second.events_subscribed) send_line(kv.second, ev.line, false);
      }
    }
  }
}

bool DaemonServer::handle_command(ClientState & st, std::string const& raw)
{
  std::istringstream iss(raw);
  std::string cmd;
  iss >> cmd;
  cmd = IniFile::to_lower(cmd);

  if (!engine_) {
    send_line(st, "err engine unavailable");
    return true;
  }

  if (cmd == "quit" || cmd == "exit") {
    send_line(st, "ok bye");
    return false;
  }

  if (cmd == "help") {
    send_line(st, "ok commands: ping status config set save decodes start stop mode depth rxfreq freq ptt tune halt spectrum events watch quit");
    return true;
  }

  if (cmd == "ping") {
    send_line(st, "ok pong " + std::to_string(now_utc_ms()));
    return true;
  }

  if (cmd == "status") {
    EngineStatus s = engine_->status();
    char buf[384];
    std::snprintf(buf, sizeof(buf),
                  "ok running=%d mode=%s depth=%d tr_period=%.1f dial=%llu rx=%d tx=%d "
                  "rx_db=%.1f tx_active=%d rig_online=%d ptt=%d decodes=%zu clients=%zu "
                  "spectrum=%d events=%d version=%s",
                  s.running ? 1 : 0, s.mode.c_str(), s.decode_depth, s.tr_period,
                  static_cast<unsigned long long>(s.dial_freq_hz), s.rx_freq_hz, s.tx_freq_hz,
                  s.rx_level_db, s.transmitting ? 1 : 0, s.rig_online ? 1 : 0, s.ptt ? 1 : 0,
                  s.recent_decodes_count, clients_.size(),
                  st.spectrum_subscribed ? 1 : 0, st.events_subscribed ? 1 : 0, FORKEDJTX_VERSION);
    send_line(st, buf);
    return true;
  }

  if (cmd == "config") {
    std::string line = "ok";
    if (engine_->config()) {
      line += "\t" + engine_->config()->to_kv_line('\t');
    }
    line += "\taudio_inputs=" + join_pipe(engine_->cached_audio_inputs());
    line += "\taudio_outputs=" + join_pipe(engine_->cached_audio_outputs());
    send_line(st, line);
    return true;
  }

  if (cmd == "set") {
    if (!engine_->config()) {
      send_line(st, "err config unavailable");
      return true;
    }
    std::string key, val;
    iss >> key;
    std::getline(iss, val);
    val = IniFile::trim(val);
    if (key.empty() || !engine_->config()->set_key_value(key, val)) {
      send_line(st, "err unknown config key: " + key);
      return true;
    }
    send_line(st, "ok " + key + "=" + clean_line(val));
    return true;
  }

  if (cmd == "save") {
    if (!engine_->config()) {
      send_line(st, "err config unavailable");
      return true;
    }
    engine_->config()->save();
    send_line(st, "ok saved");
    return true;
  }

  if (cmd == "decodes") {
    int limit = 100;
    iss >> limit;
    auto list = engine_->recent_decodes(limit);
    send_line(st, "ok count=" + std::to_string(list.size()));
    for (auto const& m : list) {
      send_line(st, "decode\t" + m.to_tsv());
    }
    send_line(st, "end");
    return true;
  }

  if (cmd == "start") {
    bool ok = engine_->start();
    send_line(st, std::string("ok running=") + (ok ? "1" : "0"));
    return true;
  }

  if (cmd == "stop") {
    engine_->stop();
    send_line(st, "ok running=0");
    return true;
  }

  if (cmd == "mode") {
    std::string m;
    iss >> m;
    if (m.empty()) {
      send_line(st, "err missing mode (FT8|FT4|WSPR)");
      return true;
    }
    engine_->set_mode_name(m);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "ok mode=%s tr_period=%.1f",
                  engine_->mode_name().c_str(), engine_->tr_period());
    send_line(st, buf);
    char ev[96];
    std::snprintf(ev, sizeof(ev), "event\tmode\t%s\t%.1f",
                  engine_->mode_name().c_str(), engine_->tr_period());
    enqueue_event(false, ev);
    return true;
  }

  if (cmd == "depth") {
    int d = 3;
    if (!(iss >> d)) {
      send_line(st, "err missing depth (1..3)");
      return true;
    }
    engine_->set_decode_depth(d);
    send_line(st, "ok depth=" + std::to_string(engine_->decode_depth()));
    return true;
  }

  if (cmd == "rxfreq") {
    int rx = FORKEDJTX_DEFAULT_RX_HZ;
    if (!(iss >> rx)) {
      send_line(st, "err missing rx_hz");
      return true;
    }
    int tx = rx;
    iss >> tx;
    engine_->set_rx_tx_freq(rx, tx);
    send_line(st, "ok rx=" + std::to_string(rx) + " tx=" + std::to_string(tx));
    return true;
  }

  if (cmd == "freq") {
    uint64_t hz = 0;
    if (!(iss >> hz) || hz == 0) {
      send_line(st, "err invalid freq_hz");
      return true;
    }
    engine_->set_dial_frequency(hz);
    send_line(st, "ok freq=" + std::to_string(hz));
    return true;
  }

  if (cmd == "ptt") {
    std::string arg;
    iss >> arg;
    bool on = parse_on_off(arg, false);
    engine_->set_ptt(on);
    send_line(st, std::string("ok ptt=") + (on ? "1" : "0"));
    return true;
  }

  if (cmd == "tune") {
    std::string arg;
    iss >> arg;
    bool on = parse_on_off(arg, false);
    double audio_hz = 1500.0;
    iss >> audio_hz;
    if (on) engine_->start_tune(audio_hz);
    else engine_->stop_tune();
    send_line(st, std::string("ok tx_active=") + (engine_->is_transmitting() ? "1" : "0"));
    return true;
  }

  if (cmd == "halt") {
    engine_->stop_tune();
    engine_->set_ptt(false);
    send_line(st, std::string("ok tx_active=") + (engine_->is_transmitting() ? "1" : "0"));
    return true;
  }

  if (cmd == "spectrum") {
    std::string arg;
    iss >> arg;
    st.spectrum_subscribed = parse_on_off(arg, true);
    send_line(st, std::string("ok spectrum=") + (st.spectrum_subscribed ? "1" : "0"));
    return true;
  }

  if (cmd == "events") {
    std::string arg;
    iss >> arg;
    st.events_subscribed = parse_on_off(arg, true);
    send_line(st, std::string("ok events=") + (st.events_subscribed ? "1" : "0"));
    return true;
  }

  if (cmd == "watch") {
    st.events_subscribed = true;
    send_line(st, "ok watching");
    return true;
  }

  send_line(st, "err unknown command: " + clean_line(cmd));
  return true;
}

void DaemonServer::on_rig_state(RigState const& state)
{
  char buf[128];
  std::snprintf(buf, sizeof(buf), "event\trig\tonline=%d\tfreq=%llu\tptt=%d",
                state.online ? 1 : 0,
                static_cast<unsigned long long>(state.frequency),
                state.ptt ? 1 : 0);
  enqueue_event(false, buf);
}

void DaemonServer::on_rx_level(double db)
{
  char buf[64];
  std::snprintf(buf, sizeof(buf), "event\trx_level\t%.1f", std::round(db * 10.0) / 10.0);
  enqueue_event(false, buf);
}

void DaemonServer::on_spectrum_frame(std::vector<uint8_t> const& bins_u8, float df_hz, float min_db, float max_db)
{
  char hdr[96];
  std::snprintf(hdr, sizeof(hdr), "event\tspectrum\t%.6f\t%.1f\t%.1f\t", df_hz, min_db, max_db);
  std::string line(hdr);
  line += base64_encode(bins_u8.data(), bins_u8.size());
  enqueue_event(true, std::move(line));
}

void DaemonServer::on_decode(DecodedMessage const& msg)
{
  log("[decode] " + msg.raw);
  enqueue_event(false, "event\tdecode\t" + msg.to_tsv());
}

void DaemonServer::on_decode_finished(int total_in_period)
{
  enqueue_event(false, "event\tdecode_finished\t" + std::to_string(total_in_period));
}

void DaemonServer::on_tx_state(bool transmitting)
{
  enqueue_event(false, std::string("event\ttx\t") + (transmitting ? "1" : "0"));
}

void DaemonServer::on_status(std::string const& msg)
{
  log("[engine] " + msg);
  enqueue_event(false, "event\tstatus\t" + clean_line(msg));
}

void DaemonServer::on_error(std::string const& err)
{
  log("[error] " + err);
  enqueue_event(false, "event\terror\t" + clean_line(err));
}

} // namespace forkedjtx
