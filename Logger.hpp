#ifndef LOGGER_HPP__
#define LOGGER_HPP__

#include <iosfwd>
#include <sstream>
#include <string>

namespace Logger
{
  enum class Severity
  {
    trace = 0,
    debug,
    info,
    warning,
    error,
    fatal
  };

  struct ChannelLogger
  {
    std::string channel;
    explicit ChannelLogger (std::string ch = "SYSLOG") : channel (std::move (ch)) {}
  };

  // Global channel loggers (replacement for BOOST_LOG_GLOBAL_LOGGER)
  ChannelLogger& sys_logger ();
  ChannelLogger& data_logger ();

  // Severity filtering (default: info; set to trace for verbose debugging)
  void set_min_severity (Severity level);
  Severity min_severity ();
  bool is_enabled (Severity level);

  // Write a formatted line (thread-safe)
  void write_record (ChannelLogger const& logger, Severity level,
                     char const * file, int line, char const * func,
                     std::string const& message);

  // Legacy compatibility entry points
  void init ();
  void init_from_config (std::wistream& config_stream);
  void disable ();
  void add_data_file_log (std::wstring const& log_file_name);

  class RecordStream
  {
  public:
    RecordStream (ChannelLogger const& logger, Severity level,
                  char const * file = nullptr, int line = 0, char const * func = nullptr)
      : logger_ (logger), level_ (level), file_ (file), line_ (line), func_ (func)
    {}
    ~RecordStream ()
    {
      write_record (logger_, level_, file_, line_, func_, oss_.str ());
    }
    template <typename T>
    RecordStream& operator<< (T const& v)
    {
      oss_ << v;
      return *this;
    }
    RecordStream& operator<< (std::ostream& (*manip)(std::ostream&))
    {
      oss_ << manip;
      return *this;
    }

  private:
    ChannelLogger const& logger_;
    Severity level_;
    char const * file_;
    int line_;
    char const * func_;
    std::ostringstream oss_;
  };
}

#define LOG_SEV(LOGGER, LEVEL)                                                \
  if (!::Logger::is_enabled (LEVEL)) {} else                                  \
    ::Logger::RecordStream ((LOGGER), (LEVEL))

#define LOG_LOG_LOCATION(LOGGER, LEVEL, ARG)                                  \
  do {                                                                        \
    if (::Logger::is_enabled (::Logger::Severity::LEVEL)) {                   \
      ::Logger::RecordStream ((LOGGER), ::Logger::Severity::LEVEL,            \
                              __FILE__, __LINE__, __FUNCTION__) << ARG;       \
    }                                                                         \
  } while (false)

/// System Log macros.
/// TRACE < DEBUG < INFO < WARN < ERROR < FATAL
#define LOG_TRACE(ARG) LOG_LOG_LOCATION (::Logger::sys_logger (), trace, ARG)
#define LOG_DEBUG(ARG) LOG_LOG_LOCATION (::Logger::sys_logger (), debug, ARG)
#define LOG_INFO(ARG)  LOG_LOG_LOCATION (::Logger::sys_logger (), info, ARG)
#define LOG_WARN(ARG)  LOG_LOG_LOCATION (::Logger::sys_logger (), warning, ARG)
#define LOG_ERROR(ARG) LOG_LOG_LOCATION (::Logger::sys_logger (), error, ARG)
#define LOG_FATAL(ARG) LOG_LOG_LOCATION (::Logger::sys_logger (), fatal, ARG)

/// Data Log macros. Does not include LINE, FILE, FUNCTION.
#define LOG_DATA_TRACE(ARG) do { if (::Logger::is_enabled (::Logger::Severity::trace))   ::Logger::RecordStream (::Logger::data_logger (), ::Logger::Severity::trace)   << ARG; } while (false)
#define LOG_DATA_DEBUG(ARG) do { if (::Logger::is_enabled (::Logger::Severity::debug))   ::Logger::RecordStream (::Logger::data_logger (), ::Logger::Severity::debug)   << ARG; } while (false)
#define LOG_DATA_INFO(ARG)  do { if (::Logger::is_enabled (::Logger::Severity::info))    ::Logger::RecordStream (::Logger::data_logger (), ::Logger::Severity::info)    << ARG; } while (false)
#define LOG_DATA_WARN(ARG)  do { if (::Logger::is_enabled (::Logger::Severity::warning)) ::Logger::RecordStream (::Logger::data_logger (), ::Logger::Severity::warning) << ARG; } while (false)
#define LOG_DATA_ERROR(ARG) do { if (::Logger::is_enabled (::Logger::Severity::error))   ::Logger::RecordStream (::Logger::data_logger (), ::Logger::Severity::error)   << ARG; } while (false)
#define LOG_DATA_FATAL(ARG) do { if (::Logger::is_enabled (::Logger::Severity::fatal))   ::Logger::RecordStream (::Logger::data_logger (), ::Logger::Severity::fatal)   << ARG; } while (false)

#endif
