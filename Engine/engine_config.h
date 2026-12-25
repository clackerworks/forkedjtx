#ifndef FORKEDJTX_ENGINE_CONFIG_H_
#define FORKEDJTX_ENGINE_CONFIG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "Audio/audio_channel.h"
#include "Engine/ini_file.h"

typedef uint64_t freq_hz_t;

typedef enum { DATA_BITS_DEFAULT = 0, DATA_BITS_7 = 7, DATA_BITS_8 = 8 } data_bits_t;
typedef enum { STOP_BITS_DEFAULT = 0, STOP_BITS_1 = 1, STOP_BITS_2 = 2 } stop_bits_t;
typedef enum { HANDSHAKE_DEFAULT = 0, HANDSHAKE_NONE, HANDSHAKE_XONXOFF, HANDSHAKE_HARDWARE } handshake_t;
typedef enum { PTT_VOX = 0, PTT_CAT, PTT_DTR, PTT_RTS } ptt_method_t;
typedef enum { TX_AUDIO_FRONT = 0, TX_AUDIO_REAR } tx_audio_src_t;
typedef enum { SPLIT_NONE = 0, SPLIT_RIG, SPLIT_FAKEIT } split_mode_t;
typedef enum { DATA_MODE_NONE = 0, DATA_MODE_USB, DATA_MODE_DATA } data_mode_t;
typedef enum {
  RIG_MODE_UNK = 0, RIG_MODE_CW, RIG_MODE_CWR, RIG_MODE_USB, RIG_MODE_LSB,
  RIG_MODE_FSK, RIG_MODE_FSKR, RIG_MODE_DIG_U, RIG_MODE_DIG_L,
  RIG_MODE_AM, RIG_MODE_FM, RIG_MODE_DIG_FM
} rig_mode_t;

typedef struct {
  char rig_name[128];
  char serial_port[128];
  char network_port[128];
  char usb_port[128];
  int baud;
  data_bits_t data_bits;
  stop_bits_t stop_bits;
  handshake_t handshake;
  bool force_dtr;
  bool dtr_high;
  bool force_rts;
  bool rts_high;
  ptt_method_t ptt_type;
  char ptt_port[128];
  tx_audio_src_t audio_source;
  split_mode_t split_mode;
  int poll_interval;
} rig_params_t;

typedef struct {
  bool online;
  freq_hz_t frequency;
  freq_hz_t tx_frequency;
  rig_mode_t mode;
  bool split;
  bool ptt;
} rig_state_t;

typedef struct {
  char ini_path[512];
  ini_file_t ini;
  char my_callsign[32];
  char my_grid[16];
  rig_params_t rig_params;
  data_mode_t data_mode;
  char sound_in_name[128];
  char sound_out_name[128];
  audio_channel_t audio_in_channel;
  audio_channel_t audio_out_channel;
  int32_t rx_bandwidth;
  double tx_delay;
  bool psk_reporter;
  double cal_intercept;
  double cal_slope_ppm;
  int wspr_power_dbm;
  int wspr_tx_pct;
  int wspr_tx_freq_hz;
} engine_config_t;

#define MAX_AUDIO_DEVS 64
typedef struct {
  char names[MAX_AUDIO_DEVS][128];
  size_t count;
} audio_dev_list_t;

void engine_config_default_ini_path(char * dst, size_t dst_sz);
void engine_config_init(engine_config_t * cfg, char const * ini_path);
void engine_config_destroy(engine_config_t * cfg);
void engine_config_load(engine_config_t * cfg);
void engine_config_save(engine_config_t * cfg);

char const * engine_config_resolve_in(engine_config_t const * cfg);
char const * engine_config_resolve_out(engine_config_t const * cfg);
void engine_config_list_audio(bool capture, audio_dev_list_t * out);

freq_hz_t engine_config_apply_cal(engine_config_t const * cfg, freq_hz_t f);
freq_hz_t engine_config_remove_cal(engine_config_t const * cfg, freq_hz_t f);

size_t engine_config_to_kv(engine_config_t const * cfg, char sep, char * out, size_t out_sz);
bool engine_config_set_kv(engine_config_t * cfg, char const * key, char const * val);

#endif
