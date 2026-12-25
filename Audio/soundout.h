#ifndef FORKEDJTX_SOUNDOUT_H_
#define FORKEDJTX_SOUNDOUT_H_

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "Audio/audio_channel.h"

typedef size_t (*soundout_pull_cb)(void * ctx, int16_t * out, size_t frames);
typedef void (*soundout_msg_cb)(void * ctx, char const * msg);

typedef struct {
  char device_name[128];
  audio_channel_t channel;
  int frames_buffered;
  soundout_pull_cb pull_samples;
  void * pull_ctx;
  soundout_msg_cb on_error;
  void * error_ctx;
  soundout_msg_cb on_status;
  void * status_ctx;
  atomic_int volume_milli; /* 0..1000 */
  atomic_bool running;
  atomic_bool suspended;
  bool thread_started;
  pthread_t thread;
} sound_out_t;

void sound_out_init(sound_out_t * s);
void sound_out_set_format(sound_out_t * s, char const * device_name, audio_channel_t ch, int frames_buffered);
void sound_out_start(sound_out_t * s, soundout_pull_cb pull_samples, void * pull_ctx);
void sound_out_suspend(sound_out_t * s);
void sound_out_resume(sound_out_t * s);
void sound_out_stop(sound_out_t * s);
bool sound_out_is_running(sound_out_t const * s);
void sound_out_set_attenuation(sound_out_t * s, double db);
void sound_out_reset_attenuation(sound_out_t * s);

#endif
