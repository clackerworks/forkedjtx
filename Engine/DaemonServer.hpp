#ifndef FORKEDJTX_DAEMON_SERVER_HPP_
#define FORKEDJTX_DAEMON_SERVER_HPP_

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalServer>
#include <QObject>
#include <QString>

#include "ForkedJTXEngine.hpp"

class QLocalSocket;

namespace forkedjtx {

// Lightweight local UNIX domain socket IPC server for forkedjtxd.
//
// Wire framing (little-endian 5-byte header + payload):
//   [0..3]  uint32_le  payload_len (max 1 MiB)
//   [4]     uint8      frame_type:
//                        0x01 = UTF-8 JSON-RPC 2.0 request/response/notification
//                        0x02 = binary FJXS waterfall spectrum frame
//   [5..]   bytes      payload
//
// Binary spectrum payload format ("FJXS", 16-byte header + N uint8 bins):
//   [0..3]   char[4]  "FJXS"
//   [4..5]   uint16   version (1)
//   [6..7]   uint16   bin_count (512)
//   [8..11]  float32  df_hz (5.859375)
//   [12..13] int16    min_db_x10 (0)
//   [14..15] int16    max_db_x10 (1000)
//   [16..]   uint8[bin_count] quantized magnitudes (0..255)
class DaemonServer final : public QObject
{
  Q_OBJECT

public:
  static constexpr quint8 kFrameJson = 0x01;
  static constexpr quint8 kFrameSpectrum = 0x02;
  static constexpr quint32 kMaxFrameBytes = 1024u * 1024u;

  explicit DaemonServer(ForkedJTXEngine * engine, QObject * parent = nullptr);
  ~DaemonServer() override;

  bool listen(QString const& socket_path);
  void close();

  QString socket_path() const { return socket_path_; }
  int client_count() const { return clients_.size(); }

Q_SIGNALS:
  void log_message(QString const& msg);

private Q_SLOTS:
  void on_new_connection();
  void on_ready_read();
  void on_client_disconnected();

  void on_rig_state(Transceiver::TransceiverState const& state);
  void on_rx_level(double db);
  void on_spectrum_frame(QByteArray const& bins_u8, float df_hz, float min_db, float max_db);
  void on_decode(DecodedMessage const& msg);
  void on_decode_finished(int total_in_period);
  void on_tx_state(bool transmitting);
  void on_status(QString const& msg);
  void on_error(QString const& err);

private:
  struct ClientState
  {
    QByteArray rx_buf;
    bool spectrum_subscribed {true};
  };

  void process_client_data(QLocalSocket * sock);
  void send_frame(QLocalSocket * client, quint8 frame_type, QByteArray const& payload);
  void broadcast_notification(QString const& method, QJsonObject const& params);
  void send_rpc_result(QLocalSocket * client, QJsonValue const& id, QJsonValue const& result);
  void send_rpc_error(QLocalSocket * client, QJsonValue const& id, int code, QString const& message);
  void handle_rpc(QLocalSocket * client, QJsonObject const& req);

  ForkedJTXEngine * engine_;
  QLocalServer server_;
  QString socket_path_;
  QHash<QLocalSocket *, ClientState> clients_;
};

} // namespace forkedjtx

#endif // FORKEDJTX_DAEMON_SERVER_HPP_
