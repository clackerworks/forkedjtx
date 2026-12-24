#include "Logger.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>

namespace Logger
{
  namespace
  {
    std::atomic<int> g_min_severity {static_cast<int> (Severity::info)};
    std::atomic<bool> g_disabled {false};
    std::mutex g_log_mutex;
    std::ofstream g_data_file;

    char const * severity_tag (Severity level)
    {
      switch (level)
        {
        case Severity::trace:   return "trace";
        case Severity::debug:   return "debug";
        case Severity::info:    return "info";
        case Severity::warning: return "warning";
        case Severity::error:   return "error";
        case Severity::fatal:   return "fatal";
        }
      return "info";
    }
  }

  ChannelLogger& sys_logger ()
  {
    static ChannelLogger instance ("SYSLOG");
    return instance;
  }

  ChannelLogger& data_logger ()
  {
    static ChannelLogger instance ("DATALOG");
    return instance;
  }

  void set_min_severity (Severity level)
  {
    g_disabled.store (false, std::memory_order_relaxed);
    g_min_severity.store (static_cast<int> (level), std::memory_order_relaxed);
  }

  Severity min_severity ()
  {
    return static_cast<Severity> (g_min_severity.load (std::memory_order_relaxed));
  }

  bool is_enabled (Severity level)
  {
    if (g_disabled.load (std::memory_order_relaxed)) return false;
    return static_cast<int> (level) >= g_min_severity.load (std::memory_order_relaxed);
  }

  void write_record (ChannelLogger const& logger, Severity level,
                     char const * /*file*/, int /*line*/, char const * /*func*/,
                     std::string const& message)
  {
    if (!is_enabled (level)) return;

    auto now = std::chrono::system_clock::now ();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (now.time_since_epoch ()) % 1000;
    std::time_t tt = std::chrono::system_clock::to_time_t (now);
    std::tm tm_buf {};
    gmtime_r (&tt, &tm_buf);

    char ts[32];
    std::snprintf (ts, sizeof (ts), "%02d:%02d:%02d.%03d",
                   tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                   static_cast<int> (ms.count ()));

    std::lock_guard<std::mutex> lock (g_log_mutex);
    if (logger.channel == "DATALOG" && g_data_file.is_open () && level >= Severity::info)
      {
        g_data_file << ts << " [" << severity_tag (level) << "] " << message << '\n';
        g_data_file.flush ();
      }
    std::fprintf (stderr, "[%s] [%s] [%s] %s\n",
                  ts, severity_tag (level), logger.channel.c_str (), message.c_str ());
    std::fflush (stderr);
  }

  void init ()
  {
    g_disabled.store (false, std::memory_order_relaxed);
  }

  void init_from_config (std::wistream& /*config_stream*/)
  {
    init ();
  }

  void disable ()
  {
    g_disabled.store (true, std::memory_order_relaxed);
  }

  void add_data_file_log (std::wstring const& log_file_name)
  {
    std::string path (log_file_name.begin (), log_file_name.end ());
    std::lock_guard<std::mutex> lock (g_log_mutex);
    g_data_file.close ();
    g_data_file.open (path, std::ios::out | std::ios::app);
  }
}
