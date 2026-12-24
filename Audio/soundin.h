#ifndef FORKEDJTX_SOUNDIN_H_
#define FORKEDJTX_SOUNDIN_H_

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "Audio/audio_channel.h"

typedef void (*soundin_samples_cb)(void * ctx, int16_t const * samples, size_t frames);
typedef void (*soundin_msg_cb)(void * ctx, char const * msg);

typedef struct {
  char device_name[128];
  unsigned int sample_rate;
  audio_channel_t channel;
  soundin_samples_cb on_samples;
  void * samples_ctx;
  soundin_msg_cb on_error;
  void * error_ctx;
  soundin_msg_cb on_status;
  void * status_ctx;
  atomic_bool running;
  atomic_bool suspended;
  bool thread_started;
  pthread_t thread;
} sound_in_t;

void sound_in_init(sound_in_t * s);
void sound_in_start(sound_in_t * s, char const * device_name, unsigned int sample_rate,
                    audio_channel_t ch, soundin_samples_cb on_samples, void * samples_ctx);
void sound_in_suspend(sound_in_t * s);
void sound_in_resume(sound_in_t * s);
void sound_in_stop(sound_in_t * s);

#endif
