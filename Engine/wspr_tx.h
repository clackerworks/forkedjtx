#ifndef FORKEDJTX_WSPR_TX_H_
#define FORKEDJTX_WSPR_TX_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
  WSPR_NSYM  = 162,
  WSPR_FS    = 48000,
  WSPR_NSPS  = 32768,                       /* 8192 * 4 = 0.682667 s/symbol at 48 kHz */
  WSPR_NWAVE = WSPR_NSYM * WSPR_NSPS        /* 5,308,416 samples = 110.592 s */
};

typedef struct {
  bool tx_enabled;
  bool tx_next;        /* one-shot: force TX on the very next 2-min UTC slot */
  int tx_pct;          /* 0..100 duty cycle percentage */
  int power_dbm;       /* valid WSPR power level: 0,3,7,10,...,60 */
  int tx_freq_hz;      /* 1400..1600 Hz audio offset inside 200 Hz WSPR sub-band */
  int tx_count;        /* total completed WSPR transmissions */
  int consec_tx;       /* consecutive TX slots (anti-hogging guard for pct <= 50) */
  bool send_type3;     /* alternator for compound calls: Type 2 then Type 3 */
  char my_call[32];    /* station callsign (raw) */
  char wspr_call[32];  /* WSPR-normalized callsign (e.g. VE4FEB/W5 -> W5/VE4FEB) */
  char my_grid[8];     /* 4 or 6 char Maidenhead locator */
  char next_msg[48];   /* preview of next packet to transmit */
  char last_msg[48];   /* last transmitted packet */
  bool is_compound;    /* true if WSPR Type 2/3 alternating is required */
} wspr_tx_state_t;

typedef struct {
  uint8_t symbols[WSPR_NSYM];
  double f0_hz;
  double amp;
  double phi;
  size_t pos;          /* 0..WSPR_NWAVE */
  bool active;
} wspr_mod_t;

/* Snap an arbitrary dBm value (0..60) to the nearest legal WSPR power level. */
int wspr_snap_power_dbm(int dbm);

/* Normalize a station callsign for WSPR-2 (e.g. VE4FEB/W5 -> W5/VE4FEB).
 * Sets *is_compound_out = true if Type 2/3 encoding is needed. */
bool wspr_normalize_call(char const * raw_call, char * out, size_t out_sz, bool * is_compound_out);

/* Initialize WSPR TX state and refresh next_msg preview. */
void wspr_tx_init(wspr_tx_state_t * s, char const * my_call, char const * my_grid,
                  int power_dbm, int tx_pct, int tx_freq_hz);
void wspr_tx_set_station(wspr_tx_state_t * s, char const * my_call, char const * my_grid);
void wspr_tx_refresh_preview(wspr_tx_state_t * s);

/* Encode a WSPR-2 message into 162 4-FSK channel symbols (0..3).
 * Supports Type 1 ("K1ABC FN42 37"), Type 2 ("W5/VE4FEB 37"), Type 3 ("<W5/VE4FEB> EM10BF 37"). */
bool wspr_encode_symbols(char const * msg, uint8_t symbols_out[WSPR_NSYM],
                         char * err_out, size_t err_sz);

/* Prepare streaming 48 kHz continuous-phase 4-FSK modulator (zero dynamic allocation). */
void wspr_mod_start(wspr_mod_t * m, uint8_t const symbols[WSPR_NSYM], double f0_hz, double amp);

/* Pull up to `frames` mono S16_LE samples; returns 0 at natural EOF (after WSPR_NWAVE samples). */
size_t wspr_mod_pull(wspr_mod_t * m, int16_t * out, size_t frames);

/* Format WSPR TX state as tab-separated key=value pairs. */
size_t wspr_tx_to_tsv(wspr_tx_state_t const * s, char * out, size_t out_sz);

#endif
