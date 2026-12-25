#include <getopt.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "Engine/engine_config.h"
#include "Engine/forkedjtx_engine.h"

static atomic_bool g_stop = false;
static bool g_tsv = false;

static void handle_signal(int sig) { (void)sig; atomic_store(&g_stop, true); }
static void on_status(void * ctx, char const * s) { (void)ctx; fprintf(stderr, "[status] %s\n", s); }
static void on_error(void * ctx, char const * e)  { (void)ctx; fprintf(stderr, "[error] %s\n", e); }

static void on_decode(void * ctx, decoded_msg_t const * m)
{
  (void)ctx;
  if (g_tsv) {
    char tsv[512];
    decoded_msg_to_tsv(m, tsv, sizeof(tsv));
    printf("%s\n", tsv);
  } else {
    printf("%s %3d %+4.1f %4d  %s\n", m->utc, m->snr, m->dt, m->freq_hz, m->message);
  }
  fflush(stdout);
}

static void print_usage(char const * prog)
{
  printf("Usage: %s [options]\n"
         "  -c, --config <path>     Path to config file (default: ~/.config/forkedjtx/forkedjtx.conf)\n"
         "  -m, --mode <mode>       Mode: FT8, FT4, or WSPR (default: %s)\n"
         "  -d, --depth <1..3>      Decode depth (default: %d)\n"
         "  -f, --freq <hz>         Tune rig to frequency in Hz\n"
         "  -t, --duration <sec>    Run for N seconds then exit (0 = until Ctrl-C)\n"
         "      --jt9 <path>        Explicit path to jt9 binary\n"
         "      --wsprd <path>      Explicit path to wsprd binary\n"
         "      --no-rig            Disable CAT rig control\n"
         "      --tsv               Output decodes as tab-separated fields\n"
         "  -h, --help              Show this help message\n",
         prog, FORKEDJTX_DEFAULT_MODE, FORKEDJTX_DEFAULT_DEPTH);
}

int main(int argc, char * argv[])
{
  char cfg_path[512];
  engine_config_default_ini_path(cfg_path, sizeof(cfg_path));
  char const * mode = FORKEDJTX_DEFAULT_MODE;
  int depth = FORKEDJTX_DEFAULT_DEPTH;
  uint64_t freq = 0;
  int duration = 0;
  char const * jt9_path = "";
  char const * wsprd_path = "";
  bool no_rig = false;

  static struct option const long_opts[] = {
    {"config",   required_argument, NULL, 'c'},
    {"mode",     required_argument, NULL, 'm'},
    {"depth",    required_argument, NULL, 'd'},
    {"freq",     required_argument, NULL, 'f'},
    {"duration", required_argument, NULL, 't'},
    {"jt9",      required_argument, NULL, 1001},
    {"wsprd",    required_argument, NULL, 1002},
    {"no-rig",   no_argument,       NULL, 1003},
    {"tsv",      no_argument,       NULL, 1004},
    {"help",     no_argument,       NULL, 'h'},
    {NULL,       0,                 NULL, 0}
  };

  int opt;
  while ((opt = getopt_long(argc, argv, "c:m:d:f:t:h", long_opts, NULL)) != -1) {
    switch (opt) {
    case 'c': snprintf(cfg_path, sizeof(cfg_path), "%s", optarg); break;
    case 'm': mode = optarg; break;
    case 'd': depth = atoi(optarg); break;
    case 'f': freq = strtoull(optarg, NULL, 10); break;
    case 't': duration = atoi(optarg); break;
    case 1001: jt9_path = optarg; break;
    case 1002: wsprd_path = optarg; break;
    case 1003: no_rig = true; break;
    case 1004: g_tsv = true; break;
    case 'h': print_usage(argv[0]); return 0;
    default:  print_usage(argv[0]); return 1;
    }
  }

  signal(SIGPIPE, SIG_IGN);
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_signal;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);

  engine_config_t config;
  engine_config_init(&config, cfg_path);
  engine_config_load(&config);

  forkedjtx_engine_t * engine = (forkedjtx_engine_t *)calloc(1, sizeof(forkedjtx_engine_t));
  if (!engine) { engine_config_destroy(&config); return 1; }

  engine_init(engine, &config);
  engine_set_mode(engine, mode);
  engine_set_depth(engine, depth);
  engine_set_use_rig(engine, !no_rig);
  if (*jt9_path) engine_set_jt9_path(engine, jt9_path);
  if (*wsprd_path) engine_set_wsprd_path(engine, wsprd_path);

  engine_callbacks_t cbs = {
    .on_status = on_status,
    .on_error = on_error,
    .on_decode = on_decode
  };
  engine_set_callbacks(engine, &cbs);

  if (!engine_start(engine)) {
    engine_destroy(engine); free(engine); engine_config_destroy(&config);
    return 1;
  }
  if (freq > 0) engine_set_dial_freq(engine, freq);

  struct timespec t0, now;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  while (!atomic_load(&g_stop)) {
    if (duration > 0) {
      clock_gettime(CLOCK_MONOTONIC, &now);
      if (now.tv_sec - t0.tv_sec >= duration) break;
    }
    usleep(100000);
  }

  engine_destroy(engine);
  free(engine);
  engine_config_destroy(&config);
  return 0;
}
