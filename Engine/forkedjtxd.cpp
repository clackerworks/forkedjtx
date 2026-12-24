#include <csignal>
#include <boost/log/core.hpp>
#include <boost/log/trivial.hpp>
#include <boost/log/expressions.hpp>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QSettings>
#include <QTextStream>

#include "DaemonServer.hpp"
#include "EngineConfig.hpp"
#include "ForkedJTXEngine.hpp"
#include "Radio.hpp"
#include "Transceiver/Transceiver.hpp"
#include "Transceiver/TransceiverFactory.hpp"

static QCoreApplication * g_app = nullptr;
static void handle_signal(int)
{
  if (g_app) QMetaObject::invokeMethod(g_app, "quit", Qt::QueuedConnection);
}

static void register_metatypes()
{
  Radio::register_types();
  qRegisterMetaType<Transceiver::TransceiverState>("Transceiver::TransceiverState");
  qRegisterMetaType<Transceiver::MODE>("Transceiver::MODE");
  qRegisterMetaType<TransceiverFactory::DataBits>("TransceiverFactory::DataBits");
  qRegisterMetaType<TransceiverFactory::StopBits>("TransceiverFactory::StopBits");
  qRegisterMetaType<TransceiverFactory::Handshake>("TransceiverFactory::Handshake");
  qRegisterMetaType<TransceiverFactory::PTTMethod>("TransceiverFactory::PTTMethod");
  qRegisterMetaType<TransceiverFactory::TXAudioSource>("TransceiverFactory::TXAudioSource");
  qRegisterMetaType<TransceiverFactory::SplitMode>("TransceiverFactory::SplitMode");
  qRegisterMetaTypeStreamOperators<TransceiverFactory::DataBits>("TransceiverFactory::DataBits");
  qRegisterMetaTypeStreamOperators<TransceiverFactory::StopBits>("TransceiverFactory::StopBits");
  qRegisterMetaTypeStreamOperators<TransceiverFactory::Handshake>("TransceiverFactory::Handshake");
  qRegisterMetaTypeStreamOperators<TransceiverFactory::PTTMethod>("TransceiverFactory::PTTMethod");
  qRegisterMetaTypeStreamOperators<TransceiverFactory::TXAudioSource>("TransceiverFactory::TXAudioSource");
  qRegisterMetaTypeStreamOperators<TransceiverFactory::SplitMode>("TransceiverFactory::SplitMode");
}

static QString find_web_dir(QString const& explicit_dir)
{
  if (!explicit_dir.isEmpty() && QFileInfo(explicit_dir).isDir()) {
    return QFileInfo(explicit_dir).canonicalFilePath();
  }
  QStringList candidates {
    QCoreApplication::applicationDirPath() + QStringLiteral("/web"),
    QCoreApplication::applicationDirPath() + QStringLiteral("/../web"),
    QDir::currentPath() + QStringLiteral("/web"),
    QDir::homePath() + QStringLiteral("/src/forkedjtx/web")
  };
  for (auto const& c : candidates) {
    if (QFileInfo(c + QStringLiteral("/index.html")).isFile()) {
      return QFileInfo(c).canonicalFilePath();
    }
  }
  return QString();
}

