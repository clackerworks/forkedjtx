#include <csignal>
#include <boost/log/core.hpp>
#include <boost/log/trivial.hpp>
#include <boost/log/expressions.hpp>
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QJsonDocument>
#include <QSettings>
#include <QTextStream>
#include <QTimer>

#include "EngineConfig.hpp"
#include "ForkedJTXEngine.hpp"
#include "Radio.hpp"
#include "Transceiver/Transceiver.hpp"
#include "Transceiver/TransceiverFactory.hpp"

static QCoreApplication * g_app = nullptr;
static void handle_sigint(int)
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

int main(int argc, char *argv[])
{
  QCoreApplication app(argc, argv);
  g_app = &app;
  std::signal(SIGINT, handle_sigint);
  std::signal(SIGTERM, handle_sigint);

  app.setApplicationName(QStringLiteral("forkedjtx-rx"));
  app.setApplicationVersion(QStringLiteral("0.2.0"));
  register_metatypes();

  QCommandLineParser parser;
  parser.setApplicationDescription(QStringLiteral("Headless FT8/FT4 receiver/decoder powered by ForkedJTXEngine"));
  parser.addHelpOption();
  parser.addVersionOption();

  QCommandLineOption cfgOpt(QStringList() << "c" << "config",
      QStringLiteral("INI config path"), QStringLiteral("path"),
      QDir::homePath() + QStringLiteral("/.config/WSJT-X.ini"));
  QCommandLineOption modeOpt(QStringList() << "m" << "mode",
      QStringLiteral("Mode: FT8, FT4, or WSPR (default: FT8)"), QStringLiteral("mode"), QStringLiteral("FT8"));
  QCommandLineOption depthOpt(QStringLiteral("depth"),
      QStringLiteral("Decode depth: 1=Fast, 2=Normal, 3=Deep (default: 3)"), QStringLiteral("1-3"), QStringLiteral("3"));
  QCommandLineOption jt9Opt(QStringLiteral("jt9"),
      QStringLiteral("Path to jt9 decoder binary"), QStringLiteral("path"));
  QCommandLineOption wsprdOpt(QStringLiteral("wsprd"),
      QStringLiteral("Path to wsprd decoder binary"), QStringLiteral("path"));
  QCommandLineOption freqOpt(QStringList() << "f" << "freq",
      QStringLiteral("Dial frequency in Hz (optional; leaves rig as-is if omitted)"), QStringLiteral("hz"));
  QCommandLineOption durationOpt(QStringList() << "d" << "duration",
      QStringLiteral("Run for N seconds then exit (0 = run until Ctrl-C)"), QStringLiteral("seconds"), QStringLiteral("0"));
  QCommandLineOption jsonOpt(QStringLiteral("json"),
      QStringLiteral("Emit newline-delimited JSON events"));
  QCommandLineOption verboseOpt(QStringLiteral("verbose"), QStringLiteral("Enable verbose Hamlib/Boost trace logging"));
  QCommandLineOption noRigOpt(QStringLiteral("no-rig"),
      QStringLiteral("Disable CAT rig control (audio capture + decode only)"));

  parser.addOption(cfgOpt);
  parser.addOption(modeOpt);
  parser.addOption(depthOpt);
  parser.addOption(jt9Opt);
  parser.addOption(wsprdOpt);
  parser.addOption(freqOpt);
  parser.addOption(durationOpt);
  parser.addOption(jsonOpt);
  parser.addOption(verboseOpt);
  parser.addOption(noRigOpt);
  parser.process(app);

  QTextStream out(stdout);
  QTextStream err(stderr);
  bool json_mode = parser.isSet(jsonOpt);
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

  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::status_message, &app, [&](QString const& m) {
    err << "[status] " << m << Qt::endl;
  });
  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::error_occurred, &app, [&](QString const& e) {
    err << "[error] " << e << Qt::endl;
  });

  bool freq_applied = false;
  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::rig_state_changed, &app, [&](Transceiver::TransceiverState const& st) {
    if (st.online() && !freq_applied && parser.isSet(freqOpt)) {
      freq_applied = true;
      engine.set_dial_frequency(parser.value(freqOpt).toULongLong());
    }
    if (json_mode) {
      QJsonObject ev {
        {QStringLiteral("event"), QStringLiteral("rig_state")},
        {QStringLiteral("online"), st.online()},
        {QStringLiteral("freq_hz"), static_cast<qint64>(st.frequency())},
        {QStringLiteral("ptt"), st.ptt()}
      };
      out << QString::fromUtf8(QJsonDocument(ev).toJson(QJsonDocument::Compact)) << Qt::endl;
    } else {
      err << "[rig] online=" << st.online() << " freq=" << st.frequency() << " ptt=" << st.ptt() << Qt::endl;
    }
  });

  int level_tick = 0;
  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::rx_level_changed, &app, [&](double db) {
    if ((++level_tick == 1 || level_tick % 10 == 0) && !json_mode) {
      err << "[rx] level=" << QString::number(db, 'f', 1) << " dB" << Qt::endl;
    }
  });

  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::decode_received, &app, [&](forkedjtx::DecodedMessage const& msg) {
    if (json_mode) {
      QJsonObject ev = msg.to_json();
      ev.insert(QStringLiteral("event"), QStringLiteral("decode"));
      out << QString::fromUtf8(QJsonDocument(ev).toJson(QJsonDocument::Compact)) << Qt::endl;
    } else {
      out << msg.raw << Qt::endl;
    }
    out.flush();
  });

  QObject::connect(&engine, &forkedjtx::ForkedJTXEngine::decode_cycle_finished, &app, [&](int total) {
    if (json_mode) {
      QJsonObject ev {
        {QStringLiteral("event"), QStringLiteral("decode_finished")},
        {QStringLiteral("total_in_period"), total}
      };
      out << QString::fromUtf8(QJsonDocument(ev).toJson(QJsonDocument::Compact)) << Qt::endl;
    } else {
      err << "[decode] cycle finished (total in period: " << total << ")" << Qt::endl;
    }
  });

  int dur = parser.value(durationOpt).toInt();
  if (dur > 0) {
    QTimer::singleShot(dur * 1000, &app, &QCoreApplication::quit);
  }

  if (!engine.start()) {
    return 1;
  }

  int rc = app.exec();
  engine.stop();
  return rc;
}
