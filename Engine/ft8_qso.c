#include "Engine/ft8_qso.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

char const * ft8_qso_state_name(ft8_qso_state_t st)
{
  switch (st) {
  case QSO_CALLING_CQ: return "CALLING_CQ";
  case QSO_CALLING:    return "CALLING";
  case QSO_REPORT:     return "REPORT";
  case QSO_RREPORT:    return "RREPORT";
  case QSO_RR73:       return "RRR";
  case QSO_SENT73:     return "SENT73";
  default:             return "IDLE";
  }
}

static void format_snr(int snr, char * out, size_t out_sz)
{
  if (snr < -50) snr = -50;
  if (snr > 49)  snr = 49;
  snprintf(out, out_sz, "%+03d", snr);
}

static void strip_brackets(char const * in, char * out, size_t out_sz)
{
  if (!in) { out[0] = '\0'; return; }
  while (*in == '<' || isspace((unsigned char)*in)) ++in;
  size_t n = 0;
  while (in[n] && in[n] != '>' && !isspace((unsigned char)in[n]) && n + 1 < out_sz) {
    out[n] = (char)toupper((unsigned char)in[n]);
    ++n;
  }
  out[n] = '\0';
}

/* Match WSJT-X plain standard callsign (no /P or /R):
 * ([A-Z]{0,2} | [A-Z][0-9] | [0-9][A-Z]) [0-9] [A-Z]{0,3}, length 3..6, >=1 letter. */
static bool is_plain_std_call(char const * s)
{
  if (!s) return false;
  size_t n = strlen(s);
  if (n < 3 || n > 6) return false;
  bool has_letter = false;
  for (size_t i = 0; i < n; ++i) {
    unsigned char ch = (unsigned char)s[i];
    if (ch >= 'A' && ch <= 'Z') has_letter = true;
    else if (!(ch >= '0' && ch <= '9')) return false;
  }
  if (!has_letter) return false;

  /* Try prefix lengths p = 0, 1, 2 followed by a digit and 0..3 trailing letters */
  for (size_t p = 0; p <= 2 && p < n; ++p) {
    if (!isdigit((unsigned char)s[p])) continue;
    bool pref_ok = false;
    if (p == 0) {
      pref_ok = true;
    } else if (p == 1) {
      pref_ok = (s[0] >= 'A' && s[0] <= 'Z');
    } else {
      bool a0 = (s[0] >= 'A' && s[0] <= 'Z'), d0 = isdigit((unsigned char)s[0]);
      bool a1 = (s[1] >= 'A' && s[1] <= 'Z'), d1 = isdigit((unsigned char)s[1]);
      pref_ok = (a0 && a1) || (a0 && d1) || (d0 && a1);
    }
    if (!pref_ok) continue;
    size_t rem = n - p - 1;
    if (rem > 3) continue;
    bool suf_ok = true;
    for (size_t k = p + 1; k < n; ++k) {
      if (!(s[k] >= 'A' && s[k] <= 'Z')) { suf_ok = false; break; }
    }
    if (suf_ok) return true;
  }
  return false;
}

/* Match WSJT-X MainWindow::stdCall(): plain standard call with optional /R or /P. */
static bool is_std_call(char const * c)
{
  if (!c || !*c) return false;
  char clean[32];
  strip_brackets(c, clean, sizeof(clean));
  size_t n = strlen(clean);
  if (n > 2 && clean[n - 2] == '/' && (clean[n - 1] == 'P' || clean[n - 1] == 'R')) {
    clean[n - 2] = '\0';
  }
  return is_plain_std_call(clean);
}

static bool has_digit(char const * s)
{
  for (; s && *s; ++s) {
    if (isdigit((unsigned char)*s)) return true;
  }
  return false;
}

