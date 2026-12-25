#ifndef FORKEDJTX_FT8_TX_H_
#define FORKEDJTX_FT8_TX_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
  FT8_NSYM  = 79,
  FT8_FS    = 48000,
  FT8_NSPS  = 7680,                 /* 1920 * 4 = 0.16 s/symbol at 48 kHz */
  FT8_NWAVE = FT8_NSYM * FT8_NSPS,  /* 606,720 samples = 12.64 s */

  FT4_NSYM  = 103,                  /* 16 sync + 87 data symbols */
  FT4_NSPS  = 2304,                 /* 576 * 4 = 0.048 s/symbol at 48 kHz */
  FT4_NWAVE = (FT4_NSYM + 2) * FT4_NSPS /* 241,920 samples = 5.04 s */
};

/* Invoke ft8encode to pack an FT8 or FT4 message into 79 (0..7) or 103 (0..3) tones. */
bool ft8_encode_tones(char const * ft8encode_bin, char const * msg,
                      int tones_out[FT8_NSYM], char * msgsent_out, size_t msgsent_sz,
                      char * err_out, size_t err_sz);
bool ft4_encode_tones(char const * ft8encode_bin, char const * msg,
                      int tones_out[FT4_NSYM], char * msgsent_out, size_t msgsent_sz,
                      char * err_out, size_t err_sz);

/* Generate exact WSJT-X FT8 (bt=2.0, FT8_NWAVE) or FT4 (bt=1.0, FT4_NWAVE) 48 kHz mono S16_LE PCM. */
bool ft8_gen_gfsk(int const tones[FT8_NSYM], double f0_hz, double amp, int16_t * out_pcm);
bool ft4_gen_gfsk(int const tones[FT4_NSYM], double f0_hz, double amp, int16_t * out_pcm);

#endif
