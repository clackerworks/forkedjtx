#ifndef FORKEDJTX_TONE_GEN_H_
#define FORKEDJTX_TONE_GEN_H_

#include <math.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  unsigned int sample_rate;
  double freq_hz;
  double amp;
  double phase;
} tone_gen_t;

static inline void tone_gen_init(tone_gen_t * t, unsigned int sample_rate)
{
  t->sample_rate = sample_rate ? sample_rate : 48000u;
  t->freq_hz = 1500.0;
  t->amp = 0.9;
  t->phase = 0.0;
}

static inline size_t tone_gen_pull(void * ctx, int16_t * out, size_t frames)
{
  tone_gen_t * t = (tone_gen_t *)ctx;
  static double const kTwoPi = 6.28318530717958647692;
  double const dphi = kTwoPi * t->freq_hz / (double)t->sample_rate;
  for (size_t i = 0; i < frames; ++i) {
    out[i] = (int16_t)lrint(32767.0 * t->amp * sin(t->phase));
    t->phase += dphi;
    if (t->phase >= kTwoPi) t->phase -= kTwoPi;
  }
  return frames;
}

#endif
