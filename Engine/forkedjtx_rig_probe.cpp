#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <getopt.h>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

#include "Engine/EngineConfig.hpp"
#include "Engine/RigController.hpp"

namespace {

void print_usage(char const * prog)
{
  std::cout
      << "Usage: " << prog << " [options]\n"
      << "  -c, --config <path>      Path to INI settings file (default: ~/.config/WSJT-X.ini)\n"
      << "      --list-audio         List ALSA audio input and output devices and exit\n"
      << "      --no-rig             Only print loaded config JSON and exit\n"
      << "      --ptt-test <sec>     Key CAT PTT for N seconds (zero audio) after rig comes online\n"
      << "  -h, --help               Show this help message\n";
}

} // namespace

int main(int argc, char *argv[])
{
  std::string cfg_path = forkedjtx::EngineConfig::default_ini_path();
  bool list_audio = false;
  bool no_rig = false;
  int ptt_seconds = 0;

  static struct option long_opts[] = {
    {"config",     required_argument, nullptr, 'c'},
    {"list-audio", no_argument,       nullptr, 1001},
    {"no-rig",     no_argument,       nullptr, 1002},
    {"ptt-test",   required_argument, nullptr, 1003},
    {"help",       no_argument,       nullptr, 'h'},
    {nullptr,      0,                 nullptr, 0}
  };

  int opt;
  while ((opt = ::getopt_long(argc, argv, "c:h", long_opts, nullptr)) != -1) {
    switch (opt) {
    case 'c': cfg_path = optarg; break;
    case 1001: list_audio = true; break;
    case 1002: no_rig = true; break;
    case 1003: ptt_seconds = std::atoi(optarg); break;
    case 'h': print_usage(argv[0]); return 0;
    default: print_usage(argv[0]); return 1;
    }
  }

  forkedjtx::EngineConfig config(cfg_path);
  config.load();

  std::cout << "=== EngineConfig JSON ===\n" << config.to_json().dump(4) << "\n";

  if (list_audio) {
    std::cout << "=== Audio Inputs ===\n";
    for (auto const& d : forkedjtx::EngineConfig::available_audio_inputs()) {
      std::cout << "  " << d << "\n";
    }
    std::cout << "=== Audio Outputs ===\n";
    for (auto const& d : forkedjtx::EngineConfig::available_audio_outputs()) {
      std::cout << "  " << d << "\n";
    }
    return 0;
  }

  if (no_rig) {
    return 0;
  }

  std::mutex mu;
  std::condition_variable cv;
  bool done = false;
  int exit_code = 0;
  bool ptt_started = false;

  forkedjtx::RigController rig(&config);
  rig.set_failure_callback([&](std::string const& reason) {
    std::cerr << "RIG FAILURE: " << reason << std::endl;
    {
      std::lock_guard<std::mutex> lk(mu);
      exit_code = 1;
      done = true;
    }
    cv.notify_one();
  });

  rig.set_update_callback([&](forkedjtx::RigState const& st) {
    std::cout << "RIG UPDATE: online=" << (st.online ? "true" : "false")
              << " freq=" << st.frequency
              << " mode=" << static_cast<int>(st.mode)
              << " split=" << (st.split ? "true" : "false")
              << " ptt=" << (st.ptt ? "true" : "false")
              << std::endl;
    if (st.online && ptt_seconds <= 0) {
      {
        std::lock_guard<std::mutex> lk(mu);
        done = true;
      }
      cv.notify_one();
    } else if (st.online && ptt_seconds > 0 && !ptt_started) {
      ptt_started = true;
      std::thread([&]() {
        std::cout << "Keying PTT ON for " << ptt_seconds << "s..." << std::endl;
        rig.set_ptt(true);
        std::this_thread::sleep_for(std::chrono::seconds(ptt_seconds));
        std::cout << "Keying PTT OFF..." << std::endl;
        rig.set_ptt(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        {
          std::lock_guard<std::mutex> lk(mu);
          done = true;
        }
        cv.notify_one();
      }).detach();
    }
  });

  if (!rig.open(true)) {
    std::cerr << "Failed to initiate rig open." << std::endl;
    return 1;
  }

  {
    std::unique_lock<std::mutex> lk(mu);
    if (!cv.wait_for(lk, std::chrono::seconds(ptt_seconds + 15), [&]() { return done; })) {
      std::cerr << "Timed out waiting for rig update." << std::endl;
      exit_code = 2;
    }
  }

  rig.close();
  return exit_code;
}