/* Extract base callsign for compound calls (e.g. VE4FEB/W5 -> VE4FEB, W5/K1ABC -> K1ABC). */
static void base_call(char const * call, char * out, size_t out_sz)
{
  char clean[32];
  strip_brackets(call, clean, sizeof(clean));
  char const * slash = strchr(clean, '/');
  if (!slash) {
    snprintf(out, out_sz, "%s", clean);
    return;
  }
  char best[32] = "";
  int best_score = -1;
  char tmp[32];
  snprintf(tmp, sizeof(tmp), "%s", clean);
  char * sp = NULL;
  for (char * tok = strtok_r(tmp, "/", &sp); tok; tok = strtok_r(NULL, "/", &sp)) {
    int score = 0;
    if (is_plain_std_call(tok)) score += 100;
    else if (has_digit(tok)) score += 20;
    score += (int)strlen(tok);
    if (score > best_score) {
      best_score = score;
      snprintf(best, sizeof(best), "%s", tok);
    }
  }
  snprintf(out, out_sz, "%s", best[0] ? best : clean);
}

static bool calls_match(char const * a, char const * b)
{
  char ca[32], cb[32];
  strip_brackets(a, ca, sizeof(ca));
  strip_brackets(b, cb, sizeof(cb));
  if (!ca[0] || !cb[0] || strcmp(ca, "...") == 0 || strcmp(cb, "...") == 0) return false;
  if (strcmp(ca, cb) == 0) return true;
  char ba[32], bb[32];
  base_call(ca, ba, sizeof(ba));
  base_call(cb, bb, sizeof(bb));
  return ba[0] && strcmp(ba, bb) == 0;
}

static bool is_grid4(char const * s)
{
  if (!s || strlen(s) != 4) return false;
  if (strcmp(s, "RR73") == 0) return false;
  return (s[0] >= 'A' && s[0] <= 'R') && (s[1] >= 'A' && s[1] <= 'R') &&
         (s[2] >= '0' && s[2] <= '9') && (s[3] >= '0' && s[3] <= '9');
}

static bool is_report_tok(char const * s, bool * has_r, char * clean_rpt, size_t rsz)
{
  if (!s || !*s) return false;
  bool r = false;
  char const * p = s;
  if (p[0] == 'R' && (p[1] == '+' || p[1] == '-')) { r = true; ++p; }
  if ((p[0] != '+' && p[0] != '-') || !isdigit((unsigned char)p[1]) ||
      !isdigit((unsigned char)p[2]) || p[3] != '\0') {
    return false;
  }
  if (has_r) *has_r = r;
  if (clean_rpt) snprintf(clean_rpt, rsz, "%s", p);
  return true;
}

