#include <QCoreApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QJsonDocument>
#include <QSettings>
#include <QTextStream>
#include <QTimer>

#include "EngineConfig.hpp"
#include "RigController.hpp"
#include "Radio.hpp"
#include "Transceiver/Transceiver.hpp"
#include "Transceiver/TransceiverFactory.hpp"

static void register_engine_metatypes()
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
  app.setApplicationName(QStringLiteral("forkedjtx-rig-probe"));
  app.setApplicationVersion(QStringLiteral("0.1.0"));

  register_engine_metatypes();

  QCommandLineParser parser;
  parser.setApplicationDescription(QStringLiteral("Headless Phase 1 rig/audio probe for forkedjtx (zero QtWidgets)"));
  parser.addHelpOption();
  parser.addVersionOption();

  QCommandLineOption cfgOpt(QStringList() << "c" << "config",
      QStringLiteral("Path to INI settings file (default: ~/.config/WSJT-X.ini)"),
      QStringLiteral("path"),
      QDir::homePath() + QStringLiteral("/.config/WSJT-X.ini"));
  QCommandLineOption listAudioOpt(QStringLiteral("list-audio"),
      QStringLiteral("List ALSA/QtMultimedia audio input and output devices and exit"));
  QCommandLineOption noRigOpt(QStringLiteral("no-rig"),
      QStringLiteral("Only print loaded config JSON and exit without opening the rig"));
  QCommandLineOption pttOpt(QStringLiteral("ptt-test"),
      QStringLiteral("Key CAT PTT for N seconds (zero audio) after rig comes online"),
      QStringLiteral("seconds"),
      QStringLiteral("0"));

  parser.addOption(cfgOpt);
  parser.addOption(listAudioOpt);
  parser.addOption(noRigOpt);
  parser.addOption(pttOpt);
  parser.process(app);

  QTextStream out(stdout);
  QTextStream err(stderr);

  QSettings settings(parser.value(cfgOpt), QSettings::IniFormat);
  forkedjtx::EngineConfig config(&settings);
  config.load();

  out << "=== EngineConfig JSON ===" << Qt::endl;
  out << QString::fromUtf8(QJsonDocument(config.to_json()).toJson(QJsonDocument::Indented));
  out.flush();

  if (parser.isSet(listAudioOpt)) {
    out << "=== Audio Inputs ===" << Qt::endl;
    for (auto const& d : forkedjtx::EngineConfig::available_audio_devices(QAudio::AudioInput)) {
      out << "  " << d << Qt::endl;
    }
    out << "=== Audio Outputs ===" << Qt::endl;
    for (auto const& d : forkedjtx::EngineConfig::available_audio_devices(QAudio::AudioOutput)) {
      out << "  " << d << Qt::endl;
    }
    return 0;
  }

  if (parser.isSet(noRigOpt)) {
    return 0;
  }

  int pttSeconds = parser.value(pttOpt).toInt();
  bool pttStarted = false;

  forkedjtx::RigController rig(&config);

  QObject::connect(&rig, &forkedjtx::RigController::rig_failure, &app, [&](QString const& reason) {
    err << "RIG FAILURE: " << reason << Qt::endl;
    app.exit(1);
  });

  QObject::connect(&rig, &forkedjtx::RigController::rig_update, &app, [&](Transceiver::TransceiverState const& st) {
    out << "RIG UPDATE: online=" << (st.online() ? "true" : "false")
        << " freq=" << st.frequency()
        << " mode=" << st.mode()
        << " split=" << (st.split() ? "true" : "false")
        << " ptt=" << (st.ptt() ? "true" : "false")
        << Qt::endl;
    out.flush();

    if (st.online() && pttSeconds > 0 && !pttStarted) {
      pttStarted = true;
      out << "Keying PTT ON for " << pttSeconds << "s..." << Qt::endl;
      out.flush();
      rig.set_ptt(true);
      QTimer::singleShot(pttSeconds * 1000, &app, [&]() {
        out << "Keying PTT OFF..." << Qt::endl;
        out.flush();
        rig.set_ptt(false);
        QTimer::singleShot(400, &app, [&]() {
          rig.close();
          app.quit();
        });
      });
    } else if (st.online() && pttSeconds <= 0) {
      rig.close();
      app.quit();
    }
  });

  // Safety timeout
  QTimer::singleShot((pttSeconds + 15) * 1000, &app, [&]() {
    err << "Timed out waiting for rig update." << Qt::endl;
    rig.close();
    app.exit(2);
  });

  if (!rig.open(true)) {
    err << "Failed to initiate rig open." << Qt::endl;
    return 1;
  }

  return app.exec();
}
