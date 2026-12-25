#include "Engine/engine_config.h"

#include <alsa/asoundlib.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_lower_trim(char * dst, size_t dst_sz, char const * src)
{
  if (!dst || dst_sz == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  while (*src && isspace((unsigned char)*src)) ++src;
  size_t n = strlen(src);
  while (n > 0 && isspace((unsigned char)src[n - 1])) --n;
  if (n >= dst_sz) n = dst_sz - 1;
  for (size_t i = 0; i < n; ++i) dst[i] = (char)tolower((unsigned char)src[i]);
  dst[n] = '\0';
}

static void copy_upper_trim(char * dst, size_t dst_sz, char const * src)
{
  if (!dst || dst_sz == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  while (*src && isspace((unsigned char)*src)) ++src;
  size_t n = strlen(src);
  while (n > 0 && isspace((unsigned char)src[n - 1])) --n;
  if (n >= dst_sz) n = dst_sz - 1;
  for (size_t i = 0; i < n; ++i) dst[i] = (char)toupper((unsigned char)src[i]);
  dst[n] = '\0';
}

static void copy_trim(char * dst, size_t dst_sz, char const * src)
{
  if (!dst || dst_sz == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  while (*src && isspace((unsigned char)*src)) ++src;
  size_t n = strlen(src);
  while (n > 0 && isspace((unsigned char)src[n - 1])) --n;
  if (n >= dst_sz) n = dst_sz - 1;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

static char const * ptt_to_str(ptt_method_t m)
{
  switch (m) {
  case PTT_CAT: return "CAT";
  case PTT_DTR: return "DTR";
  case PTT_RTS: return "RTS";
  default:      return "VOX";
  }
}

static ptt_method_t parse_ptt(char const * raw)
{
  char s[64];
  copy_lower_trim(s, sizeof(s), raw);
  if (strcmp(s, "cat") == 0) return PTT_CAT;
  if (strcmp(s, "dtr") == 0) return PTT_DTR;
  if (strcmp(s, "rts") == 0) return PTT_RTS;
  return PTT_VOX;
}

static char const * split_to_str(split_mode_t m)
{
  switch (m) {
  case SPLIT_RIG:    return "Rig";
  case SPLIT_FAKEIT: return "FakeIt";
  default:           return "None";
  }
}

static split_mode_t parse_split(char const * raw)
{
  char s[64];
  copy_lower_trim(s, sizeof(s), raw);
  if (strcmp(s, "rig") == 0) return SPLIT_RIG;
  if (strcmp(s, "fakeit") == 0 || strcmp(s, "fake_it") == 0) return SPLIT_FAKEIT;
  return SPLIT_NONE;
}

static char const * data_bits_to_str(data_bits_t d)
{
  switch (d) {
  case DATA_BITS_7: return "7";
  case DATA_BITS_8: return "8";
  default:          return "default";
  }
}

static data_bits_t parse_data_bits(char const * raw)
{
  char s[32];
  copy_lower_trim(s, sizeof(s), raw);
  if (strcmp(s, "7") == 0 || strcmp(s, "seven") == 0) return DATA_BITS_7;
  if (strcmp(s, "8") == 0 || strcmp(s, "eight") == 0) return DATA_BITS_8;
  return DATA_BITS_DEFAULT;
}

static char const * stop_bits_to_str(stop_bits_t sb)
{
  switch (sb) {
  case STOP_BITS_1: return "1";
  case STOP_BITS_2: return "2";
  default:          return "default";
  }
}

static stop_bits_t parse_stop_bits(char const * raw)
{
  char s[32];
  copy_lower_trim(s, sizeof(s), raw);
  if (strcmp(s, "1") == 0 || strcmp(s, "one") == 0) return STOP_BITS_1;
  if (strcmp(s, "2") == 0 || strcmp(s, "two") == 0) return STOP_BITS_2;
  return STOP_BITS_DEFAULT;
}

static char const * handshake_to_str(handshake_t h)
{
  switch (h) {
  case HANDSHAKE_NONE:     return "None";
  case HANDSHAKE_XONXOFF:  return "XONXOFF";
  case HANDSHAKE_HARDWARE: return "Hardware";
  default:                 return "default";
  }
}

static handshake_t parse_handshake(char const * raw)
{
  char s[32];
  copy_lower_trim(s, sizeof(s), raw);
  if (strcmp(s, "xonxoff") == 0 || strcmp(s, "xon") == 0) return HANDSHAKE_XONXOFF;
  if (strcmp(s, "hardware") == 0 || strcmp(s, "rtscts") == 0) return HANDSHAKE_HARDWARE;
  if (strcmp(s, "none") == 0) return HANDSHAKE_NONE;
  return HANDSHAKE_DEFAULT;
}

static tx_audio_src_t parse_audio_src(char const * raw)
{
  char s[32];
  copy_lower_trim(s, sizeof(s), raw);
  return strcmp(s, "rear") == 0 ? TX_AUDIO_REAR : TX_AUDIO_FRONT;
}

static char const * data_mode_to_str(data_mode_t m)
{
  switch (m) {
  case DATA_MODE_USB:  return "USB";
  case DATA_MODE_DATA: return "Data";
  default:             return "None";
  }
}

static data_mode_t parse_data_mode(char const * raw)
{
  char s[32];
  copy_lower_trim(s, sizeof(s), raw);
  if (strcmp(s, "usb") == 0) return DATA_MODE_USB;
  if (strcmp(s, "data") == 0) return DATA_MODE_DATA;
  return DATA_MODE_NONE;
}

void engine_config_default_ini_path(char * dst, size_t dst_sz)
{
  char const * xdg = getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) {
    snprintf(dst, dst_sz, "%s/%s", xdg, FORKEDJTX_DEFAULT_CONFIG_REL);
    return;
  }
  char const * home = getenv("HOME");
  snprintf(dst, dst_sz, "%s/.config/%s", (home && *home) ? home : ".", FORKEDJTX_DEFAULT_CONFIG_REL);
}

void engine_config_init(engine_config_t * cfg, char const * ini_path)
{
  memset(cfg, 0, sizeof(*cfg));
  ini_init(&cfg->ini);
  if (ini_path && *ini_path) snprintf(cfg->ini_path, sizeof(cfg->ini_path), "%s", ini_path);
  else engine_config_default_ini_path(cfg->ini_path, sizeof(cfg->ini_path));

  snprintf(cfg->rig_params.rig_name, sizeof(cfg->rig_params.rig_name), "None");
  cfg->rig_params.baud = FORKEDJTX_DEFAULT_BAUD;
  cfg->rig_params.poll_interval = FORKEDJTX_DEFAULT_POLL;
  snprintf(cfg->sound_in_name, sizeof(cfg->sound_in_name), "%s", FORKEDJTX_DEFAULT_IN_DEV);
  snprintf(cfg->sound_out_name, sizeof(cfg->sound_out_name), "%s", FORKEDJTX_DEFAULT_OUT_DEV);
  cfg->audio_in_channel = AUDIO_CH_MONO;
  cfg->audio_out_channel = AUDIO_CH_MONO;
  cfg->rx_bandwidth = 2500;
  cfg->tx_delay = 0.2;
  cfg->wspr_power_dbm = 37;
  cfg->wspr_tx_pct = 20;
  cfg->wspr_tx_freq_hz = 1500;
}

void engine_config_destroy(engine_config_t * cfg)
{
  ini_free(&cfg->ini);
}

void engine_config_load(engine_config_t * cfg)
{
  if (!cfg->ini_path[0]) return;
  ini_load(&cfg->ini, cfg->ini_path);

  copy_upper_trim(cfg->my_callsign, sizeof(cfg->my_callsign), ini_get_str(&cfg->ini, "station", "callsign", ""));
  copy_trim(cfg->my_grid, sizeof(cfg->my_grid), ini_get_str(&cfg->ini, "station", "grid", ""));

  snprintf(cfg->rig_params.rig_name, sizeof(cfg->rig_params.rig_name), "%s",
           ini_get_str(&cfg->ini, "rig", "name", "None"));
  snprintf(cfg->rig_params.serial_port, sizeof(cfg->rig_params.serial_port), "%s",
           ini_get_str(&cfg->ini, "rig", "serial_port", ""));
  snprintf(cfg->rig_params.network_port, sizeof(cfg->rig_params.network_port), "%s",
           ini_get_str(&cfg->ini, "rig", "network_port", ""));
  snprintf(cfg->rig_params.usb_port, sizeof(cfg->rig_params.usb_port), "%s",
           ini_get_str(&cfg->ini, "rig", "usb_port", ""));
  cfg->rig_params.baud = ini_get_int(&cfg->ini, "rig", "baud", FORKEDJTX_DEFAULT_BAUD);
  cfg->rig_params.data_bits = parse_data_bits(ini_get_str(&cfg->ini, "rig", "data_bits", "default"));
  cfg->rig_params.stop_bits = parse_stop_bits(ini_get_str(&cfg->ini, "rig", "stop_bits", "default"));
  cfg->rig_params.handshake = parse_handshake(ini_get_str(&cfg->ini, "rig", "handshake", "default"));
  cfg->rig_params.force_dtr = ini_get_bool(&cfg->ini, "rig", "force_dtr", false);
  cfg->rig_params.dtr_high = ini_get_bool(&cfg->ini, "rig", "dtr", false);
  cfg->rig_params.force_rts = ini_get_bool(&cfg->ini, "rig", "force_rts", false);
  cfg->rig_params.rts_high = ini_get_bool(&cfg->ini, "rig", "rts", false);
  cfg->rig_params.ptt_type = parse_ptt(ini_get_str(&cfg->ini, "rig", "ptt_method", "VOX"));
  snprintf(cfg->rig_params.ptt_port, sizeof(cfg->rig_params.ptt_port), "%s",
           ini_get_str(&cfg->ini, "rig", "ptt_port", ""));
  cfg->rig_params.audio_source = parse_audio_src(ini_get_str(&cfg->ini, "rig", "audio_source", "Front"));
  cfg->rig_params.split_mode = parse_split(ini_get_str(&cfg->ini, "rig", "split_mode", "None"));
  cfg->rig_params.poll_interval = ini_get_int(&cfg->ini, "rig", "poll_interval", FORKEDJTX_DEFAULT_POLL);
  cfg->data_mode = parse_data_mode(ini_get_str(&cfg->ini, "rig", "data_mode", "None"));

  snprintf(cfg->sound_in_name, sizeof(cfg->sound_in_name), "%s",
           ini_get_str(&cfg->ini, "audio", "input", FORKEDJTX_DEFAULT_IN_DEV));
  snprintf(cfg->sound_out_name, sizeof(cfg->sound_out_name), "%s",
           ini_get_str(&cfg->ini, "audio", "output", FORKEDJTX_DEFAULT_OUT_DEV));
  cfg->audio_in_channel = audio_channel_from_str(ini_get_str(&cfg->ini, "audio", "input_channel", "Mono"));
  cfg->audio_out_channel = audio_channel_from_str(ini_get_str(&cfg->ini, "audio", "output_channel", "Mono"));

  cfg->rx_bandwidth = ini_get_int(&cfg->ini, "dsp", "rx_bandwidth", 2500);
  cfg->tx_delay = ini_get_double(&cfg->ini, "dsp", "tx_delay", 0.2);
  cfg->psk_reporter = ini_get_bool(&cfg->ini, "dsp", "psk_reporter", false);
  cfg->cal_intercept = ini_get_double(&cfg->ini, "dsp", "cal_intercept", 0.0);
  cfg->cal_slope_ppm = ini_get_double(&cfg->ini, "dsp", "cal_slope_ppm", 0.0);

  cfg->wspr_power_dbm = ini_get_int(&cfg->ini, "wspr", "power_dbm", 37);
  cfg->wspr_tx_pct = ini_get_int(&cfg->ini, "wspr", "tx_pct", 20);
  cfg->wspr_tx_freq_hz = ini_get_int(&cfg->ini, "wspr", "tx_freq_hz", 1500);
}

void engine_config_save(engine_config_t * cfg)
{
  if (!cfg->ini_path[0]) return;

  ini_set_str(&cfg->ini, "station", "callsign", cfg->my_callsign);
  ini_set_str(&cfg->ini, "station", "grid", cfg->my_grid);

  ini_set_str(&cfg->ini, "rig", "name", cfg->rig_params.rig_name);
  ini_set_str(&cfg->ini, "rig", "serial_port", cfg->rig_params.serial_port);
  ini_set_str(&cfg->ini, "rig", "network_port", cfg->rig_params.network_port);
  ini_set_str(&cfg->ini, "rig", "usb_port", cfg->rig_params.usb_port);
  ini_set_int(&cfg->ini, "rig", "baud", cfg->rig_params.baud);
  ini_set_str(&cfg->ini, "rig", "data_bits", data_bits_to_str(cfg->rig_params.data_bits));
  ini_set_str(&cfg->ini, "rig", "stop_bits", stop_bits_to_str(cfg->rig_params.stop_bits));
  ini_set_str(&cfg->ini, "rig", "handshake", handshake_to_str(cfg->rig_params.handshake));
  ini_set_bool(&cfg->ini, "rig", "force_dtr", cfg->rig_params.force_dtr);
  ini_set_bool(&cfg->ini, "rig", "dtr", cfg->rig_params.dtr_high);
  ini_set_bool(&cfg->ini, "rig", "force_rts", cfg->rig_params.force_rts);
  ini_set_bool(&cfg->ini, "rig", "rts", cfg->rig_params.rts_high);
  ini_set_str(&cfg->ini, "rig", "ptt_method", ptt_to_str(cfg->rig_params.ptt_type));
  ini_set_str(&cfg->ini, "rig", "ptt_port", cfg->rig_params.ptt_port);
  ini_set_str(&cfg->ini, "rig", "audio_source", cfg->rig_params.audio_source == TX_AUDIO_REAR ? "Rear" : "Front");
  ini_set_str(&cfg->ini, "rig", "split_mode", split_to_str(cfg->rig_params.split_mode));
  ini_set_str(&cfg->ini, "rig", "data_mode", data_mode_to_str(cfg->data_mode));
  ini_set_int(&cfg->ini, "rig", "poll_interval", cfg->rig_params.poll_interval);

  ini_set_str(&cfg->ini, "audio", "input", cfg->sound_in_name);
  ini_set_str(&cfg->ini, "audio", "output", cfg->sound_out_name);
  ini_set_str(&cfg->ini, "audio", "input_channel", audio_channel_to_str(cfg->audio_in_channel));
  ini_set_str(&cfg->ini, "audio", "output_channel", audio_channel_to_str(cfg->audio_out_channel));

  ini_set_int(&cfg->ini, "dsp", "rx_bandwidth", cfg->rx_bandwidth);
  ini_set_double(&cfg->ini, "dsp", "tx_delay", cfg->tx_delay);
  ini_set_bool(&cfg->ini, "dsp", "psk_reporter", cfg->psk_reporter);
  ini_set_double(&cfg->ini, "dsp", "cal_intercept", cfg->cal_intercept);
  ini_set_double(&cfg->ini, "dsp", "cal_slope_ppm", cfg->cal_slope_ppm);

  ini_set_int(&cfg->ini, "wspr", "power_dbm", cfg->wspr_power_dbm);
  ini_set_int(&cfg->ini, "wspr", "tx_pct", cfg->wspr_tx_pct);
  ini_set_int(&cfg->ini, "wspr", "tx_freq_hz", cfg->wspr_tx_freq_hz);

  ini_save(&cfg->ini, cfg->ini_path);
}

char const * engine_config_resolve_in(engine_config_t const * cfg)
{
  return cfg->sound_in_name[0] ? cfg->sound_in_name : "default";
}

char const * engine_config_resolve_out(engine_config_t const * cfg)
{
  return cfg->sound_out_name[0] ? cfg->sound_out_name : "default";
}

void engine_config_list_audio(bool capture, audio_dev_list_t * out)
{
  out->count = 0;
  void ** hints = NULL;
  if (snd_device_name_hint(-1, "pcm", &hints) != 0 || !hints) {
    snprintf(out->names[0], sizeof(out->names[0]), "default");
    out->count = 1;
    return;
  }
  char const * reject = capture ? "Output" : "Input";
  for (void ** p = hints; *p && out->count < MAX_AUDIO_DEVS; ++p) {
    char * name = snd_device_name_get_hint(*p, "NAME");
    char * ioid = snd_device_name_get_hint(*p, "IOID");
    if (name && strcmp(name, "null") != 0 && (!ioid || strcmp(ioid, reject) != 0)) {
      bool dup = false;
      for (size_t i = 0; i < out->count; ++i) {
        if (strcmp(out->names[i], name) == 0) { dup = true; break; }
      }
      if (!dup) {
        snprintf(out->names[out->count], sizeof(out->names[out->count]), "%s", name);
        ++out->count;
      }
    }
    free(name);
    free(ioid);
  }
  snd_device_name_free_hint(hints);
  if (out->count == 0) {
    snprintf(out->names[0], sizeof(out->names[0]), "default");
    out->count = 1;
  }
}

freq_hz_t engine_config_apply_cal(engine_config_t const * cfg, freq_hz_t f)
{
  return (freq_hz_t)llround(cfg->cal_intercept + (1.0 + cfg->cal_slope_ppm / 1.0e6) * (double)f);
}

freq_hz_t engine_config_remove_cal(engine_config_t const * cfg, freq_hz_t f)
{
  return (freq_hz_t)llround(((double)f - cfg->cal_intercept) / (1.0 + cfg->cal_slope_ppm / 1.0e6));
}

size_t engine_config_to_kv(engine_config_t const * cfg, char sep, char * out, size_t out_sz)
{
  int n = snprintf(out, out_sz,
      "my_callsign=%s%cmy_grid=%s%crig_name=%s%cserial_port=%s%cbaud=%d%c"
      "ptt_method=%s%csplit_mode=%s%cpoll_interval=%d%csound_in=%s%csound_out=%s%c"
      "audio_in_channel=%s%caudio_out_channel=%s%crx_bandwidth=%d%ctx_delay=%g%cpsk_reporter=%d",
      cfg->my_callsign, sep, cfg->my_grid, sep, cfg->rig_params.rig_name, sep,
      cfg->rig_params.serial_port, sep, cfg->rig_params.baud, sep,
      ptt_to_str(cfg->rig_params.ptt_type), sep, split_to_str(cfg->rig_params.split_mode), sep,
      cfg->rig_params.poll_interval, sep, cfg->sound_in_name, sep, cfg->sound_out_name, sep,
      audio_channel_to_str(cfg->audio_in_channel), sep, audio_channel_to_str(cfg->audio_out_channel), sep,
      cfg->rx_bandwidth, sep, cfg->tx_delay, sep, cfg->psk_reporter ? 1 : 0);
  if (n < 0) return 0;
  return (size_t)n < out_sz ? (size_t)n : (out_sz ? out_sz - 1 : 0);
}

bool engine_config_set_kv(engine_config_t * cfg, char const * key, char const * val)
{
  if (!key || !val) return false;
  if (strcmp(key, "my_callsign") == 0) { copy_upper_trim(cfg->my_callsign, sizeof(cfg->my_callsign), val); return true; }
  if (strcmp(key, "my_grid") == 0) { copy_trim(cfg->my_grid, sizeof(cfg->my_grid), val); return true; }
  if (strcmp(key, "rig_name") == 0) { snprintf(cfg->rig_params.rig_name, sizeof(cfg->rig_params.rig_name), "%s", val); return true; }
  if (strcmp(key, "serial_port") == 0) { snprintf(cfg->rig_params.serial_port, sizeof(cfg->rig_params.serial_port), "%s", val); return true; }
  if (strcmp(key, "network_port") == 0) { snprintf(cfg->rig_params.network_port, sizeof(cfg->rig_params.network_port), "%s", val); return true; }
  if (strcmp(key, "baud") == 0) { cfg->rig_params.baud = atoi(val); return true; }
  if (strcmp(key, "ptt_method") == 0) { cfg->rig_params.ptt_type = parse_ptt(val); return true; }
  if (strcmp(key, "split_mode") == 0) { cfg->rig_params.split_mode = parse_split(val); return true; }
  if (strcmp(key, "poll_interval") == 0) { cfg->rig_params.poll_interval = atoi(val); return true; }
  if (strcmp(key, "sound_in") == 0) { snprintf(cfg->sound_in_name, sizeof(cfg->sound_in_name), "%s", val); return true; }
  if (strcmp(key, "sound_out") == 0) { snprintf(cfg->sound_out_name, sizeof(cfg->sound_out_name), "%s", val); return true; }
  if (strcmp(key, "audio_in_channel") == 0) { cfg->audio_in_channel = audio_channel_from_str(val); return true; }
  if (strcmp(key, "audio_out_channel") == 0) { cfg->audio_out_channel = audio_channel_from_str(val); return true; }
  if (strcmp(key, "rx_bandwidth") == 0) { cfg->rx_bandwidth = atoi(val); return true; }
  if (strcmp(key, "tx_delay") == 0) { cfg->tx_delay = atof(val); return true; }
  if (strcmp(key, "psk_reporter") == 0) {
    cfg->psk_reporter = (strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0 || strcasecmp(val, "on") == 0);
    return true;
  }
  return false;
}
