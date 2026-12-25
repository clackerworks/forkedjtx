#include "Engine/daemon_server.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "config.h"

static int64_t now_utc_ms(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void cbuf_free(cbuf_t * b)
{
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

static bool cbuf_append(cbuf_t * b, char const * src, size_t n)
{
  if (n == 0) return true;
  if (b->len + n + 1 > b->cap) {
    size_t ncap = b->cap ? b->cap * 2 : 1024;
    while (ncap < b->len + n + 1) ncap *= 2;
    char * p = (char *)realloc(b->data, ncap);
    if (!p) return false;
    b->data = p;
    b->cap = ncap;
  }
  memcpy(b->data + b->len, src, n);
  b->len += n;
  b->data[b->len] = '\0';
  return true;
}

static void cbuf_consume(cbuf_t * b, size_t n)
{
  if (n >= b->len) { b->len = 0; if (b->data) b->data[0] = '\0'; return; }
  memmove(b->data, b->data + n, b->len - n);
  b->len -= n;
  b->data[b->len] = '\0';
}

static char * xstrdup(char const * s)
{
  size_t n = strlen(s ? s : "");
  char * p = (char *)malloc(n + 1);
  if (p) memcpy(p, s ? s : "", n + 1);
  return p;
}

static void sanitize_str(char const * src, char * dst, size_t dst_sz)
{
  size_t i = 0;
  for (; src && src[i] && i + 1 < dst_sz; ++i) {
    char c = src[i];
    dst[i] = (c == '\t' || c == '\r' || c == '\n') ? ' ' : c;
  }
  dst[i] = '\0';
}

static bool parse_on_off(char const * s, bool def)
{
  if (!s || !*s) return def;
  if (strcmp(s, "1") == 0 || strcasecmp(s, "on") == 0 ||
      strcasecmp(s, "true") == 0 || strcasecmp(s, "yes") == 0) return true;
  if (strcmp(s, "0") == 0 || strcasecmp(s, "off") == 0 ||
      strcasecmp(s, "false") == 0 || strcasecmp(s, "no") == 0) return false;
  return def;
}

static void base64_encode(uint8_t const * data, size_t len, char * out)
{
  static char const kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0;
  for (size_t i = 0; i < len; i += 3) {
    uint32_t v = ((uint32_t)data[i]) << 16;
    if (i + 1 < len) v |= ((uint32_t)data[i + 1]) << 8;
    if (i + 2 < len) v |= (uint32_t)data[i + 2];
    out[o++] = kTab[(v >> 18) & 0x3fu];
    out[o++] = kTab[(v >> 12) & 0x3fu];
    out[o++] = (i + 1 < len) ? kTab[(v >> 6) & 0x3fu] : '=';
    out[o++] = (i + 2 < len) ? kTab[v & 0x3fu] : '=';
  }
  out[o] = '\0';
}

static void daemon_log(daemon_server_t * d, char const * msg)
{
  if (d->on_log) d->on_log(d->log_ctx, msg);
}

static void poke_wakeup(daemon_server_t * d)
{
  if (d->wakeup_fd >= 0) {
    uint64_t one = 1;
    ssize_t ig = write(d->wakeup_fd, &one, sizeof(one));
    (void)ig;
  }
}

static void enqueue_event(daemon_server_t * d, bool is_spectrum, char const * line)
{
  pthread_mutex_lock(&d->out_mu);
  if (d->out_count >= DAEMON_EVENT_Q_CAP) {
    if (is_spectrum) {
      pthread_mutex_unlock(&d->out_mu);
      return;
    }
    free(d->out_ring[d->out_head].line);
    d->out_head = (d->out_head + 1) % DAEMON_EVENT_Q_CAP;
    --d->out_count;
  }
  size_t tail = (d->out_head + d->out_count) % DAEMON_EVENT_Q_CAP;
  d->out_ring[tail].is_spectrum = is_spectrum;
  d->out_ring[tail].line = xstrdup(line);
  ++d->out_count;
  pthread_mutex_unlock(&d->out_mu);
  poke_wakeup(d);
}

/* --- Engine event callbacks --- */
static void cb_rig_state(void * ctx, rig_state_t const * st)
{
  char buf[128];
  snprintf(buf, sizeof(buf), "event\trig\tonline=%d\tfreq=%llu\tptt=%d",
           st->online ? 1 : 0, (unsigned long long)st->frequency, st->ptt ? 1 : 0);
  enqueue_event((daemon_server_t *)ctx, false, buf);
}

static void cb_rx_level(void * ctx, double db)
{
  char buf[64];
  snprintf(buf, sizeof(buf), "event\trx_level\t%.1f", round(db * 10.0) / 10.0);
  enqueue_event((daemon_server_t *)ctx, false, buf);
}

static void cb_spectrum(void * ctx, uint8_t const * bins, size_t nbins,
                        float df_hz, float min_db, float max_db)
{
  char line[1024];
  int n = snprintf(line, sizeof(line), "event\tspectrum\t%.6f\t%.1f\t%.1f\t", df_hz, min_db, max_db);
  if (n > 0 && (size_t)n + ((nbins + 2) / 3) * 4 + 1 < sizeof(line)) {
    base64_encode(bins, nbins, line + n);
    enqueue_event((daemon_server_t *)ctx, true, line);
  }
}

static void cb_decode(void * ctx, decoded_msg_t const * msg)
{
  daemon_server_t * d = (daemon_server_t *)ctx;
  char logbuf[256];
  snprintf(logbuf, sizeof(logbuf), "[decode] %s", msg->raw);
  daemon_log(d, logbuf);

  char tsv[512], line[540];
  decoded_msg_to_tsv(msg, tsv, sizeof(tsv));
  snprintf(line, sizeof(line), "event\tdecode\t%s", tsv);
  enqueue_event(d, false, line);
}

static void cb_decode_finished(void * ctx, int total)
{
  char buf[64];
  snprintf(buf, sizeof(buf), "event\tdecode_finished\t%d", total);
  enqueue_event((daemon_server_t *)ctx, false, buf);
}

static void cb_tx_state(void * ctx, bool tx)
{
  enqueue_event((daemon_server_t *)ctx, false, tx ? "event\ttx\t1" : "event\ttx\t0");
}

static void cb_status(void * ctx, char const * msg)
{
  daemon_server_t * d = (daemon_server_t *)ctx;
  char logbuf[320], clean[280], line[320];
  snprintf(logbuf, sizeof(logbuf), "[engine] %s", msg);
  daemon_log(d, logbuf);
  sanitize_str(msg, clean, sizeof(clean));
  snprintf(line, sizeof(line), "event\tstatus\t%s", clean);
  enqueue_event(d, false, line);
}

static void cb_error(void * ctx, char const * err)
{
  daemon_server_t * d = (daemon_server_t *)ctx;
  char logbuf[320], clean[280], line[320];
  snprintf(logbuf, sizeof(logbuf), "[error] %s", err);
  daemon_log(d, logbuf);
  sanitize_str(err, clean, sizeof(clean));
  snprintf(line, sizeof(line), "event\terror\t%s", clean);
  enqueue_event(d, false, line);
}

static void cb_qso_state(void * ctx, ft8_qso_t const * qso)
{
  char tsv[1024], line[1088];
  ft8_qso_to_tsv(qso, tsv, sizeof(tsv));
  snprintf(line, sizeof(line), "event\tqso\t%s", tsv);
  enqueue_event((daemon_server_t *)ctx, false, line);
}

static void cb_qso_logged(void * ctx, ft8_qso_log_t const * e)
{
  char line[256];
  snprintf(line, sizeof(line), "event\tqso_logged\t%s\t%s\t%s\t%s\t%llu\t%s\t%s",
           e->dx_call, e->dx_grid, e->rpt_sent, e->rpt_rcvd,
           (unsigned long long)e->freq_hz, e->date_utc, e->time_utc);
  enqueue_event((daemon_server_t *)ctx, false, line);
}

static void cb_wspr_tx_state(void * ctx, wspr_tx_state_t const * wspr)
{
  char tsv[512], line[576];
  wspr_tx_to_tsv(wspr, tsv, sizeof(tsv));
  snprintf(line, sizeof(line), "event\twspr_tx\t%s", tsv);
  enqueue_event((daemon_server_t *)ctx, false, line);
}

/* --- Client I/O & command dispatch --- */
static void send_line(daemon_client_t * c, char const * line, bool droppable)
{
  if (droppable && c->tx.len > 65536) return;
  cbuf_append(&c->tx, line, strlen(line));
  cbuf_append(&c->tx, "\n", 1);
}

static bool flush_client(daemon_client_t * c)
{
  while (c->tx.len > 0) {
    ssize_t n = send(c->fd, c->tx.data, c->tx.len, MSG_NOSIGNAL);
    if (n > 0) cbuf_consume(&c->tx, (size_t)n);
    else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
    else if (n < 0 && errno == EINTR) continue;
    else return false;
  }
  return true;
}

static bool handle_command(daemon_server_t * d, daemon_client_t * c, char const * raw)
{
  char cmd[32] = "";
  int pos = 0;
  if (sscanf(raw, "%31s%n", cmd, &pos) < 1) return true;
  for (char * p = cmd; *p; ++p) *p = (char)tolower((unsigned char)*p);
  char const * rest = raw + pos;
  while (*rest && isspace((unsigned char)*rest)) ++rest;

  if (!d->engine) { send_line(c, "err engine unavailable", false); return true; }

  if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
    send_line(c, "ok bye", false);
    return false;
  }
  if (strcmp(cmd, "help") == 0) {
    send_line(c, "ok commands: ping status config set save decodes start stop mode depth rxfreq freq ptt tune halt qso spectrum events watch quit", false);
    return true;
  }
  if (strcmp(cmd, "ping") == 0) {
    char buf[64];
    snprintf(buf, sizeof(buf), "ok pong %lld", (long long)now_utc_ms());
    send_line(c, buf, false);
    return true;
  }
  if (strcmp(cmd, "status") == 0) {
    engine_status_t s;
    engine_get_status(d->engine, &s);
    char buf[384];
    snprintf(buf, sizeof(buf),
             "ok running=%d mode=%s depth=%d tr_period=%.1f dial=%llu rx=%d tx=%d "
             "rx_db=%.1f tx_active=%d rig_online=%d ptt=%d decodes=%zu clients=%zu "
             "spectrum=%d events=%d version=%s",
             s.running ? 1 : 0, s.mode, s.decode_depth, s.tr_period,
             (unsigned long long)s.dial_freq_hz, s.rx_freq_hz, s.tx_freq_hz,
             s.rx_level_db, s.transmitting ? 1 : 0, s.rig_online ? 1 : 0, s.ptt ? 1 : 0,
             s.recent_decodes_count, d->client_count,
             c->spectrum_subscribed ? 1 : 0, c->events_subscribed ? 1 : 0, FORKEDJTX_VERSION);
    send_line(c, buf, false);
    return true;
  }
  if (strcmp(cmd, "config") == 0) {
    char line[4096];
    size_t off = (size_t)snprintf(line, sizeof(line), "ok");
    if (d->engine->config) {
      line[off++] = '\t';
      off += engine_config_to_kv(d->engine->config, '\t', line + off, sizeof(line) - off);
    }
    audio_dev_list_t ins, outs;
    engine_get_cached_audio(d->engine, &ins, &outs);
    off += (size_t)snprintf(line + off, sizeof(line) - off, "\taudio_inputs=");
    for (size_t i = 0; i < ins.count && off + 2 < sizeof(line); ++i) {
      off += (size_t)snprintf(line + off, sizeof(line) - off, "%s%s", i ? "|" : "", ins.names[i]);
    }
    off += (size_t)snprintf(line + off, sizeof(line) - off, "\taudio_outputs=");
    for (size_t i = 0; i < outs.count && off + 2 < sizeof(line); ++i) {
      off += (size_t)snprintf(line + off, sizeof(line) - off, "%s%s", i ? "|" : "", outs.names[i]);
    }
    send_line(c, line, false);
    return true;
  }
  if (strcmp(cmd, "set") == 0) {
    if (!d->engine->config) { send_line(c, "err config unavailable", false); return true; }
    char key[64] = "";
    int kpos = 0;
    if (sscanf(rest, "%63s%n", key, &kpos) < 1) {
      send_line(c, "err usage: set <key> <value>", false);
      return true;
    }
    char val[256];
    snprintf(val, sizeof(val), "%s", rest + kpos);
    char * vtrim = str_trim_inplace(val);
    if (!engine_config_set_kv(d->engine->config, key, vtrim)) {
      char ebuf[128];
      snprintf(ebuf, sizeof(ebuf), "err unknown config key: %s", key);
      send_line(c, ebuf, false);
      return true;
    }
    char okbuf[340];
    snprintf(okbuf, sizeof(okbuf), "ok %s=%s", key, vtrim);
    send_line(c, okbuf, false);
    return true;
  }
  if (strcmp(cmd, "save") == 0) {
    if (!d->engine->config) { send_line(c, "err config unavailable", false); return true; }
    engine_config_save(d->engine->config);
    send_line(c, "ok saved", false);
    return true;
  }
  if (strcmp(cmd, "decodes") == 0) {
    int limit = (*rest) ? atoi(rest) : 100;
    decoded_msg_t * list = (decoded_msg_t *)malloc(ENGINE_MAX_RECENT * sizeof(decoded_msg_t));
    size_t n = list ? engine_get_recent_decodes(d->engine, limit, list, ENGINE_MAX_RECENT) : 0;
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "ok count=%zu", n);
    send_line(c, hdr, false);
    char tsv[512], line[540];
    for (size_t i = 0; i < n; ++i) {
      decoded_msg_to_tsv(&list[i], tsv, sizeof(tsv));
      snprintf(line, sizeof(line), "decode\t%s", tsv);
      send_line(c, line, false);
    }
    free(list);
    send_line(c, "end", false);
    return true;
  }
  if (strcmp(cmd, "start") == 0) {
    bool ok = engine_start(d->engine);
    send_line(c, ok ? "ok running=1" : "ok running=0", false);
    return true;
  }
  if (strcmp(cmd, "stop") == 0) {
    engine_stop(d->engine);
    send_line(c, "ok running=0", false);
    return true;
  }
  if (strcmp(cmd, "mode") == 0) {
    char m[16] = "";
    if (sscanf(rest, "%15s", m) < 1) { send_line(c, "err missing mode (FT8|FT4|WSPR)", false); return true; }
    engine_set_mode(d->engine, m);
    engine_status_t s;
    engine_get_status(d->engine, &s);
    char resp[96], ev[96];
    snprintf(resp, sizeof(resp), "ok mode=%s tr_period=%.1f", s.mode, s.tr_period);
    snprintf(ev, sizeof(ev), "event\tmode\t%s\t%.1f", s.mode, s.tr_period);
    send_line(c, resp, false);
    enqueue_event(d, false, ev);
    return true;
  }
  if (strcmp(cmd, "depth") == 0) {
    if (!*rest) { send_line(c, "err missing depth (1..3)", false); return true; }
    engine_set_depth(d->engine, atoi(rest));
    engine_status_t s;
    engine_get_status(d->engine, &s);
    char resp[64];
    snprintf(resp, sizeof(resp), "ok depth=%d", s.decode_depth);
    send_line(c, resp, false);
    return true;
  }
  if (strcmp(cmd, "rxfreq") == 0) {
    int rx = 0, tx = 0;
    int got = sscanf(rest, "%d %d", &rx, &tx);
    if (got < 1) { send_line(c, "err missing rx_hz", false); return true; }
    if (got == 1) tx = rx;
    engine_set_rx_tx_freq(d->engine, rx, tx);
    char resp[64];
    snprintf(resp, sizeof(resp), "ok rx=%d tx=%d", rx, tx);
    send_line(c, resp, false);
    return true;
  }
  if (strcmp(cmd, "freq") == 0) {
    unsigned long long hz = 0;
    if (sscanf(rest, "%llu", &hz) < 1 || hz == 0) { send_line(c, "err invalid freq_hz", false); return true; }
    engine_set_dial_freq(d->engine, (freq_hz_t)hz);
    char resp[64];
    snprintf(resp, sizeof(resp), "ok freq=%llu", hz);
    send_line(c, resp, false);
    return true;
  }
  if (strcmp(cmd, "ptt") == 0) {
    char arg[16] = "";
    sscanf(rest, "%15s", arg);
    bool on = parse_on_off(arg, false);
    engine_set_ptt(d->engine, on);
    send_line(c, on ? "ok ptt=1" : "ok ptt=0", false);
    return true;
  }
  if (strcmp(cmd, "tune") == 0) {
    char arg[16] = "";
    double hz = 1500.0;
    sscanf(rest, "%15s %lf", arg, &hz);
    bool on = parse_on_off(arg, false);
    if (on) engine_start_tune(d->engine, hz);
    else    engine_stop_tune(d->engine);
    send_line(c, atomic_load(&d->engine->transmitting) ? "ok tx_active=1" : "ok tx_active=0", false);
    return true;
  }
  if (strcmp(cmd, "halt") == 0) {
    engine_halt_tx(d->engine);
    send_line(c, atomic_load(&d->engine->transmitting) ? "ok tx_active=1" : "ok tx_active=0", false);
    return true;
  }
  if (strcmp(cmd, "qso") == 0) {
    char sub[32] = "status";
    int spos = 0;
    sscanf(rest, "%31s%n", sub, &spos);
    for (char * p = sub; *p; ++p) *p = (char)tolower((unsigned char)*p);
    char const * arg = rest + spos;
    while (*arg && isspace((unsigned char)*arg)) ++arg;

    if (strcmp(sub, "cq") == 0) {
      char slot[16] = "", mod[16] = "";
      int got = sscanf(arg, "%15s %15s", slot, mod);
      ft8_qso_t cur;
      engine_qso_get(d->engine, &cur);
      bool ev = cur.tx_even;
      char const * modifier = "";
      if (got >= 1) {
        if (strcasecmp(slot, "even") == 0 || strcmp(slot, "0") == 0) ev = true;
        else if (strcasecmp(slot, "odd") == 0 || strcmp(slot, "1") == 0) ev = false;
        else modifier = slot;
      }
      if (got >= 2) modifier = mod;
      engine_qso_cq(d->engine, ev, modifier);
    } else if (strcmp(sub, "call") == 0) {
      char dx[32] = "", grid[16] = "", slot[16] = "";
      int snr = -10, rx_hz = -1;
      int got = sscanf(arg, "%31s %15s %d %15s %d", dx, grid, &snr, slot, &rx_hz);
      if (got < 1) { send_line(c, "err usage: qso call <dx_call> [grid|-] [snr] [even|odd] [rx_hz]", false); return true; }
      if (strcmp(grid, "-") == 0) grid[0] = '\0';
      ft8_qso_t cur;
      engine_qso_get(d->engine, &cur);
      bool ev = cur.tx_even;
      if (got >= 4) {
        if (strcasecmp(slot, "even") == 0 || strcmp(slot, "0") == 0) ev = true;
        else if (strcasecmp(slot, "odd") == 0 || strcmp(slot, "1") == 0) ev = false;
      }
      engine_qso_call(d->engine, dx, grid, snr, ev, rx_hz);
    } else if (strcmp(sub, "enable") == 0) {
      engine_qso_set_enable(d->engine, parse_on_off(arg, true));
    } else if (strcmp(sub, "slot") == 0) {
      bool ev = (strcasecmp(arg, "even") == 0 || strcmp(arg, "0") == 0);
      engine_qso_set_options(d->engine, -1, ev ? 1 : 0, -1);
    } else if (strcmp(sub, "autoseq") == 0) {
      engine_qso_set_options(d->engine, parse_on_off(arg, true) ? 1 : 0, -1, -1);
    } else if (strcmp(sub, "hold") == 0) {
      engine_qso_set_options(d->engine, -1, -1, parse_on_off(arg, false) ? 1 : 0);
    } else if (strcmp(sub, "tx") == 0) {
      int idx = atoi(arg);
      if (idx < 1 || idx > 6) { send_line(c, "err tx index must be 1..6", false); return true; }
      engine_qso_select_tx(d->engine, idx);
    } else if (strcmp(sub, "msg") == 0) {
      if (!*arg) { send_line(c, "err missing message", false); return true; }
      engine_qso_set_msg(d->engine, arg);
    } else if (strcmp(sub, "clear") == 0) {
      engine_qso_clear(d->engine);
    } else if (strcmp(sub, "status") != 0) {
      send_line(c, "err unknown qso subcommand (status|cq|call|enable|slot|autoseq|hold|tx|msg|clear)", false);
      return true;
    }

    ft8_qso_t snap;
    engine_qso_get(d->engine, &snap);
    char tsv[1024], out[1088];
    ft8_qso_to_tsv(&snap, tsv, sizeof(tsv));
    snprintf(out, sizeof(out), "ok\t%s", tsv);
    send_line(c, out, false);
    return true;
  }
  if (strcmp(cmd, "wspr") == 0) {
    char sub[32] = "status";
    int spos = 0;
    sscanf(rest, "%31s%n", sub, &spos);
    for (char * p = sub; *p; ++p) *p = (char)tolower((unsigned char)*p);
    char const * arg = rest + spos;
    while (*arg && isspace((unsigned char)*arg)) ++arg;

    if (strcmp(sub, "enable") == 0) {
      engine_wspr_set_enable(d->engine, parse_on_off(arg, true));
    } else if (strcmp(sub, "next") == 0) {
      engine_wspr_set_tx_next(d->engine, parse_on_off(arg, true));
    } else if (strcmp(sub, "pct") == 0) {
      engine_wspr_set_pct(d->engine, atoi(arg));
    } else if (strcmp(sub, "power") == 0) {
      engine_wspr_set_power(d->engine, atoi(arg));
    } else if (strcmp(sub, "freq") == 0) {
      engine_wspr_set_freq(d->engine, atoi(arg));
    } else if (strcmp(sub, "status") != 0) {
      send_line(c, "err unknown wspr subcommand (status|enable|next|pct|power|freq)", false);
      return true;
    }

    wspr_tx_state_t snap;
    engine_wspr_get(d->engine, &snap);
    char tsv[512], out[576];
    wspr_tx_to_tsv(&snap, tsv, sizeof(tsv));
    snprintf(out, sizeof(out), "ok\t%s", tsv);
    send_line(c, out, false);
    return true;
  }
  if (strcmp(cmd, "spectrum") == 0) {
    char arg[16] = "";
    sscanf(rest, "%15s", arg);
    c->spectrum_subscribed = parse_on_off(arg, true);
    send_line(c, c->spectrum_subscribed ? "ok spectrum=1" : "ok spectrum=0", false);
    return true;
  }
  if (strcmp(cmd, "events") == 0) {
    char arg[16] = "";
    sscanf(rest, "%15s", arg);
    c->events_subscribed = parse_on_off(arg, true);
    send_line(c, c->events_subscribed ? "ok events=1" : "ok events=0", false);
    return true;
  }
  if (strcmp(cmd, "watch") == 0) {
    c->events_subscribed = true;
    send_line(c, "ok watching", false);
    return true;
  }

  char ebuf[96];
  snprintf(ebuf, sizeof(ebuf), "err unknown command: %s", cmd);
  send_line(c, ebuf, false);
  return true;
}

