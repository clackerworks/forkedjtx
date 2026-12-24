#ifndef FORKEDJTX_DAEMON_SERVER_HPP_
#define FORKEDJTX_DAEMON_SERVER_HPP_

#include <QHash>
#include <QHostAddress>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QWebSocketServer>

#include "ForkedJTXEngine.hpp"

class QTcpSocket;
class QWebSocket;

namespace forkedjtx {

// Single-port HTTP + WebSocket JSON-RPC 2.0 + binary FFT waterfall server for forkedjtxd.
//
// Plain HTTP requests serve static Web UI assets (from web_dir_) and GET /api/status.
// WebSocket Upgrade requests are handed directly to QWebSocketServer::handleConnection(),
// so a single port (default 7373, e.g. `ssh -L 7373:127.0.0.1:7373`) serves both UI & WS.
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

  void set_web_dir(QString const& dir) { web_dir_ = dir; }
  QString web_dir() const { return web_dir_; }

  bool listen(QHostAddress const& address, quint16 port);
  void close();

  quint16 server_port() const;
  int client_count() const { return clients_.size(); }

Q_SIGNALS:
  void log_message(QString const& msg);

private Q_SLOTS:
  void on_tcp_connection();
  void on_new_ws_connection();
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
  void handle_http_request(QTcpSocket * sock, QByteArray const& req_data);
  void send_http_response(QTcpSocket * sock, int status_code, QByteArray const& reason,
                          QByteArray const& content_type, QByteArray const& body);
  static QByteArray mime_type_for(QString const& path);

  void broadcast_notification(QString const& method, QJsonObject const& params);
  void send_rpc_result(QWebSocket * client, QJsonValue const& id, QJsonValue const& result);
  void send_rpc_error(QWebSocket * client, QJsonValue const& id, int code, QString const& message);
  void handle_rpc(QWebSocket * client, QJsonObject const& req);

  ForkedJTXEngine * engine_;
  QTcpServer tcp_server_;
  QWebSocketServer ws_server_;
  QString web_dir_;
  // Maps connected client -> subscribed to binary waterfall frames
  QHash<QWebSocket *, bool> clients_;
};

} // namespace forkedjtx

#endif // FORKEDJTX_DAEMON_SERVER_HPP_
