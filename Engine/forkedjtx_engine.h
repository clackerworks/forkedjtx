#ifndef FORKEDJTX_ENGINE_H_
#define FORKEDJTX_ENGINE_H_

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "commons.h"
#include "config.h"
#include "Audio/soundin.h"
#include "Audio/soundout.h"
#include "Detector/detector.h"
#include "Engine/engine_config.h"
#include "Engine/posix_shm.h"
#include "Engine/rig_controller.h"
#include "Engine/tone_gen.h"
#include "Engine/ft8_qso.h"
#include "Engine/wspr_tx.h"
#include "Engine/ft8_tx.h"

struct rfftf_plan_i;

typedef __typeof__(((dec_data_t *)0)->params) dec_params_t;

#define ENGINE_SPECTRUM_FFT_SIZE 2048
#define ENGINE_SPECTRUM_BINS     512
#define ENGINE_MAX_RECENT        200
#define ENGINE_MAX_SEEN          256

typedef struct {
  char utc[16];
  int snr;
  double dt;
  int freq_hz;
  char mode[16];
  char message[128];
  freq_hz_t dial_freq_hz;
  bool is_cq;
  char raw[192];
  double rf_freq_mhz;
  int drift;
  char callsign[32];
  char grid[16];
  int power_dbm;
} decoded_msg_t;

typedef struct {
  bool running;
  char mode[16];
  int decode_depth;
  double tr_period;
  freq_hz_t dial_freq_hz;
  int rx_freq_hz;
  int tx_freq_hz;
  double rx_level_db;
  bool transmitting;
  bool rig_online;
  bool ptt;
  size_t recent_decodes_count;
} engine_status_t;

typedef struct {
  void * ctx;
  void (*on_started)(void * ctx);
  void (*on_stopped)(void * ctx);
  void (*on_rig_state)(void * ctx, rig_state_t const * st);
  void (*on_rx_level)(void * ctx, double db);
  void (*on_spectrum)(void * ctx, uint8_t const * bins, size_t nbins, float df_hz, float min_db, float max_db);
  void (*on_decode)(void * ctx, decoded_msg_t const * msg);
  void (*on_decode_finished)(void * ctx, int total_in_period);
  void (*on_tx_state)(void * ctx, bool transmitting);
  void (*on_status)(void * ctx, char const * msg);
  void (*on_error)(void * ctx, char const * err);
  void (*on_qso_state)(void * ctx, ft8_qso_t const * qso);
  void (*on_qso_logged)(void * ctx, ft8_qso_log_t const * entry);
  void (*on_wspr_tx_state)(void * ctx, wspr_tx_state_t const * wspr);
} engine_callbacks_t;

typedef void (*child_line_cb)(void * ctx, char const * line);
typedef void (*child_exit_cb)(void * ctx, int exit_code);

typedef struct {
  atomic_int pid;
  int stdout_fd;
  int stderr_fd;
  bool thread_started;
  pthread_t reader;
  child_line_cb on_stdout;
  child_line_cb on_stderr;
  child_exit_cb on_exit;
  void * cb_ctx;
} child_proc_t;

typedef struct {
  engine_config_t * config;
  rig_controller_t rig;
  sound_in_t sound_in;
  sound_out_t sound_out;
  detector_t detector;
  tone_gen_t tone_gen;

  posix_shm_t mem_jt9;
  child_proc_t proc_jt9;
  child_proc_t proc_wsprd;
  char temp_dir[256];
  char shm_key[64];
  char jt9_path[256];
  char wsprd_path[256];
  char ft8encode_path[256];
  char data_dir[256];

  pthread_mutex_t state_mu;
  char mode_name[16];
  double tr_period;
  atomic_int decode_depth;
  atomic_int rx_freq_hz;
  atomic_int tx_freq_hz;
  int nfa;
  int nfb;
  int samples_per_fft;
  freq_hz_t dial_freq_hz;
  rig_state_t last_rig_state;
  audio_dev_list_t cached_inputs;
  audio_dev_list_t cached_outputs;

  bool use_rig;
  atomic_bool running;
  atomic_bool transmitting;
  atomic_int last_rx_db_x10;
  atomic_int last_ihsym;

  /* Decode / jt9 sync */
  pthread_mutex_t decode_mu;
  bool decoder_busy;
  int active_period_utc;
  int decodes_in_period;
  char seen_lines[ENGINE_MAX_SEEN][192];
  size_t seen_count;
  bool has_pending_decode;
  dec_params_t pending_params;
  int pending_kin;
  double pending_rx_db;
  short int * pending_d2;
  size_t pending_d2_cap;

  /* WSPR state */
  pthread_mutex_t wspr_mu;
  bool wspr_running;
  int64_t last_wspr_slot;
  char wspr_active_wav[320];
  freq_hz_t wspr_decode_dial_hz;
  int wspr_decodes_in_cycle;
  int64_t last_wspr_tx_slot;
  wspr_tx_state_t wspr_tx;
  wspr_mod_t wspr_mod;
  atomic_bool tx_is_wspr;

  /* Recent decodes ring */
  pthread_mutex_t recent_mu;
  decoded_msg_t recent[ENGINE_MAX_RECENT];
  size_t recent_head;
  size_t recent_count;

  /* PocketFFT spectrum (capture thread only) */
  float * fft_in;
  float (*fft_out)[2];
  struct rfftf_plan_i * fft_plan;
  float hann_win[ENGINE_SPECTRUM_FFT_SIZE];

  /* FT8 QSO state machine & timed TX scheduler */
  pthread_mutex_t qso_mu;
  ft8_qso_t qso;
  int16_t * tx_pcm;
  atomic_size_t tx_pcm_pos;
  atomic_size_t tx_pcm_len;
  atomic_bool tx_pcm_active;
  atomic_bool tx_sched_stop;
  bool tx_sched_started;
  pthread_t tx_sched_thread;

  /* Callbacks */
  pthread_mutex_t cb_mu;
  engine_callbacks_t cbs;
} forkedjtx_engine_t;

