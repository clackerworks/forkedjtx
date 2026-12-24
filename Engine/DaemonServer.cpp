#include "DaemonServer.hpp"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace forkedjtx {

namespace {

int64_t now_utc_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

uint32_t read_le32(uint8_t const * p)
{
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

void write_le16(uint8_t * p, uint16_t v)
{
  p[0] = static_cast<uint8_t>(v & 0xFFu);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void write_le32(uint8_t * p, uint32_t v)
{
  p[0] = static_cast<uint8_t>(v & 0xFFu);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
  p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
  p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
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

  // Owner-only permissions (0600)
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
    if (wakeup_fd_ >= 0) {
      pfds.push_back({wakeup_fd_, POLLIN, 0});
    }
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
    if (pfds[idx].revents & POLLIN) {
      accept_clients();
    }
    ++idx;

    if (wakeup_fd_ >= 0) {
      if (pfds[idx].revents & POLLIN) {
        uint64_t val = 0;
        while (::read(wakeup_fd_, &val, sizeof(val)) > 0) {}
        drain_broadcasts();
      }
      ++idx;
    }

    std::vector<int> to_drop;
    for (; idx < pfds.size(); ++idx) {
      int cfd = pfds[idx].fd;
      auto it = clients_.find(cfd);
      if (it == clients_.end()) continue;
      bool alive = true;
      if (pfds[idx].revents & (POLLERR | POLLNVAL)) {
        alive = false;
      }
      if (alive && (pfds[idx].revents & (POLLIN | POLLHUP))) {
        alive = read_client(it->second);
      }
      if (alive && !it->second.tx_buf.empty() && (pfds[idx].revents & POLLOUT)) {
        alive = flush_client(it->second);
      }
      if (!alive) {
        to_drop.push_back(cfd);
      }
    }

    // Also opportunistically flush any newly queued replies
    drain_broadcasts();
    for (auto & kv : clients_) {
      if (!kv.second.tx_buf.empty()) {
        if (!flush_client(kv.second)) {
          to_drop.push_back(kv.first);
        }
      }
    }

    for (int cfd : to_drop) {
      drop_client(cfd);
    }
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
  uint8_t tmp[4096];
  while (true) {
    ssize_t n = ::read(st.fd, tmp, sizeof(tmp));
    if (n > 0) {
      st.rx_buf.insert(st.rx_buf.end(), tmp, tmp + n);
    } else if (n == 0) {
      return false; // EOF
    } else {
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      if (errno == EINTR) continue;
      return false;
    }
  }

  while (st.rx_buf.size() >= 5) {
    uint32_t len = read_le32(st.rx_buf.data());
    uint8_t ftype = st.rx_buf[4];
    if (len > kMaxFrameBytes) {
      log("Closing client: frame too large (" + std::to_string(len) + " bytes)");
      return false;
    }
    if (st.rx_buf.size() - 5 < len) break;

    std::string payload(reinterpret_cast<char const *>(st.rx_buf.data() + 5), len);
    st.rx_buf.erase(st.rx_buf.begin(), st.rx_buf.begin() + 5 + len);

    if (ftype == kFrameJson) {
      JsonValue doc;
      std::string err;
      if (!JsonValue::parse(payload, doc, &err) || !doc.is_object()) {
        send_rpc_error(st, JsonValue(nullptr), -32700, "Parse error: " + err);
      } else {
        handle_rpc(st, doc);
      }
    }
  }
  return true;
}

bool DaemonServer::flush_client(ClientState & st)
{
  while (!st.tx_buf.empty()) {
    ssize_t n = ::send(st.fd, st.tx_buf.data(), st.tx_buf.size(), MSG_NOSIGNAL);
    if (n > 0) {
      st.tx_buf.erase(st.tx_buf.begin(), st.tx_buf.begin() + n);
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

void DaemonServer::queue_frame(ClientState & st, uint8_t frame_type, uint8_t const * data, size_t len)
{
  if (frame_type == kFrameSpectrum && st.tx_buf.size() > 65536) return;
  uint8_t hdr[5];
  write_le32(hdr, static_cast<uint32_t>(len));
  hdr[4] = frame_type;
  st.tx_buf.insert(st.tx_buf.end(), hdr, hdr + 5);
  st.tx_buf.insert(st.tx_buf.end(), data, data + len);
}

void DaemonServer::enqueue_broadcast(uint8_t frame_type, bool spectrum_only, std::vector<uint8_t> payload)
{
  {
    std::lock_guard<std::mutex> lk(out_mu_);
    // Cap queue to avoid unbounded growth when no clients are draining
    if (out_queue_.size() > 512) {
      if (spectrum_only) return;
      out_queue_.pop_front();
    }
    out_queue_.push_back(OutboundBroadcast{frame_type, spectrum_only, std::move(payload)});
  }
  poke_wakeup();
}

void DaemonServer::enqueue_notification(std::string const& method, JsonValue const& params)
{
  JsonValue note = JsonValue::object();
  note.set("jsonrpc", "2.0");
  note.set("method", method);
  note.set("params", params);
  std::string s = note.dump();
  std::vector<uint8_t> bytes(s.begin(), s.end());
  enqueue_broadcast(kFrameJson, false, std::move(bytes));
}

void DaemonServer::drain_broadcasts()
{
  std::deque<OutboundBroadcast> batch;
  {
    std::lock_guard<std::mutex> lk(out_mu_);
    batch.swap(out_queue_);
  }
  if (clients_.empty() || batch.empty()) return;
  for (auto const& b : batch) {
    for (auto & kv : clients_) {
      if (b.spectrum_only && !kv.second.spectrum_subscribed) continue;
      queue_frame(kv.second, b.frame_type, b.payload.data(), b.payload.size());
    }
  }
}

void DaemonServer::send_rpc_result(ClientState & st, JsonValue const& id, JsonValue const& result)
{
  JsonValue resp = JsonValue::object();
  resp.set("jsonrpc", "2.0");
  resp.set("id", id);
  resp.set("result", result);
  std::string s = resp.dump();
  queue_frame(st, kFrameJson, reinterpret_cast<uint8_t const *>(s.data()), s.size());
}

void DaemonServer::send_rpc_error(ClientState & st, JsonValue const& id, int code, std::string const& message)
{
  JsonValue err = JsonValue::object();
  err.set("code", code);
  err.set("message", message);
  JsonValue resp = JsonValue::object();
  resp.set("jsonrpc", "2.0");
  resp.set("id", id);
  resp.set("error", err);
  std::string s = resp.dump();
  queue_frame(st, kFrameJson, reinterpret_cast<uint8_t const *>(s.data()), s.size());
}

void DaemonServer::handle_rpc(ClientState & st, JsonValue const& req)
{
  JsonValue id = req.value("id");
  std::string method = req.value("method").as_string();
  JsonValue params = req.value("params").is_object() ? req.value("params") : JsonValue::object();

  if (method.empty()) {
    send_rpc_error(st, id, -32600, "Missing 'method'");
    return;
  }
  if (!engine_) {
    send_rpc_error(st, id, -32603, "Engine unavailable");
    return;
  }

  if (method == "ping") {
    JsonValue res = JsonValue::object();
    res.set("pong", true);
    res.set("utc_ms", now_utc_ms());
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "get_state") {
    JsonValue s = engine_->status_json();
    s.set("clients", static_cast<int64_t>(clients_.size()));
    s.set("daemon", "forkedjtxd");
    s.set("version", "0.6.0");
    s.set("transport", "unix");
    s.set("spectrum_subscribed", st.spectrum_subscribed);
    send_rpc_result(st, id, s);
    return;
  }

  if (method == "get_config") {
    JsonValue cfg = engine_->config() ? engine_->config()->to_json() : JsonValue::object();
    JsonValue ins = JsonValue::array();
    JsonValue outs = JsonValue::array();
    for (auto const& d : engine_->cached_audio_inputs()) ins.push_back(d);
    for (auto const& d : engine_->cached_audio_outputs()) outs.push_back(d);
    cfg.set("audio_inputs", ins);
    cfg.set("audio_outputs", outs);
    send_rpc_result(st, id, cfg);
    return;
  }

  if (method == "set_config") {
    if (!engine_->config()) {
      send_rpc_error(st, id, -32603, "Config unavailable");
      return;
    }
    std::string err;
    if (!engine_->config()->apply_json(params, &err)) {
      send_rpc_error(st, id, -32602, err.empty() ? "Invalid config patch" : err);
      return;
    }
    if (params.value("save").as_bool(false)) {
      engine_->config()->save();
    }
    send_rpc_result(st, id, engine_->config()->to_json());
    return;
  }

  if (method == "get_decodes") {
    int limit = params.value("limit").as_int(100);
    JsonValue res = JsonValue::object();
    res.set("decodes", engine_->recent_decodes_json(limit));
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "engine.start") {
    bool ok = engine_->start();
    JsonValue res = JsonValue::object();
    res.set("running", ok);
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "engine.stop") {
    engine_->stop();
    JsonValue res = JsonValue::object();
    res.set("running", false);
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "engine.set_mode") {
    std::string mode = params.value("mode").as_string();
    if (mode.empty()) {
      send_rpc_error(st, id, -32602, "Missing 'mode'");
      return;
    }
    engine_->set_mode_name(mode);
    JsonValue res = JsonValue::object();
    res.set("mode", engine_->mode_name());
    res.set("tr_period", engine_->tr_period());
    send_rpc_result(st, id, res);
    enqueue_notification("event.mode_changed", res);
    return;
  }

  if (method == "engine.set_depth") {
    int depth = params.value("depth").as_int(3);
    engine_->set_decode_depth(depth);
    JsonValue res = JsonValue::object();
    res.set("decode_depth", engine_->decode_depth());
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "engine.set_rx_tx_freq") {
    int rx_hz = params.value("rx_hz").as_int(1500);
    int tx_hz = params.value("tx_hz").as_int(rx_hz);
    engine_->set_rx_tx_freq(rx_hz, tx_hz);
    JsonValue res = JsonValue::object();
    res.set("rx_freq_hz", rx_hz);
    res.set("tx_freq_hz", tx_hz);
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "rig.set_freq") {
    int64_t hz = params.value("freq_hz").as_int64(0);
    if (hz <= 0) {
      send_rpc_error(st, id, -32602, "Invalid 'freq_hz'");
      return;
    }
    engine_->set_dial_frequency(static_cast<Frequency>(hz));
    JsonValue res = JsonValue::object();
    res.set("freq_hz", hz);
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "rig.set_ptt") {
    bool on = params.value("ptt").as_bool(false);
    engine_->set_ptt(on);
    JsonValue res = JsonValue::object();
    res.set("ptt", on);
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "tx.tune") {
    bool enable = params.value("enable").as_bool(false);
    double audio_hz = params.value("audio_hz").as_double(1500.0);
    if (enable) engine_->start_tune(audio_hz);
    else engine_->stop_tune();
    JsonValue res = JsonValue::object();
    res.set("transmitting", engine_->is_transmitting());
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "tx.halt") {
    engine_->stop_tune();
    engine_->set_ptt(false);
    JsonValue res = JsonValue::object();
    res.set("transmitting", engine_->is_transmitting());
    send_rpc_result(st, id, res);
    return;
  }

  if (method == "spectrum.subscribe") {
    bool enable = params.value("enable").as_bool(true);
    st.spectrum_subscribed = enable;
    JsonValue res = JsonValue::object();
    res.set("subscribed", enable);
    send_rpc_result(st, id, res);
    return;
  }

  send_rpc_error(st, id, -32601, "Unknown method: " + method);
}

void DaemonServer::on_rig_state(RigState const& state)
{
  JsonValue p = JsonValue::object();
  p.set("online", state.online);
  p.set("freq_hz", static_cast<int64_t>(state.frequency));
  p.set("ptt", state.ptt);
  enqueue_notification("event.rig_state", p);
}

void DaemonServer::on_rx_level(double db)
{
  JsonValue p = JsonValue::object();
  p.set("db", std::round(db * 10.0) / 10.0);
  enqueue_notification("event.rx_level", p);
}

void DaemonServer::on_spectrum_frame(std::vector<uint8_t> const& bins_u8, float df_hz, float min_db, float max_db)
{
  std::vector<uint8_t> frame(16 + bins_u8.size());
  std::memcpy(frame.data() + 0, "FJXS", 4);
  write_le16(frame.data() + 4, 1u);
  write_le16(frame.data() + 6, static_cast<uint16_t>(bins_u8.size()));
  std::memcpy(frame.data() + 8, &df_hz, 4);
  write_le16(frame.data() + 12, static_cast<uint16_t>(static_cast<int16_t>(std::lround(min_db * 10.0f))));
  write_le16(frame.data() + 14, static_cast<uint16_t>(static_cast<int16_t>(std::lround(max_db * 10.0f))));
  std::memcpy(frame.data() + 16, bins_u8.data(), bins_u8.size());
  enqueue_broadcast(kFrameSpectrum, true, std::move(frame));
}

void DaemonServer::on_decode(DecodedMessage const& msg)
{
  log("[decode] " + msg.raw);
  enqueue_notification("event.decode", msg.to_json());
}

void DaemonServer::on_decode_finished(int total_in_period)
{
  JsonValue p = JsonValue::object();
  p.set("total_in_period", total_in_period);
  enqueue_notification("event.decode_finished", p);
}

void DaemonServer::on_tx_state(bool transmitting)
{
  JsonValue p = JsonValue::object();
  p.set("transmitting", transmitting);
  enqueue_notification("event.tx_state", p);
}

void DaemonServer::on_status(std::string const& msg)
{
  log("[engine] " + msg);
  JsonValue p = JsonValue::object();
  p.set("message", msg);
  enqueue_notification("event.status", p);
}

void DaemonServer::on_error(std::string const& err)
{
  log("[error] " + err);
  JsonValue p = JsonValue::object();
  p.set("message", err);
  enqueue_notification("event.error", p);
}

} // namespace forkedjtx