static bool read_client(daemon_server_t * d, daemon_client_t * c)
{
  char tmp[4096];
  bool saw_eof = false;
  while (true) {
    ssize_t n = read(c->fd, tmp, sizeof(tmp));
    if (n > 0) {
      if (!cbuf_append(&c->rx, tmp, (size_t)n) || c->rx.len > DAEMON_MAX_LINE_LEN * 4) return false;
    } else if (n == 0) {
      saw_eof = true;
      break;
    } else {
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      if (errno == EINTR) continue;
      return false;
    }
  }

  char * nl;
  while (c->rx.data && (nl = (char *)memchr(c->rx.data, '\n', c->rx.len)) != NULL) {
    size_t l = (size_t)(nl - c->rx.data);
    char * line = (char *)malloc(l + 1);
    if (!line) return false;
    memcpy(line, c->rx.data, l);
    line[l] = '\0';
    cbuf_consume(&c->rx, l + 1);
    char * tr = str_trim_inplace(line);
    bool keep = true;
    if (*tr) keep = handle_command(d, c, tr);
    free(line);
    if (!keep) { flush_client(c); return false; }
  }

  if (saw_eof) {
    if (c->rx.len > 0 && c->rx.data) {
      char * tr = str_trim_inplace(c->rx.data);
      if (*tr) handle_command(d, c, tr);
      c->rx.len = 0;
    }
    flush_client(c);
    return false;
  }
  return true;
}

