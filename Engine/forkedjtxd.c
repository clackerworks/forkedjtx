#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "Engine/daemon_server.h"
#include "Engine/engine_config.h"
#include "Engine/forkedjtx_engine.h"

static daemon_server_t * g_daemon = NULL;

static void handle_signal(int sig)
{
  (void)sig;
  if (g_daemon) daemon_request_stop(g_daemon);
}

static void on_log(void * ctx, char const * msg)
{
  (void)ctx;
  if (msg[0] == '[') printf("%s\n", msg);
  else               printf("[daemon] %s\n", msg);
  fflush(stdout);
}

static void print_usage(char const * prog)
{
  printf("Usage: %s [options]\n"
         "  -c, --config <path>   Path to config file (default: ~/.config/forkedjtx/forkedjtx.conf)\n"
         "      --socket <path>   UNIX domain socket path (default: %s)\n"
         "  -m, --mode <mode>     Initial mode: FT8, FT4, or WSPR (default: %s)\n"
         "  -d, --depth <1..3>    Decode depth 1=Fast 2=Normal 3=Deep (default: %d)\n"
         "  -f, --freq <hz>       Tune rig to frequency in Hz on startup\n"
         "      --jt9 <path>      Explicit path to jt9 decoder binary\n"
         "      --wsprd <path>    Explicit path to wsprd decoder binary\n"
         "      --no-rig          Disable CAT rig control\n"
         "  -v, --version         Print version and exit\n"
         "  -h, --help            Show this help message\n",
         prog, FORKEDJTX_DEFAULT_SOCKET, FORKEDJTX_DEFAULT_MODE, FORKEDJTX_DEFAULT_DEPTH);
}

int main(int argc, char * argv[])
{
  char cfg_path[512];
  engine_config_default_ini_path(cfg_path, sizeof(cfg_path));
  char const * socket_path = FORKEDJTX_DEFAULT_SOCKET;
  char const * mode = FORKEDJTX_DEFAULT_MODE;
  int depth = FORKEDJTX_DEFAULT_DEPTH;
  uint64_t startup_freq = 0;
  char const * jt9_path = "";
  char const * wsprd_path = "";
  bool no_rig = false;

  static struct option const long_opts[] = {
    {"config",  required_argument, NULL, 'c'},
    {"socket",  required_argument, NULL, 1001},
    {"mode",    required_argument, NULL, 'm'},
    {"depth",   required_argument, NULL, 'd'},
    {"freq",    required_argument, NULL, 'f'},
    {"jt9",     required_argument, NULL, 1002},
    {"wsprd",   required_argument, NULL, 1003},
    {"no-rig",  no_argument,       NULL, 1004},
    {"version", no_argument,       NULL, 'v'},
    {"help",    no_argument,       NULL, 'h'},
    {NULL,      0,                 NULL, 0}
  };

  int opt;
  while ((opt = getopt_long(argc, argv, "c:m:d:f:vh", long_opts, NULL)) != -1) {
    switch (opt) {
    case 'c': snprintf(cfg_path, sizeof(cfg_path), "%s", optarg); break;
    case 1001: socket_path = optarg; break;
    case 'm': mode = optarg; break;
    case 'd': depth = atoi(optarg); break;
    case 'f': startup_freq = strtoull(optarg, NULL, 10); break;
    case 1002: jt9_path = optarg; break;
    case 1003: wsprd_path = optarg; break;
    case 1004: no_rig = true; break;
    case 'v': printf("forkedjtxd %s (pure POSIX C11 daemon)\n", FORKEDJTX_VERSION); return 0;
    case 'h': print_usage(argv[0]); return 0;
    default:  print_usage(argv[0]); return 1;
    }
  }

  signal(SIGPIPE, SIG_IGN);

  engine_config_t config;
  engine_config_init(&config, cfg_path);
  engine_config_load(&config);

  forkedjtx_engine_t * engine = (forkedjtx_engine_t *)calloc(1, sizeof(forkedjtx_engine_t));
  daemon_server_t * daemon = (daemon_server_t *)calloc(1, sizeof(daemon_server_t));
  if (!engine || !daemon) {
    fprintf(stderr, "Out of memory\n");
    free(engine); free(daemon);
    engine_config_destroy(&config);
    return 1;
  }

  engine_init(engine, &config);
  engine_set_mode(engine, mode);
  engine_set_depth(engine, depth);
  engine_set_use_rig(engine, !no_rig);
  if (*jt9_path) engine_set_jt9_path(engine, jt9_path);
  if (*wsprd_path) engine_set_wsprd_path(engine, wsprd_path);

  daemon_init(daemon, engine);
  daemon_set_log_cb(daemon, on_log, NULL);

  if (!engine_start(engine)) {
    fprintf(stderr, "Failed to start forkedjtx engine.\n");
    daemon_destroy(daemon); engine_destroy(engine);
    free(daemon); free(engine); engine_config_destroy(&config);
    return 1;
  }
  if (startup_freq > 0) engine_set_dial_freq(engine, startup_freq);
  if (!daemon_listen(daemon, socket_path)) {
    engine_stop(engine);
    daemon_destroy(daemon); engine_destroy(engine);
    free(daemon); free(engine); engine_config_destroy(&config);
    return 1;
  }

  g_daemon = daemon;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_signal;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);

  daemon_run(daemon);

  g_daemon = NULL;
  daemon_destroy(daemon);
  engine_destroy(engine);
  free(daemon);
  free(engine);
  engine_config_destroy(&config);
  printf("[engine] Stopped\n");
  return 0;
}
