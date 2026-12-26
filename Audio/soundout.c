#include "Audio/soundout.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void * playback_thread(void * arg)
{
  sound_out_t * s = (sound_out_t *)arg;
  unsigned int const channels = (s->channel == AUDIO_CH_MONO) ? 1u : 2u;
  snd_pcm_t * pcm = NULL;
  char msg[256];

  int rc = snd_pcm_open(&pcm, s->device_name, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
  if (rc < 0) {
    if (s->on_error) {
      snprintf(msg, sizeof(msg), "ALSA playback open failed on '%s': %s",
               s->device_name, snd_strerror(rc));
      s->on_error(s->error_ctx, msg);
    }
    atomic_store(&s->running, false);
    return NULL;
  }

  unsigned int latency_us = (s->frames_buffered > 0)
      ? (unsigned int)(((uint64_t)s->frames_buffered * 1000000ULL) / 48000ULL)
      : 100000u;
  if (latency_us < 20000u) latency_us = 20000u;

  rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                          channels, 48000u, 1, latency_us);
  if (rc < 0) {
    if (s->on_error) {
      snprintf(msg, sizeof(msg), "ALSA playback set_params failed on '%s': %s",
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
      snprintf(msg, sizeof(msg), "ALSA playback prepare failed: %s", snd_strerror(rc));
      s->on_error(s->error_ctx, msg);
    }
    snd_pcm_close(pcm);
    atomic_store(&s->running, false);
    return NULL;
  }

  if (s->on_status) s->on_status(s->status_ctx, "Transmitting");

  enum { PERIOD_FRAMES = 1024, WAIT_MS = 100, STALL_ABORT_MS = 1500 };
  int16_t mono[PERIOD_FRAMES];
  int16_t out[PERIOD_FRAMES * 2];

  bool eof = false;
  bool stalled = false;
  while (atomic_load(&s->running)) {
    size_t to_write = PERIOD_FRAMES;
    if (atomic_load(&s->suspended) || !s->pull_samples) {
      memset(out, 0, sizeof(int16_t) * PERIOD_FRAMES * channels);
    } else {
      size_t got = s->pull_samples(s->pull_ctx, mono, PERIOD_FRAMES);
      if (got == 0) {
        eof = true;
        break;
      }
      to_write = (got < PERIOD_FRAMES) ? got : PERIOD_FRAMES;
      int vm = atomic_load(&s->volume_milli);
      double vol = (double)vm / 1000.0;
      for (size_t i = 0; i < to_write; ++i) {
        int16_t v = (vm < 1000) ? (int16_t)lrint((double)mono[i] * vol) : mono[i];
        if (channels == 1u) {
          out[i] = v;
        } else if (s->channel == AUDIO_CH_LEFT) {
          out[i * 2u] = v; out[i * 2u + 1u] = 0;
        } else if (s->channel == AUDIO_CH_RIGHT) {
          out[i * 2u] = 0; out[i * 2u + 1u] = v;
        } else {
          out[i * 2u] = v; out[i * 2u + 1u] = v;
        }
      }
    }

    snd_pcm_uframes_t offset = 0;
    int stall_ms = 0;
    while (offset < to_write && atomic_load(&s->running)) {
      snd_pcm_sframes_t n = snd_pcm_writei(pcm, out + offset * channels, to_write - offset);
      if (n == -EAGAIN) {
        int w = snd_pcm_wait(pcm, WAIT_MS);
        if (w == 0) {
          stall_ms += WAIT_MS;
          if (stall_ms >= STALL_ABORT_MS) {
            if (s->on_error) {
              s->on_error(s->error_ctx, "ALSA playback stalled (>1.5s) — aborting TX");
            }
            stalled = true;
            atomic_store(&s->running, false);
            break;
          }
        } else if (w < 0) {
          if (!atomic_load(&s->running)) break;
          int rec = snd_pcm_recover(pcm, w, 1);
          if (rec < 0) {
            if (s->on_error) {
              snprintf(msg, sizeof(msg), "ALSA playback wait error: %s", snd_strerror(rec));
              s->on_error(s->error_ctx, msg);
            }
            stalled = true;
            atomic_store(&s->running, false);
            break;
          }
        }
        continue;
      } else if (n == -EPIPE) {
        snd_pcm_prepare(pcm);
        stall_ms = 0;
        continue;
      } else if (n == -ESTRPIPE) {
        while ((rc = snd_pcm_resume(pcm)) == -EAGAIN && atomic_load(&s->running)) {
          usleep(10000);
        }
        if (rc < 0) snd_pcm_prepare(pcm);
        stall_ms = 0;
        continue;
      } else if (n < 0) {
        if (!atomic_load(&s->running)) break;
        int rec = snd_pcm_recover(pcm, (int)n, 1);
        if (rec < 0) {
          if (s->on_error) {
            snprintf(msg, sizeof(msg), "ALSA playback write error: %s", snd_strerror(rec));
            s->on_error(s->error_ctx, msg);
          }
          stalled = true;
          atomic_store(&s->running, false);
          break;
        }
        continue;
      }
      stall_ms = 0;
      offset += (snd_pcm_uframes_t)n;
    }
    if (stalled) break;
    if (to_write < PERIOD_FRAMES) {
      eof = true;
      break;
    }
  }

  if (eof && !stalled && atomic_load(&s->running)) {
    /* Non-blocking drain with bounded wait so a stalled USB endpoint can never hang TX stop. */
    int drc = snd_pcm_drain(pcm);
    if (drc == -EAGAIN) {
      int waited_ms = 0;
      while (atomic_load(&s->running) && waited_ms < STALL_ABORT_MS) {
        snd_pcm_state_t st = snd_pcm_state(pcm);
        if (st != SND_PCM_STATE_DRAINING && st != SND_PCM_STATE_RUNNING) break;
        usleep(20000);
        waited_ms += 20;
      }
    }
    snd_pcm_state_t st = snd_pcm_state(pcm);
    if (st == SND_PCM_STATE_DRAINING || st == SND_PCM_STATE_RUNNING) {
      snd_pcm_drop(pcm);
    }
  } else {
    snd_pcm_drop(pcm);
  }
  snd_pcm_close(pcm);
  atomic_store(&s->running, false);
  return NULL;
}

void sound_out_init(sound_out_t * s)
{
  memset(s, 0, sizeof(*s));
  snprintf(s->device_name, sizeof(s->device_name), "default");
  s->channel = AUDIO_CH_MONO;
  atomic_init(&s->volume_milli, 1000);
  atomic_init(&s->running, false);
  atomic_init(&s->suspended, false);
}

void sound_out_set_format(sound_out_t * s, char const * device_name, audio_channel_t ch, int frames_buffered)
{
  snprintf(s->device_name, sizeof(s->device_name), "%s",
           (device_name && *device_name) ? device_name : "default");
  s->channel = ch;
  s->frames_buffered = frames_buffered;
}

void sound_out_start(sound_out_t * s, soundout_pull_cb pull_samples, void * pull_ctx)
{
  sound_out_stop(s);
  if (!pull_samples) {
    if (s->on_error) s->on_error(s->error_ctx, "Audio output callback is NULL");
    return;
  }
  s->pull_samples = pull_samples;
  s->pull_ctx = pull_ctx;
  atomic_store(&s->suspended, false);
  atomic_store(&s->running, true);
  if (pthread_create(&s->thread, NULL, playback_thread, s) == 0) {
    s->thread_started = true;
  } else {
    atomic_store(&s->running, false);
    if (s->on_error) s->on_error(s->error_ctx, "Failed to create ALSA playback thread");
  }
}

void sound_out_suspend(sound_out_t * s) { atomic_store(&s->suspended, true); }
void sound_out_resume(sound_out_t * s)  { atomic_store(&s->suspended, false); }

void sound_out_stop(sound_out_t * s)
{
  atomic_store(&s->running, false);
  if (s->thread_started) {
    pthread_join(s->thread, NULL);
    s->thread_started = false;
  }
}

bool sound_out_is_running(sound_out_t const * s)
{
  return atomic_load(&s->running);
}

void sound_out_set_attenuation(sound_out_t * s, double db)
{
  if (db < 0.0) db = 0.0;
  int m = (int)lrint(pow(10.0, -db / 20.0) * 1000.0);
  if (m < 0) m = 0;
  if (m > 1000) m = 1000;
  atomic_store(&s->volume_milli, m);
}

void sound_out_reset_attenuation(sound_out_t * s)
{
  atomic_store(&s->volume_milli, 1000);
}
