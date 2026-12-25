#include "Engine/engine_config.h"

#include <alsa/asoundlib.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int val; char const * name; } enum_map_t;

static enum_map_t const kPttMap[]   = { {PTT_CAT,"CAT"}, {PTT_DTR,"DTR"}, {PTT_RTS,"RTS"}, {PTT_VOX,"VOX"} };
static enum_map_t const kSplitMap[] = { {SPLIT_RIG,"Rig"}, {SPLIT_FAKEIT,"FakeIt"}, {SPLIT_NONE,"None"} };
static enum_map_t const kDbMap[]    = { {DATA_BITS_7,"7"}, {DATA_BITS_8,"8"}, {DATA_BITS_DEFAULT,"default"} };
static enum_map_t const kSbMap[]    = { {STOP_BITS_1,"1"}, {STOP_BITS_2,"2"}, {STOP_BITS_DEFAULT,"default"} };
static enum_map_t const kHsMap[]    = { {HANDSHAKE_NONE,"None"}, {HANDSHAKE_XONXOFF,"XONXOFF"}, {HANDSHAKE_HARDWARE,"Hardware"}, {HANDSHAKE_DEFAULT,"default"} };
static enum_map_t const kDmMap[]    = { {DATA_MODE_USB,"USB"}, {DATA_MODE_DATA,"Data"}, {DATA_MODE_NONE,"None"} };

#define MAP_LEN(a) (sizeof(a) / sizeof((a)[0]))

static char const * enum_to_str(enum_map_t const * m, size_t n, int val, char const * def)
{
  for (size_t i = 0; i < n; ++i) if (m[i].val == val) return m[i].name;
  return def;
}

static int enum_from_str(enum_map_t const * m, size_t n, char const * raw, int def)
{
  if (!raw || !*raw) return def;
  while (*raw && isspace((unsigned char)*raw)) ++raw;
  for (size_t i = 0; i < n; ++i) if (strcasecmp(raw, m[i].name) == 0) return m[i].val;
  return def;
}

