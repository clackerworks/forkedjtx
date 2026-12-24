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
#include "Engine/Json.hpp"

namespace forkedjtx {

// Pure POSIX AF_UNIX SOCK_STREAM + poll() + eventfd IPC server (zero Qt).
// Wire framing (identical to prior QLocalServer implementation):
//   [uint32_le payload_len][uint8 frame_type][payload_bytes...]
//   frame_type 0x01 = UTF-8 JSON-RPC 2.0 request/response/notification
//   frame_type 0x02 = binary "FJXS" waterfall spectrum frame
class DaemonServer final
{
public:
  static constexpr uint8_t kFrameJson = 0x01;
  static constexpr uint8_t kFrameSpectrum = 0x02;
  static constexpr uint32_t kMaxFrameBytes = 1024 * 1024;

  explicit DaemonServer(ForkedJTXEngine * engine);
  ~DaemonServer();

  DaemonServer(DaemonServer const&) = delete;
  DaemonServer& operator=(DaemonServer const&) = delete;

  void set_log_callback(std::function<void(std::string const&)> cb) { on_log_ = std::move(cb); }

  bool listen(std::string const& socket_path);
  void run();          // Blocking poll() event loop until request_stop()
  void request_stop(); // Async-signal-safe wakeup to exit run()
  void close();

  std::string const& socket_path() const { return socket_path_; }

private:
  struct ClientState
  {
    int fd {-1};
    bool spectrum_subscribed {true};
    std::vector<uint8_t> rx_buf;
    std::vector<uint8_t> tx_buf;
  };

  struct OutboundBroadcast
  {
    uint8_t frame_type {kFrameJson};
    bool spectrum_only {false};
    std::vector<uint8_t> payload;
  };

  void log(std::string const& msg);
  void poke_wakeup();
  void enqueue_broadcast(uint8_t frame_type, bool spectrum_only, std::vector<uint8_t> payload);
  void enqueue_notification(std::string const& method, JsonValue const& params);

  void accept_clients();
  void drain_broadcasts();
  bool read_client(ClientState & st);
  bool flush_client(ClientState & st);
  void drop_client(int fd);

  void queue_frame(ClientState & st, uint8_t frame_type, uint8_t const * data, size_t len);
  void send_rpc_result(ClientState & st, JsonValue const& id, JsonValue const& result);
  void send_rpc_error(ClientState & st, JsonValue const& id, int code, std::string const& message);
  void handle_rpc(ClientState & st, JsonValue const& req);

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
  std::deque<OutboundBroadcast> out_queue_;

  std::function<void(std::string const&)> on_log_;
};

} // namespace forkedjtx

#endif // FORKEDJTX_DAEMON_SERVER_HPP_
