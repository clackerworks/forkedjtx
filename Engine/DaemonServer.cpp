#include "DaemonServer.hpp"

#include <cmath>
#include <cstring>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTcpSocket>
#include <QWebSocket>
#include <QtEndian>

namespace forkedjtx {

DaemonServer::DaemonServer(ForkedJTXEngine * engine, QObject * parent)
  : QObject(parent)
  , engine_(engine)
  , tcp_server_(this)
  , ws_server_(QStringLiteral("forkedjtxd"), QWebSocketServer::NonSecureMode, this)
{
  connect(&tcp_server_, &QTcpServer::newConnection, this, &DaemonServer::on_tcp_connection);
  connect(&ws_server_, &QWebSocketServer::newConnection, this, &DaemonServer::on_new_ws_connection);

  if (engine_) {
    connect(engine_, &ForkedJTXEngine::rig_state_changed, this, &DaemonServer::on_rig_state);
    connect(engine_, &ForkedJTXEngine::rx_level_changed, this, &DaemonServer::on_rx_level);
    connect(engine_, &ForkedJTXEngine::spectrum_frame, this, &DaemonServer::on_spectrum_frame);
    connect(engine_, &ForkedJTXEngine::decode_received, this, &DaemonServer::on_decode);
    connect(engine_, &ForkedJTXEngine::decode_cycle_finished, this, &DaemonServer::on_decode_finished);
    connect(engine_, &ForkedJTXEngine::tx_state_changed, this, &DaemonServer::on_tx_state);
    connect(engine_, &ForkedJTXEngine::status_message, this, &DaemonServer::on_status);
    connect(engine_, &ForkedJTXEngine::error_occurred, this, &DaemonServer::on_error);
  }
}

DaemonServer::~DaemonServer()
{
  close();
}

bool DaemonServer::listen(QHostAddress const& address, quint16 port)
{
  if (!tcp_server_.listen(address, port)) {
    Q_EMIT log_message(QStringLiteral("Listen failed on %1:%2: %3")
                           .arg(address.toString()).arg(port).arg(tcp_server_.errorString()));
    return false;
  }
  Q_EMIT log_message(QStringLiteral("forkedjtxd listening on http://%1:%2 (WebSocket + Web UI, web_dir=%3)")
                         .arg(tcp_server_.serverAddress().toString())
                         .arg(tcp_server_.serverPort())
                         .arg(web_dir_.isEmpty() ? QStringLiteral("<none>") : web_dir_));
  return true;
}

void DaemonServer::close()
{
  auto sockets = clients_.keys();
  clients_.clear();
  for (auto * ws : sockets) {
    ws->close();
    ws->deleteLater();
  }
  if (ws_server_.isListening()) {
    ws_server_.close();
  }
  if (tcp_server_.isListening()) {
    tcp_server_.close();
  }
}

quint16 DaemonServer::server_port() const
{
  return tcp_server_.serverPort();
}

void DaemonServer::on_tcp_connection()
{
  while (auto * sock = tcp_server_.nextPendingConnection()) {
    auto conn = std::make_shared<QMetaObject::Connection>();
    *conn = connect(sock, &QTcpSocket::readyRead, this, [this, sock, conn]() {
      QByteArray head = sock->peek(8192);
      int hdr_end = head.indexOf("\r\n\r\n");
      if (hdr_end < 0) {
        if (head.size() >= 8192) {
          disconnect(*conn);
          send_http_response(sock, 431, "Request Header Fields Too Large", "text/plain", "Headers too large\n");
        }
        return;
      }
      disconnect(*conn);

      QByteArray lower = head.left(hdr_end).toLower();
      if (lower.contains("upgrade: websocket")) {
        // Hand untouched socket buffer directly to QWebSocketServer for RFC 6455 upgrade.
        ws_server_.handleConnection(sock);
        // Trigger readyRead on the socket in case bytes were already buffered before handleConnection attached.
        if (sock->bytesAvailable() > 0) {
          QMetaObject::invokeMethod(sock, "readyRead", Qt::QueuedConnection);
        }
        return;
      }

      QByteArray req = sock->readAll();
      handle_http_request(sock, req);
    });

    connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
  }
}

QByteArray DaemonServer::mime_type_for(QString const& path)
{
  if (path.endsWith(QLatin1String(".html"), Qt::CaseInsensitive)) return "text/html; charset=utf-8";
  if (path.endsWith(QLatin1String(".js"), Qt::CaseInsensitive)) return "application/javascript; charset=utf-8";
  if (path.endsWith(QLatin1String(".css"), Qt::CaseInsensitive)) return "text/css; charset=utf-8";
  if (path.endsWith(QLatin1String(".json"), Qt::CaseInsensitive)) return "application/json; charset=utf-8";
  if (path.endsWith(QLatin1String(".svg"), Qt::CaseInsensitive)) return "image/svg+xml";
  if (path.endsWith(QLatin1String(".png"), Qt::CaseInsensitive)) return "image/png";
  if (path.endsWith(QLatin1String(".ico"), Qt::CaseInsensitive)) return "image/x-icon";
  return "application/octet-stream";
}

void DaemonServer::send_http_response(QTcpSocket * sock, int status_code, QByteArray const& reason,
                                      QByteArray const& content_type, QByteArray const& body)
{
  QByteArray resp;
  resp.append("HTTP/1.1 ");
  resp.append(QByteArray::number(status_code));
  resp.append(' ');
  resp.append(reason);
  resp.append("\r\nContent-Type: ");
  resp.append(content_type);
  resp.append("\r\nContent-Length: ");
  resp.append(QByteArray::number(body.size()));
  resp.append("\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
  resp.append(body);
  sock->write(resp);
  sock->flush();
  sock->disconnectFromHost();
}

void DaemonServer::handle_http_request(QTcpSocket * sock, QByteArray const& req_data)
{
  int line_end = req_data.indexOf("\r\n");
  QByteArray req_line = (line_end > 0) ? req_data.left(line_end) : req_data;
  QList<QByteArray> parts = req_line.split(' ');
  if (parts.size() < 2) {
    send_http_response(sock, 400, "Bad Request", "text/plain", "Bad Request\n");
    return;
  }
  QByteArray method = parts[0];
  QByteArray target = parts[1];
  if (method != "GET" && method != "HEAD") {
    send_http_response(sock, 405, "Method Not Allowed", "text/plain", "Method Not Allowed\n");
    return;
  }

  int qpos = target.indexOf('?');
  if (qpos >= 0) target = target.left(qpos);

  if (target == "/api/status") {
    QJsonObject st = engine_ ? engine_->status_json() : QJsonObject{};
    st.insert(QStringLiteral("clients"), clients_.size());
    st.insert(QStringLiteral("daemon"), QStringLiteral("forkedjtxd"));
    st.insert(QStringLiteral("version"), QStringLiteral("0.4.0"));
    QByteArray body = QJsonDocument(st).toJson(QJsonDocument::Compact);
    send_http_response(sock, 200, "OK", "application/json; charset=utf-8", method == "HEAD" ? QByteArray() : body);
    return;
  }

  if (web_dir_.isEmpty()) {
    send_http_response(sock, 404, "Not Found", "text/plain",
                       "forkedjtxd Web UI directory not configured (pass --web-dir)\n");
    return;
  }

  QString rel = QString::fromUtf8(target);
  if (rel == QLatin1String("/") || rel.isEmpty()) {
    rel = QStringLiteral("/index.html");
  }
  if (rel.contains(QLatin1String("..")) || rel.contains(QChar('\\'))) {
    send_http_response(sock, 403, "Forbidden", "text/plain", "Forbidden\n");
    return;
  }

  QDir base(web_dir_);
  QString full_path = QFileInfo(base.filePath(rel.mid(1))).canonicalFilePath();
  QString base_canon = QFileInfo(web_dir_).canonicalFilePath();
  if (full_path.isEmpty() || !full_path.startsWith(base_canon)) {
    send_http_response(sock, 404, "Not Found", "text/plain", "Not Found\n");
    return;
  }

  QFile f(full_path);
  if (!f.open(QIODevice::ReadOnly)) {
    send_http_response(sock, 404, "Not Found", "text/plain", "Not Found\n");
    return;
  }
  QByteArray body = f.readAll();
  send_http_response(sock, 200, "OK", mime_type_for(full_path), method == "HEAD" ? QByteArray() : body);
}

void DaemonServer::on_new_ws_connection()
{
  while (auto * ws = ws_server_.nextPendingConnection()) {
    clients_.insert(ws, true); // binary spectrum enabled by default
    connect(ws, &QWebSocket::textMessageReceived, this, &DaemonServer::on_text_message);
    connect(ws, &QWebSocket::disconnected, this, &DaemonServer::on_client_disconnected);
    Q_EMIT log_message(QStringLiteral("Client connected: %1:%2 (total=%3)")
                           .arg(ws->peerAddress().toString()).arg(ws->peerPort()).arg(clients_.size()));
  }
}

void DaemonServer::on_client_disconnected()
{
  auto * ws = qobject_cast<QWebSocket *>(sender());
  if (!ws) return;
  clients_.remove(ws);
  Q_EMIT log_message(QStringLiteral("Client disconnected: %1:%2 (total=%3)")
                         .arg(ws->peerAddress().toString()).arg(ws->peerPort()).arg(clients_.size()));
  ws->deleteLater();
}

void DaemonServer::on_text_message(QString const& msg)
{
  auto * ws = qobject_cast<QWebSocket *>(sender());
  if (!ws) return;

  QJsonParseError err;
  QJsonDocument doc = QJsonDocument::fromJson(msg.toUtf8(), &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    send_rpc_error(ws, QJsonValue::Null, -32700, QStringLiteral("Parse error: %1").arg(err.errorString()));
    return;
  }
  handle_rpc(ws, doc.object());
}

void DaemonServer::send_rpc_result(QWebSocket * client, QJsonValue const& id, QJsonValue const& result)
{
  QJsonObject resp {
    {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
    {QStringLiteral("id"), id},
    {QStringLiteral("result"), result}
  };
  client->sendTextMessage(QString::fromUtf8(QJsonDocument(resp).toJson(QJsonDocument::Compact)));
}

void DaemonServer::send_rpc_error(QWebSocket * client, QJsonValue const& id, int code, QString const& message)
{
  QJsonObject errObj {
    {QStringLiteral("code"), code},
    {QStringLiteral("message"), message}
  };
  QJsonObject resp {
    {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
    {QStringLiteral("id"), id},
    {QStringLiteral("error"), errObj}
  };
  client->sendTextMessage(QString::fromUtf8(QJsonDocument(resp).toJson(QJsonDocument::Compact)));
}

void DaemonServer::broadcast_notification(QString const& method, QJsonObject const& params)
{
  if (clients_.isEmpty()) return;
  QJsonObject note {
    {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
    {QStringLiteral("method"), method},
    {QStringLiteral("params"), params}
  };
  QString payload = QString::fromUtf8(QJsonDocument(note).toJson(QJsonDocument::Compact));
  for (auto it = clients_.cbegin(); it != clients_.cend(); ++it) {
    it.key()->sendTextMessage(payload);
  }
}

void DaemonServer::handle_rpc(QWebSocket * client, QJsonObject const& req)
{
  QJsonValue id = req.value(QStringLiteral("id"));
  QString method = req.value(QStringLiteral("method")).toString();
  QJsonObject params = req.value(QStringLiteral("params")).toObject();

  if (method.isEmpty()) {
    send_rpc_error(client, id, -32600, QStringLiteral("Missing 'method'"));
    return;
  }
  if (!engine_) {
    send_rpc_error(client, id, -32603, QStringLiteral("Engine unavailable"));
    return;
  }

  if (method == QLatin1String("ping")) {
    send_rpc_result(client, id, QJsonObject {
      {QStringLiteral("pong"), true},
      {QStringLiteral("utc_ms"), QDateTime::currentMSecsSinceEpoch()}
    });
    return;
  }

  if (method == QLatin1String("get_state")) {
    QJsonObject st = engine_->status_json();
    st.insert(QStringLiteral("clients"), clients_.size());
    st.insert(QStringLiteral("daemon"), QStringLiteral("forkedjtxd"));
    st.insert(QStringLiteral("version"), QStringLiteral("0.4.0"));
    st.insert(QStringLiteral("spectrum_subscribed"), clients_.value(client, true));
    send_rpc_result(client, id, st);
    return;
  }

  if (method == QLatin1String("get_config")) {
    QJsonObject cfg = engine_->config() ? engine_->config()->to_json() : QJsonObject{};
    QJsonArray ins, outs;
    for (auto const& s : engine_->cached_audio_inputs()) ins.append(s);
    for (auto const& s : engine_->cached_audio_outputs()) outs.append(s);
    cfg.insert(QStringLiteral("audio_inputs"), ins);
    cfg.insert(QStringLiteral("audio_outputs"), outs);
    send_rpc_result(client, id, cfg);
    return;
  }

  if (method == QLatin1String("set_config")) {
    if (!engine_->config()) {
      send_rpc_error(client, id, -32603, QStringLiteral("Config unavailable"));
      return;
    }
    QString err;
    if (!engine_->config()->apply_json(params, &err)) {
      send_rpc_error(client, id, -32602, err.isEmpty() ? QStringLiteral("Invalid config patch") : err);
      return;
    }
    if (params.value(QStringLiteral("save")).toBool(false)) {
      engine_->config()->save();
    }
    send_rpc_result(client, id, engine_->config()->to_json());
    return;
  }

  if (method == QLatin1String("get_decodes")) {
    int limit = params.value(QStringLiteral("limit")).toInt(100);
    send_rpc_result(client, id, QJsonObject {
      {QStringLiteral("decodes"), engine_->recent_decodes_json(limit)}
    });
    return;
  }

  if (method == QLatin1String("engine.start")) {
    bool ok = engine_->start();
    send_rpc_result(client, id, QJsonObject {{QStringLiteral("running"), ok}});
    return;
  }

  if (method == QLatin1String("engine.stop")) {
    engine_->stop();
    send_rpc_result(client, id, QJsonObject {{QStringLiteral("running"), false}});
    return;
  }

  if (method == QLatin1String("engine.set_mode")) {
    QString mode = params.value(QStringLiteral("mode")).toString();
    if (mode.isEmpty()) {
      send_rpc_error(client, id, -32602, QStringLiteral("Missing 'mode'"));
      return;
    }
    engine_->set_mode_name(mode);
    QJsonObject res {
      {QStringLiteral("mode"), engine_->mode_name()},
      {QStringLiteral("tr_period"), engine_->tr_period()}
    };
    send_rpc_result(client, id, res);
    broadcast_notification(QStringLiteral("event.mode_changed"), res);
    return;
  }

  if (method == QLatin1String("engine.set_depth")) {
    int depth = params.value(QStringLiteral("depth")).toInt(3);
    engine_->set_decode_depth(depth);
    send_rpc_result(client, id, QJsonObject {{QStringLiteral("decode_depth"), engine_->decode_depth()}});
    return;
  }

  if (method == QLatin1String("engine.set_rx_tx_freq")) {
    int rx_hz = params.value(QStringLiteral("rx_hz")).toInt(1500);
    int tx_hz = params.value(QStringLiteral("tx_hz")).toInt(rx_hz);
    engine_->set_rx_tx_freq(rx_hz, tx_hz);
    send_rpc_result(client, id, QJsonObject {
      {QStringLiteral("rx_freq_hz"), rx_hz},
      {QStringLiteral("tx_freq_hz"), tx_hz}
    });
    return;
  }

  if (method == QLatin1String("rig.set_freq")) {
    qint64 hz = static_cast<qint64>(params.value(QStringLiteral("freq_hz")).toDouble(0.0));
    if (hz <= 0) {
      send_rpc_error(client, id, -32602, QStringLiteral("Invalid 'freq_hz'"));
      return;
    }
    engine_->set_dial_frequency(static_cast<Radio::Frequency>(hz));
    send_rpc_result(client, id, QJsonObject {{QStringLiteral("freq_hz"), hz}});
    return;
  }

  if (method == QLatin1String("rig.set_ptt")) {
    bool on = params.value(QStringLiteral("ptt")).toBool(false);
    engine_->set_ptt(on);
    send_rpc_result(client, id, QJsonObject {{QStringLiteral("ptt"), on}});
    return;
  }

  if (method == QLatin1String("tx.tune")) {
    bool enable = params.value(QStringLiteral("enable")).toBool(false);
    double audio_hz = params.value(QStringLiteral("audio_hz")).toDouble(1500.0);
    if (enable) {
      engine_->start_tune(audio_hz);
    } else {
      engine_->stop_tune();
    }
    send_rpc_result(client, id, QJsonObject {{QStringLiteral("transmitting"), engine_->is_transmitting()}});
    return;
  }

  if (method == QLatin1String("tx.halt")) {
    engine_->stop_tune();
    engine_->set_ptt(false);
    send_rpc_result(client, id, QJsonObject {{QStringLiteral("transmitting"), engine_->is_transmitting()}});
    return;
  }

  if (method == QLatin1String("spectrum.subscribe")) {
    bool enable = params.value(QStringLiteral("enable")).toBool(true);
    clients_[client] = enable;
    send_rpc_result(client, id, QJsonObject {{QStringLiteral("subscribed"), enable}});
    return;
  }

  send_rpc_error(client, id, -32601, QStringLiteral("Unknown method: %1").arg(method));
}

void DaemonServer::on_rig_state(Transceiver::TransceiverState const& state)
{
  broadcast_notification(QStringLiteral("event.rig_state"), QJsonObject {
    {QStringLiteral("online"), state.online()},
    {QStringLiteral("freq_hz"), static_cast<qint64>(state.frequency())},
    {QStringLiteral("ptt"), state.ptt()}
  });
}

void DaemonServer::on_rx_level(double db)
{
  broadcast_notification(QStringLiteral("event.rx_level"), QJsonObject {
    {QStringLiteral("db"), std::round(db * 10.0) / 10.0}
  });
}

void DaemonServer::on_spectrum_frame(QByteArray const& bins_u8, float df_hz, float min_db, float max_db)
{
  if (clients_.isEmpty()) return;

  quint16 version = qToLittleEndian<quint16>(1);
  quint16 bin_count = qToLittleEndian<quint16>(static_cast<quint16>(bins_u8.size()));
  qint16 min_x10 = qToLittleEndian<qint16>(static_cast<qint16>(std::lround(min_db * 10.0f)));
  qint16 max_x10 = qToLittleEndian<qint16>(static_cast<qint16>(std::lround(max_db * 10.0f)));

  QByteArray frame;
  frame.resize(16 + bins_u8.size());
  char * dst = frame.data();
  std::memcpy(dst + 0, "FJXS", 4);
  std::memcpy(dst + 4, &version, 2);
  std::memcpy(dst + 6, &bin_count, 2);
  std::memcpy(dst + 8, &df_hz, 4);
  std::memcpy(dst + 12, &min_x10, 2);
  std::memcpy(dst + 14, &max_x10, 2);
  std::memcpy(dst + 16, bins_u8.constData(), static_cast<size_t>(bins_u8.size()));

  for (auto it = clients_.cbegin(); it != clients_.cend(); ++it) {
    if (it.value()) {
      it.key()->sendBinaryMessage(frame);
    }
  }
}

void DaemonServer::on_decode(DecodedMessage const& msg)
{
  broadcast_notification(QStringLiteral("event.decode"), msg.to_json());
}

void DaemonServer::on_decode_finished(int total_in_period)
{
  broadcast_notification(QStringLiteral("event.decode_finished"), QJsonObject {
    {QStringLiteral("total_in_period"), total_in_period}
  });
}

void DaemonServer::on_tx_state(bool transmitting)
{
  broadcast_notification(QStringLiteral("event.tx_state"), QJsonObject {
    {QStringLiteral("transmitting"), transmitting}
  });
}

void DaemonServer::on_status(QString const& msg)
{
  broadcast_notification(QStringLiteral("event.status"), QJsonObject {
    {QStringLiteral("message"), msg}
  });
}

void DaemonServer::on_error(QString const& err)
{
  broadcast_notification(QStringLiteral("event.error"), QJsonObject {
    {QStringLiteral("message"), err}
  });
}

} // namespace forkedjtx
