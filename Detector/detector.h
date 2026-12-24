#ifndef FORKEDJTX_DETECTOR_H_
#define FORKEDJTX_DETECTOR_H_

#include <stddef.h>
#include <stdint.h>

typedef void (*detector_frames_cb)(void * ctx, int64_t kin);

#define DETECTOR_MAX_BUF_SIZE (7u * 512u)

typedef struct {
  double period;
  unsigned int downsample;
  int32_t samples_per_fft;
  int16_t * buffer;
  unsigned int buffer_pos;
  unsigned int mstr0;
  detector_frames_cb on_frames;
  void * frames_ctx;
} detector_t;

void detector_init(detector_t * d, double period_sec, unsigned int downsample);
void detector_destroy(detector_t * d);
void detector_reset(detector_t * d);
void detector_set_tr_period(detector_t * d, double period_sec);
void detector_set_block_size(detector_t * d, unsigned int n);
void detector_process_samples(detector_t * d, int16_t const * samples, size_t count);

#endif
