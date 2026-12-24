#include "Audio/soundin.h"

#include <alsa/asoundlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void * capture_thread(void * arg)
{
  sound_in_t * s = (sound_in_t *)arg;
  unsigned int const channels = (s->channel == AUDIO_CH_MONO) ? 1u : 2u;
  snd_pcm_t * pcm = NULL;
  char msg[256];

  int rc = snd_pcm_open(&pcm, s->device_name, SND_PCM_STREAM_CAPTURE, 0);
  if (rc < 0) {
    if (s->on_error) {
      snprintf(msg, sizeof(msg), "ALSA capture open failed on '%s': %s",
               s->device_name, snd_strerror(rc));
      s->on_error(s->error_ctx, msg);
    }
    atomic_store(&s->running, false);
    return NULL;
  }

  rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                          channels, s->sample_rate, 1, 100000);
  if (rc < 0) {
    if (s->on_error) {
      snprintf(msg, sizeof(msg), "ALSA capture set_params failed on '%s': %s",
               s->device_name, snd_strerror(rc));
      s->on_error(s->error_ctx, msg);
    }
    snd_pcm_close(pcm);
    atomic_store(&s->running, false);
    return NULL;
  }

  rc = snd_pcm_prepare(pcm);
  if (rc < 0) {
    if (s->on_error) {
      snprintf(msg, sizeof(msg), "ALSA capture prepare failed: %s", snd_strerror(rc));
      s->on_error(s->error_ctx, msg);
    }
    snd_pcm_close(pcm);
    atomic_store(&s->running, false);
    return NULL;
  }

  if (s->on_status) s->on_status(s->status_ctx, "Receiving");

  enum { PERIOD_FRAMES = 2048 };
  int16_t raw[PERIOD_FRAMES * 2];
  int16_t mono[PERIOD_FRAMES];

  while (atomic_load(&s->running)) {
    snd_pcm_sframes_t n = snd_pcm_readi(pcm, raw, PERIOD_FRAMES);
    if (n == -EPIPE) {
      snd_pcm_prepare(pcm);
      continue;
    } else if (n == -ESTRPIPE) {
      while ((rc = snd_pcm_resume(pcm)) == -EAGAIN && atomic_load(&s->running)) {
        usleep(10000);
      }
      if (rc < 0) snd_pcm_prepare(pcm);
      continue;
    } else if (n < 0) {
      if (!atomic_load(&s->running)) break;
      int rec = snd_pcm_recover(pcm, (int)n, 1);
      if (rec < 0) {
        if (s->on_error) {
          snprintf(msg, sizeof(msg), "ALSA capture read error: %s", snd_strerror(rec));
          s->on_error(s->error_ctx, msg);
        }
        break;
      }
      continue;
    }

    if (n > 0 && !atomic_load(&s->suspended) && s->on_samples) {
      size_t frames = (size_t)n;
      if (channels == 1u) {
        s->on_samples(s->samples_ctx, raw, frames);
      } else {
        size_t off = (s->channel == AUDIO_CH_RIGHT) ? 1u : 0u;
        for (size_t i = 0; i < frames; ++i) mono[i] = raw[i * 2u + off];
        s->on_samples(s->samples_ctx, mono, frames);
      }
    }
  }

  snd_pcm_drop(pcm);
  snd_pcm_close(pcm);
  return NULL;
}

void sound_in_init(sound_in_t * s)
{
  memset(s, 0, sizeof(*s));
  atomic_init(&s->running, false);
  atomic_init(&s->suspended, false);
}

void sound_in_start(sound_in_t * s, char const * device_name, unsigned int sample_rate,
                    audio_channel_t ch, soundin_samples_cb on_samples, void * samples_ctx)
{
  sound_in_stop(s);
  if (!on_samples) {
    if (s->on_error) s->on_error(s->error_ctx, "Audio input callback is NULL");
    return;
  }
  snprintf(s->device_name, sizeof(s->device_name), "%s",
           (device_name && *device_name) ? device_name : "default");
  s->sample_rate = sample_rate;
  s->channel = ch;
  s->on_samples = on_samples;
  s->samples_ctx = samples_ctx;
  atomic_store(&s->suspended, false);
  atomic_store(&s->running, true);
  if (pthread_create(&s->thread, NULL, capture_thread, s) == 0) {
    s->thread_started = true;
  } else {
    atomic_store(&s->running, false);
    if (s->on_error) s->on_error(s->error_ctx, "Failed to create ALSA capture thread");
  }
}

void sound_in_suspend(sound_in_t * s) { atomic_store(&s->suspended, true); }
void sound_in_resume(sound_in_t * s)  { atomic_store(&s->suspended, false); }

void sound_in_stop(sound_in_t * s)
{
  atomic_store(&s->running, false);
  if (s->thread_started) {
    pthread_join(s->thread, NULL);
    s->thread_started = false;
  }
}
