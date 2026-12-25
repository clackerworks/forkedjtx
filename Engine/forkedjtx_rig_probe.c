#include <getopt.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "Engine/engine_config.h"
#include "Engine/rig_controller.h"

typedef struct {
  rig_controller_t * rig;
  int ptt_seconds;
  bool ptt_started;
  bool done;
  int exit_code;
  pthread_mutex_t mu;
  pthread_cond_t cv;
} probe_ctx_t;

static void * ptt_worker(void * arg)
{
  probe_ctx_t * p = (probe_ctx_t *)arg;
  printf("Keying PTT ON for %ds...\n", p->ptt_seconds);
  fflush(stdout);
  rig_ctrl_set_ptt(p->rig, true);
  sleep((unsigned int)p->ptt_seconds);
  printf("Keying PTT OFF...\n");
  fflush(stdout);
  rig_ctrl_set_ptt(p->rig, false);
  usleep(400000);
  pthread_mutex_lock(&p->mu);
  p->done = true;
  pthread_cond_signal(&p->cv);
  pthread_mutex_unlock(&p->mu);
  return NULL;
}

static void on_rig_failure(void * ctx, char const * reason)
{
  probe_ctx_t * p = (probe_ctx_t *)ctx;
  fprintf(stderr, "RIG FAILURE: %s\n", reason);
  pthread_mutex_lock(&p->mu);
  p->exit_code = 1;
  p->done = true;
  pthread_cond_signal(&p->cv);
  pthread_mutex_unlock(&p->mu);
}

static void on_rig_update(void * ctx, rig_state_t const * st)
{
  probe_ctx_t * p = (probe_ctx_t *)ctx;
  printf("RIG UPDATE: online=%s freq=%llu mode=%d split=%s ptt=%s\n",
         st->online ? "true" : "false",
         (unsigned long long)st->frequency,
         (int)st->mode,
         st->split ? "true" : "false",
         st->ptt ? "true" : "false");
  fflush(stdout);

  if (st->online && p->ptt_seconds <= 0) {
    pthread_mutex_lock(&p->mu);
    p->done = true;
    pthread_cond_signal(&p->cv);
    pthread_mutex_unlock(&p->mu);
  } else if (st->online && p->ptt_seconds > 0 && !p->ptt_started) {
    p->ptt_started = true;
    pthread_t th;
    if (pthread_create(&th, NULL, ptt_worker, p) == 0) pthread_detach(th);
  }
}

static void print_usage(char const * prog)
{
  printf("Usage: %s [options]\n"
         "  -c, --config <path>      Path to config file (default: ~/.config/forkedjtx/forkedjtx.conf)\n"
         "      --list-audio         List ALSA audio input and output devices and exit\n"
         "      --no-rig             Only print loaded config and exit\n"
         "      --ptt-test <sec>     Key PTT for N seconds (zero audio) after rig comes online\n"
         "  -h, --help               Show this help message\n", prog);
}

int main(int argc, char * argv[])
{
  char cfg_path[512];
  engine_config_default_ini_path(cfg_path, sizeof(cfg_path));
  bool list_audio = false;
  bool no_rig = false;
  int ptt_seconds = 0;

  static struct option const long_opts[] = {
    {"config",     required_argument, NULL, 'c'},
    {"list-audio", no_argument,       NULL, 1001},
    {"no-rig",     no_argument,       NULL, 1002},
    {"ptt-test",   required_argument, NULL, 1003},
    {"help",       no_argument,       NULL, 'h'},
    {NULL,         0,                 NULL, 0}
  };

  int opt;
  while ((opt = getopt_long(argc, argv, "c:h", long_opts, NULL)) != -1) {
    switch (opt) {
    case 'c': snprintf(cfg_path, sizeof(cfg_path), "%s", optarg); break;
    case 1001: list_audio = true; break;
    case 1002: no_rig = true; break;
    case 1003: ptt_seconds = atoi(optarg); break;
    case 'h': print_usage(argv[0]); return 0;
    default:  print_usage(argv[0]); return 1;
    }
  }

  engine_config_t config;
  engine_config_init(&config, cfg_path);
  engine_config_load(&config);

  char kv[2048];
  engine_config_to_kv(&config, '\n', kv, sizeof(kv));
  printf("=== EngineConfig ===\n%s\n", kv);

  if (list_audio) {
    audio_dev_list_t devs;
    engine_config_list_audio(true, &devs);
    printf("=== Audio Inputs ===\n");
    for (size_t i = 0; i < devs.count; ++i) printf("  %s\n", devs.names[i]);
    engine_config_list_audio(false, &devs);
    printf("=== Audio Outputs ===\n");
    for (size_t i = 0; i < devs.count; ++i) printf("  %s\n", devs.names[i]);
    engine_config_destroy(&config);
    return 0;
  }

  if (no_rig) {
    engine_config_destroy(&config);
    return 0;
  }

  rig_controller_t rig;
  rig_ctrl_init(&rig, &config);

  probe_ctx_t ctx = { .rig = &rig, .ptt_seconds = ptt_seconds };
  pthread_mutex_init(&ctx.mu, NULL);
  pthread_condattr_t attr;
  pthread_condattr_init(&attr);
  pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
  pthread_cond_init(&ctx.cv, &attr);
  pthread_condattr_destroy(&attr);

  rig_ctrl_set_callbacks(&rig, on_rig_update, &ctx, on_rig_failure, &ctx);

  if (!rig_ctrl_open(&rig, true)) {
    fprintf(stderr, "Failed to initiate rig open.\n");
    rig_ctrl_destroy(&rig);
    engine_config_destroy(&config);
    return 1;
  }

  struct timespec dl;
  clock_gettime(CLOCK_MONOTONIC, &dl);
  dl.tv_sec += ptt_seconds + 15;

  pthread_mutex_lock(&ctx.mu);
  while (!ctx.done) {
    if (pthread_cond_timedwait(&ctx.cv, &ctx.mu, &dl) != 0) {
      fprintf(stderr, "Timed out waiting for rig update.\n");
      ctx.exit_code = 2;
      break;
    }
  }
  pthread_mutex_unlock(&ctx.mu);

  rig_ctrl_destroy(&rig);
  pthread_cond_destroy(&ctx.cv);
  pthread_mutex_destroy(&ctx.mu);
  engine_config_destroy(&config);
  return ctx.exit_code;
}
