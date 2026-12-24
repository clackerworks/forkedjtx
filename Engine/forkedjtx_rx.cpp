#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <getopt.h>
#include <iostream>
#include <string>
#include <thread>

#include "config.h"
#include "Engine/EngineConfig.hpp"
#include "Engine/ForkedJTXEngine.hpp"

namespace {

std::atomic<bool> g_stop {false};

void handle_signal(int) { g_stop.store(true); }

void print_usage(char const * prog)
{
  std::cout
      << "Usage: " << prog << " [options]\n"
      << "  -c, --config <path>     Path to INI settings file\n"
      << "  -m, --mode <mode>       Mode: FT8, FT4, or WSPR (default: " FORKEDJTX_DEFAULT_MODE ")\n"
      << "  -d, --depth <1..3>      Decode depth (default: " << FORKEDJTX_DEFAULT_DEPTH << ")\n"
      << "  -f, --freq <hz>         Tune rig to frequency in Hz\n"
      << "  -t, --duration <sec>    Run for N seconds then exit (0 = until Ctrl-C)\n"
      << "      --jt9 <path>        Explicit path to jt9 binary\n"
      << "      --wsprd <path>      Explicit path to wsprd binary\n"
      << "      --no-rig            Disable CAT rig control\n"
      << "      --tsv               Output decodes as tab-separated fields\n"
      << "  -h, --help              Show this help message\n";
}

} // namespace

int main(int argc, char *argv[])
{
  std::string cfg_path = forkedjtx::EngineConfig::default_ini_path();
  std::string mode = FORKEDJTX_DEFAULT_MODE;
  int depth = FORKEDJTX_DEFAULT_DEPTH;
  uint64_t freq = 0;
  int duration = 0;
  std::string jt9_path;
  std::string wsprd_path;
  bool no_rig = false;
  bool tsv_out = false;

  static struct option long_opts[] = {
    {"config",   required_argument, nullptr, 'c'},
    {"mode",     required_argument, nullptr, 'm'},
    {"depth",    required_argument, nullptr, 'd'},
    {"freq",     required_argument, nullptr, 'f'},
    {"duration", required_argument, nullptr, 't'},
    {"jt9",      required_argument, nullptr, 1001},
    {"wsprd",    required_argument, nullptr, 1002},
    {"no-rig",   no_argument,       nullptr, 1003},
    {"tsv",      no_argument,       nullptr, 1004},
    {"help",     no_argument,       nullptr, 'h'},
    {nullptr,    0,                 nullptr, 0}
  };

  int opt;
  while ((opt = ::getopt_long(argc, argv, "c:m:d:f:t:h", long_opts, nullptr)) != -1) {
    switch (opt) {
    case 'c': cfg_path = optarg; break;
    case 'm': mode = optarg; break;
    case 'd': depth = std::atoi(optarg); break;
    case 'f': freq = std::strtoull(optarg, nullptr, 10); break;
    case 't': duration = std::atoi(optarg); break;
    case 1001: jt9_path = optarg; break;
    case 1002: wsprd_path = optarg; break;
    case 1003: no_rig = true; break;
    case 1004: tsv_out = true; break;
    case 'h': print_usage(argv[0]); return 0;
    default:  print_usage(argv[0]); return 1;
    }
  }

  ::signal(SIGPIPE, SIG_IGN);
  struct sigaction sa {};
  sa.sa_handler = handle_signal;
  ::sigaction(SIGINT, &sa, nullptr);
  ::sigaction(SIGTERM, &sa, nullptr);

  forkedjtx::EngineConfig config(cfg_path);
  config.load();

  forkedjtx::ForkedJTXEngine engine(&config);
  engine.set_mode_name(mode);
  engine.set_decode_depth(depth);
  engine.set_use_rig(!no_rig);
  if (!jt9_path.empty()) engine.set_jt9_path(jt9_path);
  if (!wsprd_path.empty()) engine.set_wsprd_path(wsprd_path);

  engine.set_status_callback([](std::string const& s) { std::cerr << "[status] " << s << std::endl; });
  engine.set_error_callback([](std::string const& e) { std::cerr << "[error] " << e << std::endl; });
  engine.set_decode_callback([tsv_out](forkedjtx::DecodedMessage const& m) {
    if (tsv_out) {
      std::cout << m.to_tsv() << std::endl;
    } else {
      char buf[256];
      std::snprintf(buf, sizeof(buf), "%s %3d %+4.1f %4d  %s",
                    m.utc.c_str(), m.snr, m.dt, m.freq_hz, m.message.c_str());
      std::cout << buf << std::endl;
    }
  });

  if (!engine.start()) return 1;
  if (freq > 0) engine.set_dial_frequency(freq);

  auto start_tp = std::chrono::steady_clock::now();
  while (!g_stop.load()) {
    if (duration > 0) {
      auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::steady_clock::now() - start_tp).count();
      if (elapsed >= duration) break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  engine.stop();
  return 0;
}