void decoded_msg_to_tsv(decoded_msg_t const * m, char * out, size_t out_sz);

void engine_init(forkedjtx_engine_t * e, engine_config_t * cfg);
void engine_destroy(forkedjtx_engine_t * e);
void engine_set_callbacks(forkedjtx_engine_t * e, engine_callbacks_t const * cbs);

void engine_set_jt9_path(forkedjtx_engine_t * e, char const * path);
void engine_set_wsprd_path(forkedjtx_engine_t * e, char const * path);
void engine_set_data_dir(forkedjtx_engine_t * e, char const * dir);
void engine_set_mode(forkedjtx_engine_t * e, char const * mode);
void engine_set_depth(forkedjtx_engine_t * e, int depth);
void engine_set_rx_tx_freq(forkedjtx_engine_t * e, int rx_hz, int tx_hz);
void engine_set_band_limits(forkedjtx_engine_t * e, int low_hz, int high_hz);
void engine_set_use_rig(forkedjtx_engine_t * e, bool enable);

bool engine_start(forkedjtx_engine_t * e);
void engine_stop(forkedjtx_engine_t * e);

void engine_set_dial_freq(forkedjtx_engine_t * e, freq_hz_t hz);
void engine_set_ptt(forkedjtx_engine_t * e, bool on);
void engine_start_tune(forkedjtx_engine_t * e, double audio_hz);
void engine_stop_tune(forkedjtx_engine_t * e);
void engine_halt_tx(forkedjtx_engine_t * e);

void engine_qso_get(forkedjtx_engine_t * e, ft8_qso_t * out);
void engine_qso_cq(forkedjtx_engine_t * e, bool tx_even, char const * modifier);
void engine_qso_call(forkedjtx_engine_t * e, char const * dx_call, char const * dx_grid,
                     int snr, bool tx_even, int rx_hz);
void engine_qso_set_enable(forkedjtx_engine_t * e, bool enable);
void engine_qso_set_options(forkedjtx_engine_t * e, int auto_seq, int tx_even, int hold_tx);
void engine_qso_select_tx(forkedjtx_engine_t * e, int tx_idx);
void engine_qso_set_msg(forkedjtx_engine_t * e, char const * msg);
void engine_qso_clear(forkedjtx_engine_t * e);

void engine_wspr_get(forkedjtx_engine_t * e, wspr_tx_state_t * out);
void engine_wspr_set_enable(forkedjtx_engine_t * e, bool enable);
void engine_wspr_set_tx_next(forkedjtx_engine_t * e, bool enable);
void engine_wspr_set_pct(forkedjtx_engine_t * e, int pct);
void engine_wspr_set_power(forkedjtx_engine_t * e, int dbm);
void engine_wspr_set_freq(forkedjtx_engine_t * e, int hz);
void engine_refresh_station(forkedjtx_engine_t * e);

void engine_get_status(forkedjtx_engine_t * e, engine_status_t * out);
size_t engine_get_recent_decodes(forkedjtx_engine_t * e, int limit, decoded_msg_t * out, size_t max_out);
void engine_get_cached_audio(forkedjtx_engine_t * e, audio_dev_list_t * ins, audio_dev_list_t * outs);

#endif
