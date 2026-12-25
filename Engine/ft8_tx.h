#ifndef FORKEDJTX_FT8_TX_H_
#define FORKEDJTX_FT8_TX_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FT8_NSYM   79
#define FT8_FS     48000
#define FT8_NSPS   7680
#define FT8_NWAVE  (FT8_NSYM * FT8_NSPS) /* 606720 samples = 12.64 s at 48 kHz */

/* Encode an FT8 text message into 79 8-FSK tones (0..7) via standalone ft8encode helper. */
bool ft8_encode_tones(char const * ft8encode_bin, char const * msg,
                      int tones_out[FT8_NSYM], char * msgsent_out, size_t msgsent_sz,
                      char * err_out, size_t err_sz);

/* Generate exact WSJT-X GFSK (bt=2.0) 48 kHz mono S16_LE waveform (FT8_NWAVE samples). */
bool ft8_gen_gfsk(int const tones[FT8_NSYM], double f0_hz, double amp, int16_t * out_pcm);

#endif