static void copy_case_trim(char * dst, size_t dst_sz, char const * src, int case_mode)
{
  if (!dst || dst_sz == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  while (*src && isspace((unsigned char)*src)) ++src;
  size_t n = strlen(src);
  while (n > 0 && isspace((unsigned char)src[n - 1])) --n;
  if (n >= dst_sz) n = dst_sz - 1;
  for (size_t i = 0; i < n; ++i) {
    unsigned char ch = (unsigned char)src[i];
    dst[i] = (case_mode > 0) ? (char)toupper(ch) : (case_mode < 0 ? (char)tolower(ch) : (char)ch);
  }
  dst[n] = '\0';
}

void engine_config_default_ini_path(char * dst, size_t dst_sz)
{
  char const * xdg = getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) { snprintf(dst, dst_sz, "%s/%s", xdg, FORKEDJTX_DEFAULT_CONFIG_REL); return; }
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

void engine_config_destroy(engine_config_t * cfg) { ini_free(&cfg->ini); }

void engine_config_load(engine_config_t * cfg)
{
  if (!cfg->ini_path[0]) return;
  ini_load(&cfg->ini, cfg->ini_path);
  ini_file_t const * ini = &cfg->ini;

  copy_case_trim(cfg->my_callsign, sizeof(cfg->my_callsign), ini_get_str(ini, "station", "callsign", ""), 1);
  copy_case_trim(cfg->my_grid, sizeof(cfg->my_grid), ini_get_str(ini, "station", "grid", ""), 0);

  rig_params_t * r = &cfg->rig_params;
  snprintf(r->rig_name, sizeof(r->rig_name), "%s", ini_get_str(ini, "rig", "name", "None"));
  snprintf(r->serial_port, sizeof(r->serial_port), "%s", ini_get_str(ini, "rig", "serial_port", ""));
  snprintf(r->network_port, sizeof(r->network_port), "%s", ini_get_str(ini, "rig", "network_port", ""));
  r->baud          = ini_get_int(ini, "rig", "baud", FORKEDJTX_DEFAULT_BAUD);
  r->data_bits     = (data_bits_t)enum_from_str(kDbMap, MAP_LEN(kDbMap), ini_get_str(ini, "rig", "data_bits", ""), DATA_BITS_DEFAULT);
  r->stop_bits     = (stop_bits_t)enum_from_str(kSbMap, MAP_LEN(kSbMap), ini_get_str(ini, "rig", "stop_bits", ""), STOP_BITS_DEFAULT);
  r->handshake     = (handshake_t)enum_from_str(kHsMap, MAP_LEN(kHsMap), ini_get_str(ini, "rig", "handshake", ""), HANDSHAKE_DEFAULT);
  r->force_dtr     = ini_get_bool(ini, "rig", "force_dtr", false);
  r->dtr_high      = ini_get_bool(ini, "rig", "dtr", false);
  r->force_rts     = ini_get_bool(ini, "rig", "force_rts", false);
  r->rts_high      = ini_get_bool(ini, "rig", "rts", false);
  r->ptt_type      = (ptt_method_t)enum_from_str(kPttMap, MAP_LEN(kPttMap), ini_get_str(ini, "rig", "ptt_method", ""), PTT_VOX);
  snprintf(r->ptt_port, sizeof(r->ptt_port), "%s", ini_get_str(ini, "rig", "ptt_port", ""));
  r->split_mode    = (split_mode_t)enum_from_str(kSplitMap, MAP_LEN(kSplitMap), ini_get_str(ini, "rig", "split_mode", ""), SPLIT_NONE);
  r->poll_interval = ini_get_int(ini, "rig", "poll_interval", FORKEDJTX_DEFAULT_POLL);
  cfg->data_mode   = (data_mode_t)enum_from_str(kDmMap, MAP_LEN(kDmMap), ini_get_str(ini, "rig", "data_mode", ""), DATA_MODE_NONE);

  snprintf(cfg->sound_in_name, sizeof(cfg->sound_in_name), "%s", ini_get_str(ini, "audio", "input", FORKEDJTX_DEFAULT_IN_DEV));
  snprintf(cfg->sound_out_name, sizeof(cfg->sound_out_name), "%s", ini_get_str(ini, "audio", "output", FORKEDJTX_DEFAULT_OUT_DEV));
  cfg->audio_in_channel  = audio_channel_from_str(ini_get_str(ini, "audio", "input_channel", "Mono"));
  cfg->audio_out_channel = audio_channel_from_str(ini_get_str(ini, "audio", "output_channel", "Mono"));

  cfg->rx_bandwidth    = ini_get_int(ini, "dsp", "rx_bandwidth", 2500);
  cfg->tx_delay        = ini_get_double(ini, "dsp", "tx_delay", 0.2);
  cfg->wspr_power_dbm  = ini_get_int(ini, "wspr", "power_dbm", 37);
  cfg->wspr_tx_pct     = ini_get_int(ini, "wspr", "tx_pct", 20);
  cfg->wspr_tx_freq_hz = ini_get_int(ini, "wspr", "tx_freq_hz", 1500);
}

void engine_config_save(engine_config_t * cfg)
{
  if (!cfg->ini_path[0]) return;
  ini_file_t * ini = &cfg->ini;
  rig_params_t const * r = &cfg->rig_params;

  ini_set_str(ini, "station", "callsign", cfg->my_callsign);
  ini_set_str(ini, "station", "grid", cfg->my_grid);

  ini_set_str(ini, "rig", "name", r->rig_name);
  ini_set_str(ini, "rig", "serial_port", r->serial_port);
  ini_set_str(ini, "rig", "network_port", r->network_port);
  ini_set_int(ini, "rig", "baud", r->baud);
  ini_set_str(ini, "rig", "data_bits", enum_to_str(kDbMap, MAP_LEN(kDbMap), r->data_bits, "default"));
  ini_set_str(ini, "rig", "stop_bits", enum_to_str(kSbMap, MAP_LEN(kSbMap), r->stop_bits, "default"));
  ini_set_str(ini, "rig", "handshake", enum_to_str(kHsMap, MAP_LEN(kHsMap), r->handshake, "default"));
  ini_set_bool(ini, "rig", "force_dtr", r->force_dtr);
  ini_set_bool(ini, "rig", "dtr", r->dtr_high);
  ini_set_bool(ini, "rig", "force_rts", r->force_rts);
  ini_set_bool(ini, "rig", "rts", r->rts_high);
  ini_set_str(ini, "rig", "ptt_method", enum_to_str(kPttMap, MAP_LEN(kPttMap), r->ptt_type, "VOX"));
  ini_set_str(ini, "rig", "ptt_port", r->ptt_port);
  ini_set_str(ini, "rig", "split_mode", enum_to_str(kSplitMap, MAP_LEN(kSplitMap), r->split_mode, "None"));
  ini_set_str(ini, "rig", "data_mode", enum_to_str(kDmMap, MAP_LEN(kDmMap), cfg->data_mode, "None"));
  ini_set_int(ini, "rig", "poll_interval", r->poll_interval);

  ini_set_str(ini, "audio", "input", cfg->sound_in_name);
  ini_set_str(ini, "audio", "output", cfg->sound_out_name);
  ini_set_str(ini, "audio", "input_channel", audio_channel_to_str(cfg->audio_in_channel));
  ini_set_str(ini, "audio", "output_channel", audio_channel_to_str(cfg->audio_out_channel));

  ini_set_int(ini, "dsp", "rx_bandwidth", cfg->rx_bandwidth);
  ini_set_double(ini, "dsp", "tx_delay", cfg->tx_delay);
  ini_set_int(ini, "wspr", "power_dbm", cfg->wspr_power_dbm);
  ini_set_int(ini, "wspr", "tx_pct", cfg->wspr_tx_pct);
  ini_set_int(ini, "wspr", "tx_freq_hz", cfg->wspr_tx_freq_hz);
  ini_save(ini, cfg->ini_path);
}

char const * engine_config_resolve_in(engine_config_t const * cfg)  { return cfg->sound_in_name[0]  ? cfg->sound_in_name  : "default"; }
char const * engine_config_resolve_out(engine_config_t const * cfg) { return cfg->sound_out_name[0] ? cfg->sound_out_name : "default"; }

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
      for (size_t i = 0; i < out->count; ++i)
        if (strcmp(out->names[i], name) == 0) { dup = true; break; }
      if (!dup) snprintf(out->names[out->count++], sizeof(out->names[0]), "%s", name);
    }
    free(name);
    free(ioid);
  }
  snd_device_name_free_hint(hints);
  if (out->count == 0) { snprintf(out->names[0], sizeof(out->names[0]), "default"); out->count = 1; }
}

