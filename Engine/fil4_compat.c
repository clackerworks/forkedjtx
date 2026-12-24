#include <stdint.h>
#include <string.h>
#include <math.h>
#include "commons.h"

/* Global decode data buffer written by Detector::writeData() and copied into QSharedMemory */
dec_data_t dec_data;

/* Pure-C equivalent of lib/fil4.f90: 49-tap FIR low-pass 48 kHz -> 12 kHz (4x decimation) */
void fil4_(int16_t *id1, int32_t *n1, int16_t *id2, int32_t *n2)
{
  static const float w[49] = {
     0.000861074040f,  0.010051920210f,  0.010161983649f,  0.011363155076f,
     0.008706594219f,  0.002613872664f, -0.005202883094f, -0.011720748164f,
    -0.013752163325f, -0.009431602741f,  0.000539063909f,  0.012636767098f,
     0.021494659597f,  0.021951235065f,  0.011564169382f, -0.007656470131f,
    -0.028965787341f, -0.042637874109f, -0.039203309748f, -0.013153301537f,
     0.034320769178f,  0.094717832646f,  0.154224604789f,  0.197758325022f,
     0.213715139513f,  0.197758325022f,  0.154224604789f,  0.094717832646f,
     0.034320769178f, -0.013153301537f, -0.039203309748f, -0.042637874109f,
    -0.028965787341f, -0.007656470131f,  0.011564169382f,  0.021951235065f,
     0.021494659597f,  0.012636767098f,  0.000539063909f, -0.009431602741f,
    -0.013752163325f, -0.011720748164f, -0.005202883094f,  0.002613872664f,
     0.008706594219f,  0.011363155076f,  0.010161983649f,  0.010051920210f,
     0.000861074040f
  };
  static float t[49] = {0.0f};

  int32_t out_n = (*n1) / 4;
  *n2 = out_n;
  for (int32_t i = 0; i < out_n; ++i) {
    memmove(&t[0], &t[4], 45 * sizeof(float));
    int32_t base = i * 4;
    t[45] = (float)id1[base + 0];
    t[46] = (float)id1[base + 1];
    t[47] = (float)id1[base + 2];
    t[48] = (float)id1[base + 3];
    float acc = 0.0f;
    for (int k = 0; k < 49; ++k) {
      acc += w[k] * t[k];
    }
    int32_t v = (int32_t)lrintf(acc);
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    id2[i] = (int16_t)v;
  }
}

/* Lightweight C implementation of stdmsg_ for headless DecodedText (avoids pulling Fortran packjt77 into engine lib) */
bool stdmsg_(const char *msg, size_t len)
{
  if (!msg || len == 0) return false;
  /* Count whitespace-separated tokens (standard FT8/JT exchanges have 2..4 tokens) */
  int tokens = 0;
  bool in_tok = false;
  for (size_t i = 0; i < len && msg[i] != '\0'; ++i) {
    if (msg[i] == ' ' || msg[i] == '\t') {
      in_tok = false;
    } else if (!in_tok) {
      in_tok = true;
      ++tokens;
    }
  }
  return tokens >= 2 && tokens <= 4;
}
