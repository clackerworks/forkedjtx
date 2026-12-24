#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <getopt.h>
#include <iostream>
#include <string>

#include "Engine/DaemonServer.hpp"
#include "Engine/EngineConfig.hpp"
#include "Engine/ForkedJTXEngine.hpp"


namespace {

forkedjtx::DaemonServer * g_daemon = nullptr;

void handle_signal(int)
{
  if (g_daemon) {
    g_daemon->request_stop();
  }
}

void print_usage(char const * prog)
{
  std::cout
      << "Usage: " << prog << " [options]\n"
      << "  -c, --config <path>   Path to INI settings file (default: ~/.config/WSJT-X.ini)\n"
      << "      --socket <path>   UNIX domain socket path (default: /tmp/forkedjtxd.sock)\n"
      << "  -m, --mode <mode>     Initial mode: FT8, FT4, or WSPR (default: FT8)\n"
      << "  -d, --depth <1..3>    Decode depth 1=Fast 2=Normal 3=Deep (default: 3)\n"
      << "  -f, --freq <hz>       Tune rig to frequency in Hz on startup\n"
      << "      --jt9 <path>      Explicit path to jt9 decoder binary\n"
      << "      --wsprd <path>    Explicit path to wsprd decoder binary\n"
      << "      --no-rig          Disable Hamlib CAT rig control\n"
      << "  -v, --version         Print version and exit\n"
      << "  -h, --help            Show this help message\n";
}

} // namespace

int main(int argc, char *argv[])
{
  std::string cfg_path = forkedjtx::EngineConfig::default_ini_path();
  std::string socket_path = "/tmp/forkedjtxd.sock";
  std::string mode = "FT8";
  int depth = 3;
  uint64_t startup_freq = 0;
  std::string jt9_path;
  std::string wsprd_path;
  bool no_rig = false;

  static struct option long_opts[] = {
    {"config",  required_argument, nullptr, 'c'},
    {"socket",  required_argument, nullptr, 1001},
    {"mode",    required_argument, nullptr, 'm'},
    {"depth",   required_argument, nullptr, 'd'},
    {"freq",    required_argument, nullptr, 'f'},
    {"jt9",     required_argument, nullptr, 1002},
    {"wsprd",   required_argument, nullptr, 1003},
    {"no-rig",  no_argument,       nullptr, 1004},
    {"version", no_argument,       nullptr, 'v'},
    {"help",    no_argument,       nullptr, 'h'},
    {nullptr,   0,                 nullptr, 0}
  };

  int opt;
  while ((opt = ::getopt_long(argc, argv, "c:m:d:f:vh", long_opts, nullptr)) != -1) {
    switch (opt) {
    case 'c': cfg_path = optarg; break;
    case 1001: socket_path = optarg; break;
    case 'm': mode = optarg; break;
    case 'd': depth = std::atoi(optarg); break;
    case 'f': startup_freq = std::strtoull(optarg, nullptr, 10); break;
    case 1002: jt9_path = optarg; break;
    case 1003: wsprd_path = optarg; break;
    case 1004: no_rig = true; break;
    case 'v':
      std::cout << "forkedjtxd 0.6.0 (zero-Qt Linux headless daemon)\n";
      return 0;
    case 'h':
      print_usage(argv[0]);
      return 0;
    default:
      print_usage(argv[0]);
      return 1;
    }
  }

  ::signal(SIGPIPE, SIG_IGN);

  forkedjtx::EngineConfig config(cfg_path);
  config.load();

  forkedjtx::ForkedJTXEngine engine(&config);
  engine.set_mode_name(mode);
  engine.set_decode_depth(depth);
  engine.set_use_rig(!no_rig);
  if (!jt9_path.empty()) engine.set_jt9_path(jt9_path);
  if (!wsprd_path.empty()) engine.set_wsprd_path(wsprd_path);

  forkedjtx::DaemonServer daemon(&engine);
  daemon.set_log_callback([](std::string const& msg) {
    if (msg.rfind("[", 0) == 0) {
      std::cout << msg << std::endl;
    } else {
      std::cout << "[daemon] " << msg << std::endl;
    }
  });

  // Start engine before binding socket so clients connecting immediately see a ready daemon
  if (!engine.start()) {
    std::cerr << "Failed to start ForkedJTXEngine." << std::endl;
    return 1;
  }
  if (startup_freq > 0) {
    engine.set_dial_frequency(startup_freq);
  }
  if (!daemon.listen(socket_path)) {
    engine.stop();
    return 1;
  }

  g_daemon = &daemon;
  struct sigaction sa {};
  sa.sa_handler = handle_signal;
  ::sigaction(SIGINT, &sa, nullptr);
  ::sigaction(SIGTERM, &sa, nullptr);

  daemon.run();

  g_daemon = nullptr;
  daemon.close();
  engine.stop();
  std::cout << "[engine] Stopped" << std::endl;
  return 0;
}