size_t engine_config_to_kv(engine_config_t const * cfg, char sep, char * out, size_t out_sz)
{
  rig_params_t const * r = &cfg->rig_params;
  int n = snprintf(out, out_sz,
      "my_callsign=%s%cmy_grid=%s%crig_name=%s%cserial_port=%s%cbaud=%d%c"
      "ptt_method=%s%csplit_mode=%s%cpoll_interval=%d%csound_in=%s%csound_out=%s%c"
      "audio_in_channel=%s%caudio_out_channel=%s%crx_bandwidth=%d%ctx_delay=%g",
      cfg->my_callsign, sep, cfg->my_grid, sep, r->rig_name, sep, r->serial_port, sep, r->baud, sep,
      enum_to_str(kPttMap, MAP_LEN(kPttMap), r->ptt_type, "VOX"), sep,
      enum_to_str(kSplitMap, MAP_LEN(kSplitMap), r->split_mode, "None"), sep,
      r->poll_interval, sep, cfg->sound_in_name, sep, cfg->sound_out_name, sep,
      audio_channel_to_str(cfg->audio_in_channel), sep, audio_channel_to_str(cfg->audio_out_channel), sep,
      cfg->rx_bandwidth, sep, cfg->tx_delay);
  if (n < 0) return 0;
  return (size_t)n < out_sz ? (size_t)n : (out_sz ? out_sz - 1 : 0);
}

bool engine_config_set_kv(engine_config_t * cfg, char const * key, char const * val)
{
  if (!key || !val) return false;
  rig_params_t * r = &cfg->rig_params;
  if (strcmp(key, "my_callsign") == 0)      { copy_case_trim(cfg->my_callsign, sizeof(cfg->my_callsign), val, 1); return true; }
  if (strcmp(key, "my_grid") == 0)          { copy_case_trim(cfg->my_grid, sizeof(cfg->my_grid), val, 0); return true; }
  if (strcmp(key, "rig_name") == 0)         { snprintf(r->rig_name, sizeof(r->rig_name), "%s", val); return true; }
  if (strcmp(key, "serial_port") == 0)      { snprintf(r->serial_port, sizeof(r->serial_port), "%s", val); return true; }
  if (strcmp(key, "network_port") == 0)     { snprintf(r->network_port, sizeof(r->network_port), "%s", val); return true; }
  if (strcmp(key, "baud") == 0)             { r->baud = atoi(val); return true; }
  if (strcmp(key, "ptt_method") == 0)       { r->ptt_type = (ptt_method_t)enum_from_str(kPttMap, MAP_LEN(kPttMap), val, PTT_VOX); return true; }
  if (strcmp(key, "split_mode") == 0)       { r->split_mode = (split_mode_t)enum_from_str(kSplitMap, MAP_LEN(kSplitMap), val, SPLIT_NONE); return true; }
  if (strcmp(key, "poll_interval") == 0)    { r->poll_interval = atoi(val); return true; }
  if (strcmp(key, "sound_in") == 0)         { snprintf(cfg->sound_in_name, sizeof(cfg->sound_in_name), "%s", val); return true; }
  if (strcmp(key, "sound_out") == 0)        { snprintf(cfg->sound_out_name, sizeof(cfg->sound_out_name), "%s", val); return true; }
  if (strcmp(key, "audio_in_channel") == 0) { cfg->audio_in_channel = audio_channel_from_str(val); return true; }
  if (strcmp(key, "audio_out_channel") == 0){ cfg->audio_out_channel = audio_channel_from_str(val); return true; }
  if (strcmp(key, "rx_bandwidth") == 0)     { cfg->rx_bandwidth = atoi(val); return true; }
  if (strcmp(key, "tx_delay") == 0)         { cfg->tx_delay = atof(val); return true; }
  return false;
}