static void accept_clients(daemon_server_t * d)
{
  while (true) {
    int cfd = accept4(d->listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (cfd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      if (errno == EINTR) continue;
      break;
    }
    if (d->client_count >= DAEMON_MAX_CLIENTS) {
      close(cfd);
      continue;
    }
    daemon_client_t * c = &d->clients[d->client_count++];
    memset(c, 0, sizeof(*c));
    c->fd = cfd;
    char msg[64];
    snprintf(msg, sizeof(msg), "Local client connected (total=%zu)", d->client_count);
    daemon_log(d, msg);
  }
}

static void drop_client_idx(daemon_server_t * d, size_t idx)
{
  close(d->clients[idx].fd);
  cbuf_free(&d->clients[idx].rx);
  cbuf_free(&d->clients[idx].tx);
  if (idx + 1 < d->client_count) {
    d->clients[idx] = d->clients[d->client_count - 1];
  }
  --d->client_count;
  char msg[64];
  snprintf(msg, sizeof(msg), "Local client disconnected (total=%zu)", d->client_count);
  daemon_log(d, msg);
}

static void drain_events(daemon_server_t * d)
{
  daemon_event_t batch[DAEMON_EVENT_Q_CAP];
  size_t n = 0;
  pthread_mutex_lock(&d->out_mu);
  while (d->out_count > 0 && n < DAEMON_EVENT_Q_CAP) {
    batch[n++] = d->out_ring[d->out_head];
    d->out_head = (d->out_head + 1) % DAEMON_EVENT_Q_CAP;
    --d->out_count;
  }
  pthread_mutex_unlock(&d->out_mu);

  for (size_t i = 0; i < n; ++i) {
    if (batch[i].line) {
      for (size_t j = 0; j < d->client_count; ++j) {
        if (batch[i].is_spectrum) {
          if (d->clients[j].spectrum_subscribed) send_line(&d->clients[j], batch[i].line, true);
        } else {
          if (d->clients[j].events_subscribed) send_line(&d->clients[j], batch[i].line, false);
        }
      }
      free(batch[i].line);
    }
  }
}

/* --- Public API --- */
void daemon_init(daemon_server_t * d, forkedjtx_engine_t * engine)
{
  memset(d, 0, sizeof(*d));
  d->engine = engine;
  d->listen_fd = -1;
  d->wakeup_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  atomic_init(&d->stop_requested, false);
  pthread_mutex_init(&d->out_mu, NULL);

  if (engine) {
    engine_callbacks_t cbs = {
      .ctx = d,
      .on_rig_state = cb_rig_state,
      .on_rx_level = cb_rx_level,
      .on_spectrum = cb_spectrum,
      .on_decode = cb_decode,
      .on_decode_finished = cb_decode_finished,
      .on_tx_state = cb_tx_state,
      .on_status = cb_status,
      .on_error = cb_error,
      .on_qso_state = cb_qso_state,
      .on_qso_logged = cb_qso_logged,
      .on_wspr_tx_state = cb_wspr_tx_state
    };
    engine_set_callbacks(engine, &cbs);
  }
}

void daemon_destroy(daemon_server_t * d)
{
  daemon_close(d);
  pthread_mutex_lock(&d->out_mu);
  while (d->out_count > 0) {
    free(d->out_ring[d->out_head].line);
    d->out_head = (d->out_head + 1) % DAEMON_EVENT_Q_CAP;
    --d->out_count;
  }
  pthread_mutex_unlock(&d->out_mu);
  pthread_mutex_destroy(&d->out_mu);
  if (d->wakeup_fd >= 0) { close(d->wakeup_fd); d->wakeup_fd = -1; }
}

void daemon_set_log_cb(daemon_server_t * d, daemon_log_cb cb, void * ctx)
{
  d->on_log = cb;
  d->log_ctx = ctx;
}

void daemon_request_stop(daemon_server_t * d)
{
  atomic_store(&d->stop_requested, true);
  poke_wakeup(d);
}

bool daemon_listen(daemon_server_t * d, char const * socket_path)
{
  daemon_close(d);
  if (!socket_path || !*socket_path || strlen(socket_path) >= sizeof(d->socket_path)) {
    daemon_log(d, "Invalid UNIX socket path");
    return false;
  }
  snprintf(d->socket_path, sizeof(d->socket_path), "%s", socket_path);
  unlink(d->socket_path);

  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    char msg[160];
    snprintf(msg, sizeof(msg), "socket(AF_UNIX) failed: %s", strerror(errno));
    daemon_log(d, msg);
    return false;
  }

  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, d->socket_path, strlen(d->socket_path) + 1);

  if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    char msg[200];
    snprintf(msg, sizeof(msg), "bind(%s) failed: %s", d->socket_path, strerror(errno));
    daemon_log(d, msg);
    close(fd);
    return false;
  }

  chmod(d->socket_path, 0600);
  if (listen(fd, 16) != 0) {
    char msg[200];
    snprintf(msg, sizeof(msg), "listen(%s) failed: %s", d->socket_path, strerror(errno));
    daemon_log(d, msg);
    close(fd);
    unlink(d->socket_path);
    return false;
  }

  d->listen_fd = fd;
  atomic_store(&d->stop_requested, false);
  char msg[160];
  snprintf(msg, sizeof(msg), "forkedjtxd listening on unix://%s", d->socket_path);
  daemon_log(d, msg);
  return true;
}

