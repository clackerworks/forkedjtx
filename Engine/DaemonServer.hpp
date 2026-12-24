#ifndef FORKEDJTX_DAEMON_SERVER_HPP_
#define FORKEDJTX_DAEMON_SERVER_HPP_

#include <QHash>
#include <QHostAddress>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QWebSocketServer>

#include "ForkedJTXEngine.hpp"

class QWebSocket;

namespace forkedjtx {

// WebSocket JSON-RPC 2.0 + binary FFT waterfall server for forkedjtxd.
//
// Binary spectrum frame format (little-endian, 16-byte header + N uint8 bins):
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
  explicit DaemonServer(ForkedJTXEngine * engine, QObject * parent = nullptr);
  ~DaemonServer() override;

  bool listen(QHostAddress const& address, quint16 port);
  void close();

  quint16 server_port() const;
  int client_count() const { return clients_.size(); }

Q_SIGNALS:
  void log_message(QString const& msg);

private Q_SLOTS:
  void on_new_connection();
  void on_text_message(QString const& msg);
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
  void broadcast_notification(QString const& method, QJsonObject const& params);
  void send_rpc_result(QWebSocket * client, QJsonValue const& id, QJsonValue const& result);
  void send_rpc_error(QWebSocket * client, QJsonValue const& id, int code, QString const& message);
  void handle_rpc(QWebSocket * client, QJsonObject const& req);

  ForkedJTXEngine * engine_;
  QWebSocketServer server_;
  // Maps connected client -> subscribed to binary waterfall frames
  QHash<QWebSocket *, bool> clients_;
};

} // namespace forkedjtx

#endif // FORKEDJTX_DAEMON_SERVER_HPP_
