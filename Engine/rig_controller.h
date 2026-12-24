#ifndef FORKEDJTX_RIG_CONTROLLER_H_
#define FORKEDJTX_RIG_CONTROLLER_H_

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>

#include "Engine/engine_config.h"

typedef void (*rig_update_cb)(void * ctx, rig_state_t const * state);
typedef void (*rig_failure_cb)(void * ctx, char const * reason);

typedef enum {
  RIG_CMD_SET_FREQ = 0,
  RIG_CMD_SET_MODE,
  RIG_CMD_SET_PTT
} rig_cmd_kind_t;

typedef struct {
  rig_cmd_kind_t kind;
  freq_hz_t freq;
  rig_mode_t mode;
  bool ptt;
} rig_cmd_t;

#define RIG_CMD_QUEUE_CAP 64

typedef struct {
  engine_config_t const * config;

  pthread_mutex_t state_mu;
  rig_params_t active_params;
  data_mode_t active_data_mode;
  rig_state_t cached_state;
  bool rig_active;

  pthread_mutex_t cb_mu;
  rig_update_cb on_update;
  void * update_ctx;
  rig_failure_cb on_failure;
  void * failure_ctx;

  pthread_mutex_t cmd_mu;
  pthread_cond_t cmd_cv;
  rig_cmd_t cmd_ring[RIG_CMD_QUEUE_CAP];
  size_t cmd_head;
  size_t cmd_count;

  atomic_bool stop_flag;
  bool thread_started;
  pthread_t worker;
} rig_controller_t;

void rig_ctrl_init(rig_controller_t * rc, engine_config_t const * cfg);
void rig_ctrl_destroy(rig_controller_t * rc);
void rig_ctrl_set_callbacks(rig_controller_t * rc,
                            rig_update_cb on_update, void * update_ctx,
                            rig_failure_cb on_failure, void * failure_ctx);

bool rig_ctrl_open(rig_controller_t * rc, bool force);
void rig_ctrl_close(rig_controller_t * rc);

bool rig_ctrl_is_online(rig_controller_t * rc);
rig_state_t rig_ctrl_cached_state(rig_controller_t * rc);

void rig_ctrl_set_freq(rig_controller_t * rc, freq_hz_t hz);
void rig_ctrl_set_mode(rig_controller_t * rc, rig_mode_t mode);
void rig_ctrl_set_ptt(rig_controller_t * rc, bool on);

#endif