void daemon_close(daemon_server_t * d)
{
  while (d->client_count > 0) {
    drop_client_idx(d, d->client_count - 1);
  }
  if (d->listen_fd >= 0) { close(d->listen_fd); d->listen_fd = -1; }
  if (d->socket_path[0]) { unlink(d->socket_path); d->socket_path[0] = '\0'; }
}

void daemon_run(daemon_server_t * d)
{
  while (!atomic_load(&d->stop_requested) && d->listen_fd >= 0) {
    struct pollfd pfds[2 + DAEMON_MAX_CLIENTS];
    nfds_t nfds = 0;
    pfds[nfds++] = (struct pollfd){ .fd = d->listen_fd, .events = POLLIN };
    if (d->wakeup_fd >= 0) pfds[nfds++] = (struct pollfd){ .fd = d->wakeup_fd, .events = POLLIN };
    size_t base = nfds;
    size_t snap_clients = d->client_count;
    for (size_t i = 0; i < snap_clients; ++i) {
      short ev = POLLIN;
      if (d->clients[i].tx.len > 0) ev |= POLLOUT;
      pfds[nfds++] = (struct pollfd){ .fd = d->clients[i].fd, .events = ev };
    }

    int r = poll(pfds, nfds, 250);
    if (r < 0) {
      if (errno == EINTR) continue;
      break;
    }

    if (pfds[0].revents & POLLIN) accept_clients(d);
    if (d->wakeup_fd >= 0 && (pfds[1].revents & POLLIN)) {
      uint64_t val = 0;
      while (read(d->wakeup_fd, &val, sizeof(val)) > 0) {}
      drain_events(d);
    }

    /* Process polled clients (iterate backwards so swap-remove is safe) */
    for (size_t i = snap_clients; i-- > 0; ) {
      if (i >= d->client_count) continue;
      short rev = pfds[base + i].revents;
      bool alive = true;
      if (rev & (POLLERR | POLLNVAL)) alive = false;
      if (alive && (rev & (POLLIN | POLLHUP))) alive = read_client(d, &d->clients[i]);
      if (alive && d->clients[i].tx.len > 0 && (rev & POLLOUT)) alive = flush_client(&d->clients[i]);
      if (!alive) drop_client_idx(d, i);
    }

    drain_events(d);
    for (size_t i = d->client_count; i-- > 0; ) {
      if (d->clients[i].tx.len > 0 && !flush_client(&d->clients[i])) {
        drop_client_idx(d, i);
      }
    }
  }
}
