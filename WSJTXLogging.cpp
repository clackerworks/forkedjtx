#include "WSJTXLogging.hpp"
#include "Logger.hpp"

#include <QtGlobal>

namespace
{
  void qt_message_handler (QtMsgType type, QMessageLogContext const& context, QString const& msg)
  {
    Logger::Severity sev = Logger::Severity::info;
    switch (type)
      {
      case QtDebugMsg:    sev = Logger::Severity::debug; break;
      case QtInfoMsg:     sev = Logger::Severity::info; break;
      case QtWarningMsg:  sev = Logger::Severity::warning; break;
      case QtCriticalMsg: sev = Logger::Severity::error; break;
      case QtFatalMsg:    sev = Logger::Severity::fatal; break;
      }
    Logger::write_record (Logger::sys_logger (), sev,
                          context.file, context.line, context.function,
                          msg.toStdString ());
  }
}

WSJTXLogging::WSJTXLogging ()
{
  Logger::init ();
  qInstallMessageHandler (qt_message_handler);
}

WSJTXLogging::~WSJTXLogging ()
{
  qInstallMessageHandler (nullptr);
}
