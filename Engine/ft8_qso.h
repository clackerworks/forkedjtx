#ifndef FORKEDJTX_FT8_QSO_H_
#define FORKEDJTX_FT8_QSO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  QSO_IDLE = 0,
  QSO_CALLING_CQ,  /* Tx6: CQ <MYCALL> [GRID] */
  QSO_CALLING,     /* Tx1: <DX> <MYCALL> [GRID] */
  QSO_REPORT,      /* Tx2: <DX> <MYCALL> <SNR> */
  QSO_RREPORT,     /* Tx3: <DX> <MYCALL> R<SNR> */
  QSO_RR73,        /* Tx4: <DX> <MYCALL> RR73 */
  QSO_SENT73       /* Tx5: <DX> <MYCALL> 73 */
} ft8_qso_state_t;

typedef struct {
  char dx_call[32];
  char dx_grid[16];
  char rpt_sent[16];
  char rpt_rcvd[16];
  uint64_t freq_hz;
  char my_call[32];
  char my_grid[16];
  char date_utc[36]; /* YYYYMMDD */
  char time_utc[36]; /* HHMMSS */
  char mode[16];      /* FT8 or FT4 */
} ft8_qso_log_t;

typedef struct {
  ft8_qso_state_t state;
  bool tx_enabled;      /* Armed to TX on next matching slot */
  bool auto_seq;        /* Auto-advance Tx1..Tx6 on incoming decodes */
  bool tx_even;         /* true = :00/:30 (even), false = :15/:45 (odd) */
  bool hold_tx_freq;    /* Keep current TX offset when answering a station */
  int active_tx_idx;    /* 1..6 (Tx1..Tx6) */
  int tx_cycles;        /* Transmissions sent in current state (watchdog) */
  int watchdog_max;     /* Auto-halt after N repeats (default 6) */
  int logged_count;

  char my_call[32];
  char my_grid[16];
  char cq_modifier[16]; /* Optional directed CQ e.g. "DX", "POTA" */
  char dx_call[32];
  char dx_grid[16];
  char rpt_sent[16];    /* e.g. "-10" or "+02" */
  char rpt_rcvd[16];    /* e.g. "-08" */
  bool qso_logged_this_contact;

  /* Generated standard messages Tx1..Tx6 (index 0..5) */
  char tx_msgs[6][96];
  char active_msg[96];
} ft8_qso_t;

char const * ft8_qso_state_name(ft8_qso_state_t st);
void ft8_qso_init(ft8_qso_t * q, char const * my_call, char const * my_grid);
void ft8_qso_set_station(ft8_qso_t * q, char const * my_call, char const * my_grid);
void ft8_qso_gen_msgs(ft8_qso_t * q);

void ft8_qso_start_cq(ft8_qso_t * q, bool tx_even, char const * modifier);
void ft8_qso_start_call(ft8_qso_t * q, char const * dx_call, char const * dx_grid,
                        int snr, bool tx_even);
void ft8_qso_select_tx(ft8_qso_t * q, int tx_idx);
void ft8_qso_set_custom_msg(ft8_qso_t * q, char const * msg);
void ft8_qso_clear(ft8_qso_t * q);

/* Process an incoming FT8 decode. Returns true if QSO state changed.
 * Sets *should_log = true and populates *log_out if QSO completed. */
bool ft8_qso_on_decode(ft8_qso_t * q, char const * decoded_msg, int snr,
                       uint64_t dial_freq_hz, bool * should_log, ft8_qso_log_t * log_out);

/* Called when a 12.64 s FT8 transmission finishes. Returns true if state changed.
 * Sets *should_log = true when RR73/73 completes the QSO; *watchdog_tripped if halted. */
bool ft8_qso_on_tx_done(ft8_qso_t * q, uint64_t dial_freq_hz,
                        bool * should_log, ft8_qso_log_t * log_out,
                        bool * watchdog_tripped);

bool ft8_adif_append(char const * data_dir, ft8_qso_log_t const * entry);
size_t ft8_qso_to_tsv(ft8_qso_t const * q, char * out, size_t out_sz);

#endif