static void fill_log_entry(ft8_qso_t const * q, uint64_t dial_freq_hz, ft8_qso_log_t * out)
{
  memset(out, 0, sizeof(*out));
  snprintf(out->dx_call, sizeof(out->dx_call), "%s", q->dx_call);
  snprintf(out->dx_grid, sizeof(out->dx_grid), "%s", q->dx_grid);
  snprintf(out->rpt_sent, sizeof(out->rpt_sent), "%s", q->rpt_sent[0] ? q->rpt_sent : "-10");
  snprintf(out->rpt_rcvd, sizeof(out->rpt_rcvd), "%s", q->rpt_rcvd[0] ? q->rpt_rcvd : "-10");
  out->freq_hz = dial_freq_hz;
  snprintf(out->my_call, sizeof(out->my_call), "%s", q->my_call);
  snprintf(out->my_grid, sizeof(out->my_grid), "%s", q->my_grid);

  time_t now = time(NULL);
  struct tm t;
  gmtime_r(&now, &t);
  snprintf(out->date_utc, sizeof(out->date_utc), "%04d%02d%02d",
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
  snprintf(out->time_utc, sizeof(out->time_utc), "%02d%02d%02d",
           t.tm_hour, t.tm_min, t.tm_sec);
}

void ft8_qso_init(ft8_qso_t * q, char const * my_call, char const * my_grid)
{
  memset(q, 0, sizeof(*q));
  q->state = QSO_IDLE;
  q->auto_seq = true;
  q->tx_even = true;
  q->hold_tx_freq = false;
  q->active_tx_idx = 6;
  q->watchdog_max = 6;
  snprintf(q->rpt_sent, sizeof(q->rpt_sent), "-10");
  ft8_qso_set_station(q, my_call, my_grid);
}

void ft8_qso_set_station(ft8_qso_t * q, char const * my_call, char const * my_grid)
{
  strip_brackets(my_call ? my_call : "", q->my_call, sizeof(q->my_call));
  snprintf(q->my_grid, sizeof(q->my_grid), "%.6s", my_grid ? my_grid : "");
  for (char * p = q->my_grid; *p; ++p) *p = (char)toupper((unsigned char)*p);
  ft8_qso_gen_msgs(q);
}

void ft8_qso_gen_msgs(ft8_qso_t * q)
{
  char grid4[8] = "";
  if (strlen(q->my_grid) >= 4) {
    memcpy(grid4, q->my_grid, 4);
    grid4[4] = '\0';
  }
  char const * mc = q->my_call[0] ? q->my_call : "N0CALL";
  char const * dx = q->dx_call[0] ? q->dx_call : "DX";
  char const * rpt = q->rpt_sent[0] ? q->rpt_sent : "-10";
  bool my_std = is_std_call(mc);
  bool dx_std = is_std_call(dx);
  bool my_plain = is_plain_std_call(mc);
  bool dx_plain = is_plain_std_call(dx);

  /* Tx6 (CQ): Type 4 nonstandard calls cannot carry a grid or CQ modifier in FT8. */
  if (!my_std) {
    snprintf(q->tx_msgs[5], sizeof(q->tx_msgs[5]), "CQ %s", mc);
  } else {
    if (q->cq_modifier[0] && grid4[0]) snprintf(q->tx_msgs[5], sizeof(q->tx_msgs[5]), "CQ %s %s %s", q->cq_modifier, mc, grid4);
    else if (q->cq_modifier[0])        snprintf(q->tx_msgs[5], sizeof(q->tx_msgs[5]), "CQ %s %s", q->cq_modifier, mc);
    else if (grid4[0])                 snprintf(q->tx_msgs[5], sizeof(q->tx_msgs[5]), "CQ %s %s", mc, grid4);
    else                               snprintf(q->tx_msgs[5], sizeof(q->tx_msgs[5]), "CQ %s", mc);
  }

  /* Tx1..Tx5 matching WSJT-X 77-bit FT8 Type 1 / Type 4 rules */
  if (!my_std) {
    /* Nonstandard my_call (e.g. VE4FEB/W5, W100AW):
     * Tx1/Tx4/Tx5 use Type 4 (<dx> my_call [RR73|73]) so full my_call is sent.
     * Tx2/Tx3 use Type 1 (plain_dx <my_call> [R]snr); if dx has /P,/R, or is compound,
     * use dx's plain base call for Tx2/Tx3 so packjt77 doesn't drop the signal report. */
    char dx_rpt[32];
    if (dx_plain) {
      snprintf(dx_rpt, sizeof(dx_rpt), "%s", dx);
    } else {
      base_call(dx, dx_rpt, sizeof(dx_rpt));
    }
    snprintf(q->tx_msgs[0], sizeof(q->tx_msgs[0]), "<%s> %s", dx, mc);
    snprintf(q->tx_msgs[1], sizeof(q->tx_msgs[1]), "%s <%s> %s", dx_rpt, mc, rpt);
    snprintf(q->tx_msgs[2], sizeof(q->tx_msgs[2]), "%s <%s> R%s", dx_rpt, mc, rpt);
    snprintf(q->tx_msgs[3], sizeof(q->tx_msgs[3]), "<%s> %s RRR", dx, mc);
    snprintf(q->tx_msgs[4], sizeof(q->tx_msgs[4]), "<%s> %s 73", dx, mc);
  } else if (!dx_std) {
    /* Standard my_call calling nonstandard dx_call:
     * Tx1/Tx2/Tx3 use Type 1 (<dx> plain_my [grid|snr|Rsnr]); Tx4/Tx5 use Type 4 (dx <my> RR73|73). */
    char mc_rpt[32];
    if (my_plain) {
      snprintf(mc_rpt, sizeof(mc_rpt), "%s", mc);
    } else {
      base_call(mc, mc_rpt, sizeof(mc_rpt));
    }
    if (grid4[0]) snprintf(q->tx_msgs[0], sizeof(q->tx_msgs[0]), "<%s> %s %s", dx, mc_rpt, grid4);
    else          snprintf(q->tx_msgs[0], sizeof(q->tx_msgs[0]), "<%s> %s", dx, mc_rpt);
    snprintf(q->tx_msgs[1], sizeof(q->tx_msgs[1]), "<%s> %s %s", dx, mc_rpt, rpt);
    snprintf(q->tx_msgs[2], sizeof(q->tx_msgs[2]), "<%s> %s R%s", dx, mc_rpt, rpt);
    snprintf(q->tx_msgs[3], sizeof(q->tx_msgs[3]), "%s <%s> RRR", dx, mc);
    snprintf(q->tx_msgs[4], sizeof(q->tx_msgs[4]), "%s <%s> 73", dx, mc);
  } else {
    if (grid4[0]) snprintf(q->tx_msgs[0], sizeof(q->tx_msgs[0]), "%s %s %s", dx, mc, grid4);
    else          snprintf(q->tx_msgs[0], sizeof(q->tx_msgs[0]), "%s %s", dx, mc);
    snprintf(q->tx_msgs[1], sizeof(q->tx_msgs[1]), "%s %s %s", dx, mc, rpt);
    snprintf(q->tx_msgs[2], sizeof(q->tx_msgs[2]), "%s %s R%s", dx, mc, rpt);
    snprintf(q->tx_msgs[3], sizeof(q->tx_msgs[3]), "%s %s RRR", dx, mc);
    snprintf(q->tx_msgs[4], sizeof(q->tx_msgs[4]), "%s %s 73", dx, mc);
  }

  if (q->active_tx_idx >= 1 && q->active_tx_idx <= 6) {
    snprintf(q->active_msg, sizeof(q->active_msg), "%s", q->tx_msgs[q->active_tx_idx - 1]);
  }
}

void ft8_qso_start_cq(ft8_qso_t * q, bool tx_even, char const * modifier)
{
  q->dx_call[0] = '\0';
  q->dx_grid[0] = '\0';
  q->rpt_rcvd[0] = '\0';
  q->qso_logged_this_contact = false;
  if (modifier) {
    strip_brackets(modifier, q->cq_modifier, sizeof(q->cq_modifier));
  } else {
    q->cq_modifier[0] = '\0';
  }
  q->tx_even = tx_even;
  q->state = QSO_CALLING_CQ;
  q->active_tx_idx = 6;
  q->tx_cycles = 0;
  q->tx_enabled = true;
  ft8_qso_gen_msgs(q);
}

void ft8_qso_start_call(ft8_qso_t * q, char const * dx_call, char const * dx_grid,
                        int snr, bool tx_even)
{
  strip_brackets(dx_call ? dx_call : "", q->dx_call, sizeof(q->dx_call));
  strip_brackets(dx_grid ? dx_grid : "", q->dx_grid, sizeof(q->dx_grid));
  format_snr(snr, q->rpt_sent, sizeof(q->rpt_sent));
  q->rpt_rcvd[0] = '\0';
  q->qso_logged_this_contact = false;
  q->tx_even = tx_even;
  q->state = QSO_CALLING;
  q->active_tx_idx = 1;
  q->tx_cycles = 0;
  q->tx_enabled = true;
  ft8_qso_gen_msgs(q);
}

void ft8_qso_select_tx(ft8_qso_t * q, int tx_idx)
{
  if (tx_idx < 1 || tx_idx > 6) return;
  q->active_tx_idx = tx_idx;
  q->tx_cycles = 0;
  switch (tx_idx) {
  case 1: q->state = QSO_CALLING; break;
  case 2: q->state = QSO_REPORT; break;
  case 3: q->state = QSO_RREPORT; break;
  case 4: q->state = QSO_RR73; break;
  case 5: q->state = QSO_SENT73; break;
  case 6: q->state = QSO_CALLING_CQ; break;
  }
  ft8_qso_gen_msgs(q);
}

void ft8_qso_set_custom_msg(ft8_qso_t * q, char const * msg)
{
  if (!msg || !*msg) return;
  snprintf(q->active_msg, sizeof(q->active_msg), "%.37s", msg);
  for (char * p = q->active_msg; *p; ++p) *p = (char)toupper((unsigned char)*p);
  q->tx_cycles = 0;
}

void ft8_qso_clear(ft8_qso_t * q)
{
  q->state = QSO_IDLE;
  q->tx_enabled = false;
  q->dx_call[0] = '\0';
  q->dx_grid[0] = '\0';
  q->rpt_rcvd[0] = '\0';
  q->tx_cycles = 0;
  q->qso_logged_this_contact = false;
  q->active_tx_idx = 6;
  ft8_qso_gen_msgs(q);
}

bool ft8_qso_on_decode(ft8_qso_t * q, char const * decoded_msg, int snr,
                       uint64_t dial_freq_hz, bool * should_log, ft8_qso_log_t * log_out)
{
  if (should_log) *should_log = false;
  if (!q->auto_seq || q->state == QSO_IDLE || !q->my_call[0] || !decoded_msg || !*decoded_msg) {
    return false;
  }

  /* Tokenize decoded FT8 message: "<TO> <FROM> [EXTRA...]" */
  char copy[128];
  snprintf(copy, sizeof(copy), "%s", decoded_msg);
  char * tok[6] = {0};
  int ntok = 0;
  char * sp = NULL;
  for (char * w = strtok_r(copy, " \t", &sp); w && ntok < 6; w = strtok_r(NULL, " \t", &sp)) {
    tok[ntok++] = w;
  }
  if (ntok < 2) return false;
  if (strcmp(tok[0], "CQ") == 0) return false;
  for (int i = 0; i < ntok; ++i) {
    if (strcmp(tok[i], "?") == 0) return false; /* ignore low-confidence AP false decodes */
  }

  char to_call[32], from_call[32];
  strip_brackets(tok[0], to_call, sizeof(to_call));
  strip_brackets(tok[1], from_call, sizeof(from_call));
  char const * extra = (ntok >= 3) ? tok[2] : "";

  /* Ignore trailing AP tags like "a1" or "?" if extra isn't a real token */
  if (strcmp(extra, "?") == 0 || (extra[0] == 'a' && isdigit((unsigned char)extra[1]))) {
    extra = "";
  }

  bool to_us = calls_match(to_call, q->my_call);
  bool from_dx = q->dx_call[0] && calls_match(from_call, q->dx_call);

  /* Case A: We called a station (QSO_CALLING), and they answered a DIFFERENT known station.
   * Do NOT abort on unresolved hash "<...>" because it may be our own nonstandard callsign. */
  if (q->state == QSO_CALLING && from_dx && !to_us && strcmp(to_call, "...") != 0) {
    q->tx_enabled = false;
    q->state = QSO_IDLE;
    return true;
  }

  if (!to_us) return false;

  /* Ignore stray messages from another station when already mid-QSO with a specific DX */
  if (q->state != QSO_CALLING_CQ && q->dx_call[0] && !from_dx) {
    return false;
  }

  /* Calling CQ: if the answering station's hash is unresolved ("<...>"), wait until we know their call. */
  if (q->state == QSO_CALLING_CQ && (!from_call[0] || strcmp(from_call, "...") == 0)) {
    return false;
  }

  /* Update DX info & report sent (preserve full compound dx_call if already known and reply used base call) */
  if (strcmp(from_call, "...") != 0 && from_call[0]) {
    if (!q->dx_call[0] || !calls_match(q->dx_call, from_call) || strlen(from_call) > strlen(q->dx_call)) {
      snprintf(q->dx_call, sizeof(q->dx_call), "%s", from_call);
    }
  }
  if (is_grid4(extra)) {
    snprintf(q->dx_grid, sizeof(q->dx_grid), "%s", extra);
  }

  bool has_r = false;
  char rpt_val[16] = "";
  bool is_rpt = is_report_tok(extra, &has_r, rpt_val, sizeof(rpt_val));
  bool is_rr73 = (strcmp(extra, "RR73") == 0 || strcmp(extra, "RRR") == 0);
  bool is_73 = (strcmp(extra, "73") == 0);

  if (q->state == QSO_CALLING_CQ) {
    /* Someone answered our CQ! */
    format_snr(snr, q->rpt_sent, sizeof(q->rpt_sent));
    q->qso_logged_this_contact = false;
    q->tx_cycles = 0;
    if (is_rpt) {
      snprintf(q->rpt_rcvd, sizeof(q->rpt_rcvd), "%s", rpt_val);
      q->state = has_r ? QSO_RR73 : QSO_RREPORT;
      q->active_tx_idx = has_r ? 4 : 3;
    } else {
      q->state = QSO_REPORT;
      q->active_tx_idx = 2;
    }
    q->tx_enabled = true;
    ft8_qso_gen_msgs(q);
    return true;
  }

  if (q->state == QSO_CALLING) {
    format_snr(snr, q->rpt_sent, sizeof(q->rpt_sent));
    q->tx_cycles = 0;
    if (is_rpt && !has_r) {
      snprintf(q->rpt_rcvd, sizeof(q->rpt_rcvd), "%s", rpt_val);
      q->state = QSO_RREPORT;
      q->active_tx_idx = 3;
    } else if (is_rpt && has_r) {
      snprintf(q->rpt_rcvd, sizeof(q->rpt_rcvd), "%s", rpt_val);
      q->state = QSO_RR73;
      q->active_tx_idx = 4;
    } else if (is_rr73) {
      q->state = QSO_SENT73;
      q->active_tx_idx = 5;
    } else {
      return false;
    }
    q->tx_enabled = true;
    ft8_qso_gen_msgs(q);
    return true;
  }

  if (q->state == QSO_REPORT) {
    if (is_rpt && has_r) {
      snprintf(q->rpt_rcvd, sizeof(q->rpt_rcvd), "%s", rpt_val);
      q->state = QSO_RR73; /* Tx4 = RRR (repeats until DX replies 73) */
      q->active_tx_idx = 4;
      q->tx_cycles = 0;
      q->tx_enabled = true;
      ft8_qso_gen_msgs(q);
      return true;
    }
    if (is_rr73) {
      q->state = QSO_SENT73; /* DX sent RR73/RRR -> reply with 73 once & log */
      q->active_tx_idx = 5;
      q->tx_cycles = 0;
      q->tx_enabled = true;
      ft8_qso_gen_msgs(q);
      return true;
    }
    if (is_73) {
      if (!q->qso_logged_this_contact && q->dx_call[0]) {
        q->qso_logged_this_contact = true;
        ++q->logged_count;
        if (should_log) *should_log = true;
        if (log_out) fill_log_entry(q, dial_freq_hz, log_out);
      }
      q->state = QSO_IDLE;
      q->tx_enabled = false;
      return true;
    }
    return false;
  }

  if (q->state == QSO_RREPORT) {
    if (is_rr73) {
      q->state = QSO_SENT73; /* DX confirmed with RRR/RR73 -> send 73 once & log */
      q->active_tx_idx = 5;
      q->tx_cycles = 0;
      q->tx_enabled = true;
      ft8_qso_gen_msgs(q);
      return true;
    }
    if (is_73) {
      if (!q->qso_logged_this_contact && q->dx_call[0]) {
        q->qso_logged_this_contact = true;
        ++q->logged_count;
        if (should_log) *should_log = true;
        if (log_out) fill_log_entry(q, dial_freq_hz, log_out);
      }
      q->state = QSO_IDLE;
      q->tx_enabled = false;
      return true;
    }
    return false;
  }

  if (q->state == QSO_RR73) {
    /* We are sending RRR (Tx4); wait for DX to acknowledge with 73 (or RR73), then send 73 once & log. */
    if (is_73 || is_rr73) {
      q->state = QSO_SENT73;
      q->active_tx_idx = 5;
      q->tx_cycles = 0;
      q->tx_enabled = true;
      ft8_qso_gen_msgs(q);
      return true;
    }
    return false;
  }

  if (q->state == QSO_RR73) {
    if (is_73 || is_rr73) {
      if (!q->qso_logged_this_contact && q->dx_call[0]) {
        q->qso_logged_this_contact = true;
        ++q->logged_count;
        if (should_log) *should_log = true;
        if (log_out) fill_log_entry(q, dial_freq_hz, log_out);
      }
      q->state = QSO_IDLE;
      q->tx_enabled = false;
      return true;
    }
  }

  return false;
}

bool ft8_qso_on_tx_done(ft8_qso_t * q, uint64_t dial_freq_hz,
                        bool * should_log, ft8_qso_log_t * log_out,
                        bool * watchdog_tripped)
{
  if (should_log) *should_log = false;
  if (watchdog_tripped) *watchdog_tripped = false;
  ++q->tx_cycles;

  /* Final message transmitted (73): log QSO and disarm TX cleanly.
   * RRR (QSO_RR73) keeps repeating until DX replies with 73 or TX watchdog trips. */
  if (q->state == QSO_SENT73) {
    if (!q->qso_logged_this_contact && q->dx_call[0]) {
      q->qso_logged_this_contact = true;
      ++q->logged_count;
      if (should_log) *should_log = true;
      if (log_out) fill_log_entry(q, dial_freq_hz, log_out);
    }
    q->tx_enabled = false;
    q->state = QSO_IDLE;
    q->tx_cycles = 0;
    return true;
  }

  if (q->watchdog_max > 0 && q->tx_cycles >= q->watchdog_max) {
    q->tx_enabled = false;
    q->tx_cycles = 0;
    if (watchdog_tripped) *watchdog_tripped = true;
    return true;
  }
  return false;
}

bool ft8_adif_append(char const * data_dir, ft8_qso_log_t const * e)
{
  if (!data_dir || !*data_dir || !e || !e->dx_call[0]) return false;
  char path[384];
  snprintf(path, sizeof(path), "%.255s/forkedjtx_log.adi", data_dir);
  bool need_hdr = false;
  FILE * check = fopen(path, "r");
  if (!check) need_hdr = true;
  else fclose(check);

  FILE * f = fopen(path, "a");
  if (!f) return false;
  if (need_hdr) {
    fprintf(f, "forkedjtx ADIF Log\n<adif_ver:5>3.1.4\n<programid:9>forkedjtx\n<eoh>\n");
  }
  char freq_str[32];
  snprintf(freq_str, sizeof(freq_str), "%.6f", (double)e->freq_hz / 1.0e6);
  fprintf(f, "<call:%zu>%s ", strlen(e->dx_call), e->dx_call);
  if (e->dx_grid[0]) fprintf(f, "<gridsquare:%zu>%s ", strlen(e->dx_grid), e->dx_grid);
  fprintf(f, "<mode:3>FT8 ");
  fprintf(f, "<rst_sent:%zu>%s <rst_rcvd:%zu>%s ",
          strlen(e->rpt_sent), e->rpt_sent, strlen(e->rpt_rcvd), e->rpt_rcvd);
  fprintf(f, "<qso_date:%zu>%s <time_on:%zu>%s ",
          strlen(e->date_utc), e->date_utc, strlen(e->time_utc), e->time_utc);
  fprintf(f, "<freq:%zu>%s ", strlen(freq_str), freq_str);
  if (e->my_call[0]) fprintf(f, "<station_callsign:%zu>%s ", strlen(e->my_call), e->my_call);
  if (e->my_grid[0]) fprintf(f, "<my_gridsquare:%zu>%s ", strlen(e->my_grid), e->my_grid);
  fprintf(f, "<eor>\n");
  fclose(f);
  return true;
}

size_t ft8_qso_to_tsv(ft8_qso_t const * q, char * out, size_t out_sz)
{
  int n = snprintf(out, out_sz,
      "state=%s\ttx_enabled=%d\tauto_seq=%d\ttx_even=%d\thold_tx=%d\t"
      "active_tx=%d\ttx_cycles=%d\tlogged=%d\tdx_call=%s\tdx_grid=%s\t"
      "rpt_sent=%s\trpt_rcvd=%s\tactive_msg=%s\t"
      "tx1=%s\ttx2=%s\ttx3=%s\ttx4=%s\ttx5=%s\ttx6=%s",
      ft8_qso_state_name(q->state),
      q->tx_enabled ? 1 : 0, q->auto_seq ? 1 : 0, q->tx_even ? 1 : 0,
      q->hold_tx_freq ? 1 : 0, q->active_tx_idx, q->tx_cycles, q->logged_count,
      q->dx_call, q->dx_grid, q->rpt_sent, q->rpt_rcvd, q->active_msg,
      q->tx_msgs[0], q->tx_msgs[1], q->tx_msgs[2],
      q->tx_msgs[3], q->tx_msgs[4], q->tx_msgs[5]);
  if (n < 0) return 0;
  return (size_t)n < out_sz ? (size_t)n : (out_sz ? out_sz - 1 : 0);
}
