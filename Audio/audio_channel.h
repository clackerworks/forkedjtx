#ifndef FORKEDJTX_AUDIO_CHANNEL_H_
#define FORKEDJTX_AUDIO_CHANNEL_H_

#include <ctype.h>
#include <string.h>

typedef enum {
  AUDIO_CH_MONO = 0,
  AUDIO_CH_LEFT = 1,
  AUDIO_CH_RIGHT = 2,
  AUDIO_CH_BOTH = 3
} audio_channel_t;

static inline char const * audio_channel_to_str(audio_channel_t c)
{
  switch (c) {
  case AUDIO_CH_LEFT:  return "Left";
  case AUDIO_CH_RIGHT: return "Right";
  case AUDIO_CH_BOTH:  return "Both";
  default:             return "Mono";
  }
}

static inline audio_channel_t audio_channel_from_str(char const * s)
{
  if (!s) return AUDIO_CH_MONO;
  while (*s && isspace((unsigned char)*s)) ++s;
  if (strncasecmp(s, "both", 4) == 0)  return AUDIO_CH_BOTH;
  if (strncasecmp(s, "right", 5) == 0) return AUDIO_CH_RIGHT;
  if (strncasecmp(s, "left", 4) == 0)  return AUDIO_CH_LEFT;
  return AUDIO_CH_MONO;
}

#endif