int main(int argc, char *argv[])
{
  QCoreApplication app(argc, argv);
  g_app = &app;
  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);

  app.setApplicationName(QStringLiteral("forkedjtxd"));
  app.setApplicationVersion(QStringLiteral("0.4.0"));
  register_metatypes();

  QCommandLineParser parser;
  parser.setApplicationDescription(
      QStringLiteral("Headless weak-signal digital-mode daemon (HTTP Web UI + WebSocket JSON-RPC + binary FFT waterfall)"));
  parser.addHelpOption();
  parser.addVersionOption();

  QCommandLineOption bindOpt(QStringList() << "b" << "bind",
      QStringLiteral("Bind address (default: 0.0.0.0)"), QStringLiteral("addr"), QStringLiteral("0.0.0.0"));
  QCommandLineOption portOpt(QStringList() << "p" << "port",
      QStringLiteral("HTTP + WebSocket port (default: 7373)"), QStringLiteral("port"), QStringLiteral("7373"));
  QCommandLineOption webOpt(QStringLiteral("web-dir"),
      QStringLiteral("Static Web UI directory (auto-detected if omitted)"), QStringLiteral("path"));
  QCommandLineOption cfgOpt(QStringList() << "c" << "config",
      QStringLiteral("INI config path"), QStringLiteral("path"),
      QDir::homePath() + QStringLiteral("/.config/WSJT-X.ini"));
  QCommandLineOption modeOpt(QStringList() << "m" << "mode",
      QStringLiteral("Initial mode: FT8, FT4, or WSPR (default: FT8)"), QStringLiteral("mode"), QStringLiteral("FT8"));
  QCommandLineOption depthOpt(QStringLiteral("depth"),
      QStringLiteral("Decode depth: 1=Fast, 2=Normal, 3=Deep (default: 3)"), QStringLiteral("1-3"), QStringLiteral("3"));
  QCommandLineOption freqOpt(QStringList() << "f" << "freq",
      QStringLiteral("Initial dial frequency in Hz (optional)"), QStringLiteral("hz"));
  QCommandLineOption jt9Opt(QStringLiteral("jt9"),
      QStringLiteral("Path to jt9 decoder binary"), QStringLiteral("path"));
  QCommandLineOption wsprdOpt(QStringLiteral("wsprd"),
      QStringLiteral("Path to wsprd decoder binary"), QStringLiteral("path"));
  QCommandLineOption noRigOpt(QStringLiteral("no-rig"),
      QStringLiteral("Disable CAT rig control"));
  QCommandLineOption noAutostartOpt(QStringLiteral("no-autostart"),
      QStringLiteral("Start daemon without starting RX engine automatically"));
  QCommandLineOption verboseOpt(QStringLiteral("verbose"),
      QStringLiteral("Enable verbose Hamlib/Boost trace logging"));

  parser.addOption(bindOpt);
  parser.addOption(portOpt);
  parser.addOption(webOpt);
  parser.addOption(cfgOpt);
  parser.addOption(modeOpt);
  parser.addOption(depthOpt);
  parser.addOption(freqOpt);
  parser.addOption(jt9Opt);
  parser.addOption(wsprdOpt);
  parser.addOption(noRigOpt);
  parser.addOption(noAutostartOpt);
  parser.addOption(verboseOpt);
  parser.process(app);

  QTextStream err(stderr);
  if (!parser.isSet(verboseOpt)) {
    boost::log::core::get()->set_filter(boost::log::trivial::severity >= boost::log::trivial::warning);
  }

  QSettings settings(parser.value(cfgOpt), QSettings::IniFormat);
  forkedjtx::EngineConfig config(&settings);
  config.load();

  forkedjtx::ForkedJTXEngine engine(&config);
  engine.set_mode_name(parser.value(modeOpt));
  engine.set_decode_depth(parser.value(depthOpt).toInt());
  if (parser.isSet(jt9Opt)) engine.set_jt9_path(parser.value(jt9Opt));
  if (parser.isSet(wsprdOpt)) engine.set_wsprd_path(parser.value(wsprdOpt));
  if (parser.isSet(noRigOpt)) engine.set_use_rig(false);

  bool freq_applied = false;
  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::rig_state_changed, &app, [&](Transceiver::TransceiverState const& st) {
    if (st.online() && !freq_applied && parser.isSet(freqOpt)) {
      freq_applied = true;
      engine.set_dial_frequency(parser.value(freqOpt).toULongLong());
    }
  });
  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::status_message, &app, [&](QString const& m) {
    err << "[engine] " << m << Qt::endl;
  });
  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::error_occurred, &app, [&](QString const& e) {
    err << "[error] " << e << Qt::endl;
  });
  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::decode_received, &app, [&](forkedjtx::DecodedMessage const& d) {
    err << "[decode] " << d.raw << Qt::endl;
  });

  forkedjtx::DaemonServer daemon(&engine);
  daemon.set_web_dir(find_web_dir(parser.value(webOpt)));
  QObject::connect(&daemon, &forkedjtx::DaemonServer::log_message, &app, [&](QString const& m) {
    err << "[daemon] " << m << Qt::endl;
  });

  QHostAddress bind_addr(parser.value(bindOpt));
  quint16 port = static_cast<quint16>(parser.value(portOpt).toUInt());
  if (!daemon.listen(bind_addr, port)) {
    return 1;
  }

  if (!parser.isSet(noAutostartOpt)) {
    if (!engine.start()) {
      err << "[error] Engine autostart failed" << Qt::endl;
      return 1;
    }
  }

  int rc = app.exec();
  daemon.close();
  engine.stop();
  return rc;
}
