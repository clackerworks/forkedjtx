#include "Detector/detector.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "commons.h"

extern void fil4_(int16_t *, int32_t *, int16_t *, int32_t *);
extern dec_data_t dec_data;

static int64_t now_utc_ms(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

void detector_init(detector_t * d, double period_sec, unsigned int downsample)
{
  memset(d, 0, sizeof(*d));
  d->period = period_sec;
  d->downsample = downsample ? downsample : 1u;
  d->samples_per_fft = (int32_t)DETECTOR_MAX_BUF_SIZE;
  if (d->downsample > 1u) {
    d->buffer = (int16_t *)calloc(DETECTOR_MAX_BUF_SIZE * d->downsample, sizeof(int16_t));
  }
  detector_reset(d);
}

void detector_destroy(detector_t * d)
{
  free(d->buffer);
  d->buffer = NULL;
}

void detector_reset(detector_t * d)
{
  dec_data.params.kin = 0;
  d->buffer_pos = 0;
  d->mstr0 = 999999u;
}

void detector_set_tr_period(detector_t * d, double period_sec) { d->period = period_sec; }
void detector_set_block_size(detector_t * d, unsigned int n)   { d->samples_per_fft = (int32_t)n; }

void detector_process_samples(detector_t * d, int16_t const * samples, size_t count)
{
  int64_t ms0 = now_utc_ms() % 86400000LL;
  int period_ms = (int)lrint(1000.0 * d->period);
  if (period_ms < 1) period_ms = 1;
  unsigned int mstr = (unsigned int)(ms0 % period_ms);
  if (mstr < d->mstr0) {
    dec_data.params.kin = 0;
    d->buffer_pos = 0;
  }
  d->mstr0 = mstr;

  size_t const total_d2 = sizeof(dec_data.d2) / sizeof(dec_data.d2[0]);
  size_t const kin_cur = (dec_data.params.kin >= 0) ? (size_t)dec_data.params.kin : 0u;
  size_t const acceptable = (kin_cur < total_d2 ? (total_d2 - kin_cur) : 0u) * d->downsample;
  size_t const accepted = (count < acceptable) ? count : acceptable;

  for (size_t offset = 0; offset < accepted; ) {
    size_t const rem = accepted - offset;
    size_t const block_in = (size_t)d->samples_per_fft * d->downsample;
    size_t const space = block_in - d->buffer_pos;
    size_t const n = (rem < space) ? rem : space;

    if (d->downsample > 1u && d->buffer) {
      memcpy(&d->buffer[d->buffer_pos], samples + offset, n * sizeof(int16_t));
      d->buffer_pos += (unsigned int)n;
      if (d->buffer_pos == block_in) {
        int32_t in_n = (int32_t)block_in;
        int32_t out_n = d->samples_per_fft;
        if (dec_data.params.kin >= 0 && dec_data.params.kin < (NTMAX * 12000 - out_n)) {
          fil4_(d->buffer, &in_n, &dec_data.d2[dec_data.params.kin], &out_n);
          dec_data.params.kin += out_n;
        }
        if (d->on_frames) d->on_frames(d->frames_ctx, dec_data.params.kin);
        d->buffer_pos = 0;
      }
    } else {
      memcpy(&dec_data.d2[dec_data.params.kin], samples + offset, n * sizeof(int16_t));
      d->buffer_pos += (unsigned int)n;
      dec_data.params.kin += (int)n;
      if (d->buffer_pos == (unsigned int)d->samples_per_fft) {
        if (d->on_frames) d->on_frames(d->frames_ctx, dec_data.params.kin);
        d->buffer_pos = 0;
      }
    }
    offset += n;
  }
}
