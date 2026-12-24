#ifndef FORKEDJTX_DAEMON_SERVER_HPP_
#define FORKEDJTX_DAEMON_SERVER_HPP_

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/ForkedJTXEngine.hpp"

namespace forkedjtx {

// Suckless line-oriented plain-text POSIX AF_UNIX + poll() + eventfd IPC server.
// Control directly with nc -U / socat or via web/ws_bridge.py.
class DaemonServer final
{
public:
  static constexpr size_t kMaxLineBytes = 16384;

  explicit DaemonServer(ForkedJTXEngine * engine);
  ~DaemonServer();

  DaemonServer(DaemonServer const&) = delete;
  DaemonServer& operator=(DaemonServer const&) = delete;

  void set_log_callback(std::function<void(std::string const&)> cb) { on_log_ = std::move(cb); }

  bool listen(std::string const& socket_path);
  void run();
  void request_stop();
  void close();

  std::string const& socket_path() const { return socket_path_; }

private:
  struct ClientState
  {
    int fd {-1};
    bool events_subscribed {false};
    bool spectrum_subscribed {false};
    std::string rx_buf;
    std::string tx_buf;
  };

  struct OutboundEvent
  {
    bool is_spectrum {false};
    std::string line;
  };

  void log(std::string const& msg);
  void poke_wakeup();
  void enqueue_event(bool is_spectrum, std::string line);

  void accept_clients();
  void drain_events();
  bool read_client(ClientState & st);
  bool flush_client(ClientState & st);
  void drop_client(int fd);

  void send_line(ClientState & st, std::string const& line, bool droppable = false);
  bool handle_command(ClientState & st, std::string const& line);

  void on_rig_state(RigState const& state);
  void on_rx_level(double db);
  void on_spectrum_frame(std::vector<uint8_t> const& bins_u8, float df_hz, float min_db, float max_db);
  void on_decode(DecodedMessage const& msg);
  void on_decode_finished(int total_in_period);
  void on_tx_state(bool transmitting);
  void on_status(std::string const& msg);
  void on_error(std::string const& err);

  ForkedJTXEngine * engine_;
  std::string socket_path_;
  int listen_fd_ {-1};
  int wakeup_fd_ {-1};
  std::atomic<bool> stop_requested_ {false};

  std::map<int, ClientState> clients_;

  std::mutex out_mu_;
  std::deque<OutboundEvent> out_queue_;

  std::function<void(std::string const&)> on_log_;
};

} // namespace forkedjtx

#endif
