#include "DaemonServer.hpp"

#include <cmath>
#include <cstring>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QtEndian>

namespace forkedjtx {

DaemonServer::DaemonServer(ForkedJTXEngine * engine, QObject * parent)
  : QObject(parent)
  , engine_(engine)
  , server_(this)
{
  server_.setSocketOptions(QLocalServer::UserAccessOption);
  connect(&server_, &QLocalServer::newConnection, this, &DaemonServer::on_new_connection);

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

bool DaemonServer::listen(QString const& socket_path)
{
  socket_path_ = socket_path;
  QLocalServer::removeServer(socket_path_);
  if (!server_.listen(socket_path_)) {
    Q_EMIT log_message(QStringLiteral("UNIX socket listen failed on %1: %2")
                           .arg(socket_path_, server_.errorString()));
    return false;
  }
  Q_EMIT log_message(QStringLiteral("forkedjtxd listening on unix://%1").arg(server_.fullServerName()));
  return true;
}

void DaemonServer::close()
{
  auto sockets = clients_.keys();
  clients_.clear();
  for (auto * s : sockets) {
    s->disconnectFromServer();
    s->deleteLater();
  }
  if (server_.isListening()) {
    server_.close();
  }
  if (!socket_path_.isEmpty()) {
    QLocalServer::removeServer(socket_path_);
    QFile::remove(socket_path_);
  }
}

void DaemonServer::on_new_connection()
{
  while (auto * sock = server_.nextPendingConnection()) {
    clients_.insert(sock, ClientState{});
    connect(sock, &QLocalSocket::readyRead, this, &DaemonServer::on_ready_read);
    connect(sock, &QLocalSocket::disconnected, this, &DaemonServer::on_client_disconnected);
    Q_EMIT log_message(QStringLiteral("Local client connected (total=%1)").arg(clients_.size()));
    if (sock->bytesAvailable() > 0) {
      process_client_data(sock);
    }
  }
}

void DaemonServer::on_client_disconnected()
{
  auto * sock = qobject_cast<QLocalSocket *>(sender());
  if (!sock) return;
  clients_.remove(sock);
  Q_EMIT log_message(QStringLiteral("Local client disconnected (total=%1)").arg(clients_.size()));
  sock->deleteLater();
}

void DaemonServer::on_ready_read()
{
  auto * sock = qobject_cast<QLocalSocket *>(sender());
  if (sock) process_client_data(sock);
}

void DaemonServer::process_client_data(QLocalSocket * sock)
{
  if (!sock || !clients_.contains(sock)) return;

  auto & st = clients_[sock];
  st.rx_buf.append(sock->readAll());

  while (st.rx_buf.size() >= 5) {
    quint32 len = qFromLittleEndian<quint32>(reinterpret_cast<uchar const *>(st.rx_buf.constData()));
    quint8 ftype = static_cast<quint8>(st.rx_buf[4]);
    if (len > kMaxFrameBytes) {
      Q_EMIT log_message(QStringLiteral("Closing client: frame too large (%1 bytes)").arg(len));
      sock->disconnectFromServer();
      return;
    }
    if (static_cast<quint32>(st.rx_buf.size() - 5) < len) {
      break; // wait for complete frame
    }
    QByteArray payload = st.rx_buf.mid(5, static_cast<int>(len));
    st.rx_buf.remove(0, 5 + static_cast<int>(len));

    if (ftype == kFrameJson) {
      QJsonParseError err;
      QJsonDocument doc = QJsonDocument::fromJson(payload, &err);
      if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        send_rpc_error(sock, QJsonValue::Null, -32700, QStringLiteral("Parse error: %1").arg(err.errorString()));
      } else {
        handle_rpc(sock, doc.object());
      }
    }
  }
}

void DaemonServer::send_frame(QLocalSocket * client, quint8 frame_type, QByteArray const& payload)
{
  if (!client || client->state() != QLocalSocket::ConnectedState) return;
  // Avoid unbounded write buffer growth if a client stalls
  if (frame_type == kFrameSpectrum && client->bytesToWrite() > 65536) return;

  char hdr[5];
  qToLittleEndian<quint32>(static_cast<quint32>(payload.size()), reinterpret_cast<uchar *>(hdr));
  hdr[4] = static_cast<char>(frame_type);
  client->write(hdr, 5);
  client->write(payload);
}

void DaemonServer::send_rpc_result(QLocalSocket * client, QJsonValue const& id, QJsonValue const& result)
{
  QJsonObject resp {
    {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
    {QStringLiteral("id"), id},
    {QStringLiteral("result"), result}
  };
  send_frame(client, kFrameJson, QJsonDocument(resp).toJson(QJsonDocument::Compact));
}

void DaemonServer::send_rpc_error(QLocalSocket * client, QJsonValue const& id, int code, QString const& message)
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
  send_frame(client, kFrameJson, QJsonDocument(resp).toJson(QJsonDocument::Compact));
}

void DaemonServer::broadcast_notification(QString const& method, QJsonObject const& params)
{
  if (clients_.isEmpty()) return;
  QJsonObject note {
    {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
    {QStringLiteral("method"), method},
    {QStringLiteral("params"), params}
  };
  QByteArray payload = QJsonDocument(note).toJson(QJsonDocument::Compact);
  for (auto it = clients_.begin(); it != clients_.end(); ++it) {
    send_frame(it.key(), kFrameJson, payload);
  }
}

void DaemonServer::handle_rpc(QLocalSocket * client, QJsonObject const& req)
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
    st.insert(QStringLiteral("version"), QStringLiteral("0.5.0"));
    st.insert(QStringLiteral("transport"), QStringLiteral("unix"));
    st.insert(QStringLiteral("spectrum_subscribed"), clients_.value(client).spectrum_subscribed);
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
    clients_[client].spectrum_subscribed = enable;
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

  for (auto it = clients_.begin(); it != clients_.end(); ++it) {
    if (it.value().spectrum_subscribed) {
      send_frame(it.key(), kFrameSpectrum, frame);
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
