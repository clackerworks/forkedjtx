#include "Engine/wspr_tx.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint8_t const kWsprSync[WSPR_NSYM] = {
  1,1,0,0,0,0,0,0,1,0,0,0,1,1,1,0,0,0,1,0,
  0,1,0,1,1,1,1,0,0,0,0,0,0,0,1,0,0,1,0,1,
  0,0,0,0,0,0,1,0,1,1,0,0,1,1,0,1,0,0,0,1,
  1,0,1,0,0,0,0,1,1,0,1,0,1,0,1,0,1,0,0,1,
  0,0,1,0,1,1,0,0,0,1,1,0,1,0,1,0,0,0,1,0,
  0,0,0,0,1,0,0,1,0,0,1,1,1,0,1,1,0,0,1,1,
  0,1,0,0,0,1,1,1,0,0,0,0,0,1,0,1,0,0,1,1,
  0,0,0,0,0,0,0,1,1,0,1,0,1,1,0,0,0,1,1,0,
  0,0
};

/* Bob Jenkins lookup3 hash (exact match to lib/wsprd/nhash.c, 15-bit mask). */
#define WSPR_ROT(x, k) (((x) << (k)) | ((x) >> (32 - (k))))
#define WSPR_MIX(a, b, c) do { \
  a -= c; a ^= WSPR_ROT(c,  4); c += b; \
  b -= a; b ^= WSPR_ROT(a,  6); a += c; \
  c -= b; c ^= WSPR_ROT(b,  8); b += a; \
  a -= c; a ^= WSPR_ROT(c, 16); c += b; \
  b -= a; b ^= WSPR_ROT(a, 19); a += c; \
  c -= b; c ^= WSPR_ROT(b,  4); b += a; \
} while (0)
#define WSPR_FINAL(a, b, c) do { \
  c ^= b; c -= WSPR_ROT(b, 14); \
  a ^= c; a -= WSPR_ROT(c, 11); \
  b ^= a; b -= WSPR_ROT(a, 25); \
  c ^= b; c -= WSPR_ROT(b, 16); \
  a ^= c; a -= WSPR_ROT(c,  4); \
  b ^= a; b -= WSPR_ROT(a, 14); \
  c ^= b; c -= WSPR_ROT(b, 24); \
} while (0)

static uint32_t wspr_nhash(void const * key, size_t length, uint32_t initval)
{
  uint32_t a, b, c;
  uint8_t const * k = (uint8_t const *)key;
  a = b = c = 0xdeadbeefU + (uint32_t)length + initval;

  while (length > 12) {
    a += (uint32_t)k[0]  | ((uint32_t)k[1]  << 8) | ((uint32_t)k[2]  << 16) | ((uint32_t)k[3]  << 24);
    b += (uint32_t)k[4]  | ((uint32_t)k[5]  << 8) | ((uint32_t)k[6]  << 16) | ((uint32_t)k[7]  << 24);
    c += (uint32_t)k[8]  | ((uint32_t)k[9]  << 8) | ((uint32_t)k[10] << 16) | ((uint32_t)k[11] << 24);
    WSPR_MIX(a, b, c);
    length -= 12;
    k += 12;
  }
  switch (length) {
  case 12: c += (uint32_t)k[11] << 24; /* fallthrough */
  case 11: c += (uint32_t)k[10] << 16; /* fallthrough */
  case 10: c += (uint32_t)k[9]  << 8;  /* fallthrough */
  case 9:  c += (uint32_t)k[8];        /* fallthrough */
  case 8:  b += (uint32_t)k[7]  << 24; /* fallthrough */
  case 7:  b += (uint32_t)k[6]  << 16; /* fallthrough */
  case 6:  b += (uint32_t)k[5]  << 8;  /* fallthrough */
  case 5:  b += (uint32_t)k[4];        /* fallthrough */
  case 4:  a += (uint32_t)k[3]  << 24; /* fallthrough */
  case 3:  a += (uint32_t)k[2]  << 16; /* fallthrough */
  case 2:  a += (uint32_t)k[1]  << 8;  /* fallthrough */
  case 1:  a += (uint32_t)k[0]; break;
  case 0:  return c & 32767U;
  }
  WSPR_FINAL(a, b, c);
  return c & 32767U;
}

int wspr_snap_power_dbm(int dbm)
{
  static int const kNu[10] = { 0, -1, 1, 0, -1, 2, 1, 0, -1, 1 };
  if (dbm < 0) dbm = 0;
  if (dbm > 60) dbm = 60;
  return dbm + kNu[dbm % 10];
}

static int call_char_code(char ch)
{
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'A' && ch <= 'Z') return ch - 'A' + 10;
  if (ch == ' ') return 36;
  return -1;
}

static int loc_char_code(char ch)
{
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'A' && ch <= 'R') return ch - 'A';
  return -1;
}

/* Check if s is a valid 3..6 char standard WSPR Type 1 callsign:
 * digit in position 1 or 2, letters/spaces after digit, <=3 trailing letters. */
static bool is_wspr_std_call(char const * s)
{
  if (!s) return false;
  size_t n = strlen(s);
  if (n < 3 || n > 6) return false;
  for (size_t i = 0; i < n; ++i) {
    unsigned char ch = (unsigned char)s[i];
    if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9'))) return false;
  }
  char c6[6] = { ' ', ' ', ' ', ' ', ' ', ' ' };
  if (n >= 3 && isdigit((unsigned char)s[2])) {
    for (size_t i = 0; i < n; ++i) c6[i] = s[i];
  } else if (isdigit((unsigned char)s[1])) {
    if (n > 5) return false;
    for (size_t i = 0; i < n; ++i) c6[i + 1] = s[i];
  } else {
    return false;
  }
  /* Position 2 must be digit, positions 3..5 must be A-Z or space */
  if (!isdigit((unsigned char)c6[2])) return false;
  for (int i = 3; i < 6; ++i) {
    if (c6[i] != ' ' && !(c6[i] >= 'A' && c6[i] <= 'Z')) return false;
  }
  return true;
}

static bool pack_wspr_call6(char const * s, uint32_t * out_n)
{
  size_t n = strlen(s);
  if (n == 0 || n > 6) return false;
  char c6[6] = { ' ', ' ', ' ', ' ', ' ', ' ' };
  if (n >= 3 && isdigit((unsigned char)s[2])) {
    for (size_t i = 0; i < n; ++i) c6[i] = s[i];
  } else if (n >= 2 && isdigit((unsigned char)s[1])) {
    if (n > 5) return false;
    for (size_t i = 0; i < n; ++i) c6[i + 1] = s[i];
  } else {
    return false;
  }
  int v[6];
  for (int i = 0; i < 6; ++i) {
    v[i] = call_char_code(c6[i]);
    if (v[i] < 0) return false;
  }
  if (v[2] > 9 || v[3] < 10 || v[4] < 10 || v[5] < 10) return false;
  uint32_t res = (uint32_t)v[0];
  res = res * 36U + (uint32_t)v[1];
  res = res * 10U + (uint32_t)v[2];
  res = res * 27U + (uint32_t)(v[3] - 10);
  res = res * 27U + (uint32_t)(v[4] - 10);
  res = res * 27U + (uint32_t)(v[5] - 10);
  *out_n = res;
  return true;
}

static bool is_valid_alnum(char const * s)
{
  if (!s || !*s) return false;
  for (; *s; ++s) {
    if (!((*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9'))) return false;
  }
  return true;
}

bool wspr_normalize_call(char const * raw_call, char * out, size_t out_sz, bool * is_compound_out)
{
  if (is_compound_out) *is_compound_out = false;
  if (!out || out_sz == 0) return false;
  out[0] = '\0';
  if (!raw_call || !*raw_call) return false;

  char clean[32];
  size_t cn = 0;
  for (char const * p = raw_call; *p && cn + 1 < sizeof(clean); ++p) {
    if (*p == '<' || *p == '>' || isspace((unsigned char)*p)) continue;
    clean[cn++] = (char)toupper((unsigned char)*p);
  }
  clean[cn] = '\0';

  char const * slash = strchr(clean, '/');
  if (!slash) {
    if (!is_wspr_std_call(clean)) return false;
    snprintf(out, out_sz, "%s", clean);
    return true;
  }

  /* Split at slash: left / right */
  char left[16] = "", right[16] = "";
  size_t llen = (size_t)(slash - clean);
  if (llen == 0 || llen >= sizeof(left)) return false;
  memcpy(left, clean, llen);
  left[llen] = '\0';
  snprintf(right, sizeof(right), "%s", slash + 1);
  if (!right[0] || strchr(right, '/') != NULL) return false;
  if (!is_valid_alnum(left) || !is_valid_alnum(right)) return false;

  if (is_compound_out) *is_compound_out = true;

  /* Case 1: Already valid prefix/call (1..3 char prefix + standard 3..6 char base) */
  if (strlen(left) <= 3 && is_wspr_std_call(right)) {
    snprintf(out, out_sz, "%s/%s", left, right);
    return true;
  }

  /* Case 2: Standard base + 1-char suffix (/0..9 or /A..Z) */
  if (is_wspr_std_call(left) && strlen(right) == 1) {
    snprintf(out, out_sz, "%s/%s", left, right);
    return true;
  }

  /* Case 3: Standard base + 2-digit numeric suffix (/10..99) */
  if (is_wspr_std_call(left) && strlen(right) == 2 &&
      isdigit((unsigned char)right[0]) && isdigit((unsigned char)right[1]) &&
      right[0] >= '1') {
    snprintf(out, out_sz, "%s/%s", left, right);
    return true;
  }

  /* Case 4: Standard base + 2..3 char alphanumeric area/country suffix (e.g. VE4FEB/W5):
   * WSPR-2 Type 2 cannot encode a 2-char alphanumeric suffix, so flip to legal prefix form W5/VE4FEB! */
  if (is_wspr_std_call(left) && strlen(right) >= 2 && strlen(right) <= 3) {
    snprintf(out, out_sz, "%s/%s", right, left);
    return true;
  }

  return false;
}

static bool pack_wspr_prefix(char const * call, uint32_t * out_n, uint32_t * out_ng, int * out_nadd)
{
  char const * slash = strchr(call, '/');
  if (!slash) return false;
  char left[16] = "", right[16] = "";
  size_t llen = (size_t)(slash - call);
  if (llen == 0 || llen >= sizeof(left)) return false;
  memcpy(left, call, llen);
  left[llen] = '\0';
  snprintf(right, sizeof(right), "%s", slash + 1);
  size_t rlen = strlen(right);

  /* Prefix form: 1..3 char prefix / standard call (if rlen >= 3 and is_wspr_std_call(right)) */
  if (llen <= 3 && rlen >= 3 && is_wspr_std_call(right)) {
    if (!pack_wspr_call6(right, out_n)) return false;
    uint32_t m = 0;
    if (llen == 1)      m = 36U * 37U + 36U;
    else if (llen == 2) m = 36U;
    for (size_t i = 0; i < llen; ++i) {
      int nc = call_char_code(left[i]);
      if (nc < 0) return false;
      m = m * 37U + (uint32_t)nc;
    }
    if (m >= 32768U) {
      *out_ng = m - 32768U;
      *out_nadd = 1;
    } else {
      *out_ng = m;
      *out_nadd = 0;
    }
    return true;
  }

  /* 1-char suffix: call / [0-9A-Z] */
  if (is_wspr_std_call(left) && rlen == 1) {
    if (!pack_wspr_call6(left, out_n)) return false;
    int nc = call_char_code(right[0]);
    if (nc < 0 || nc > 35) return false;
    *out_ng = (uint32_t)(60000 - 32768 + nc);
    *out_nadd = 1;
    return true;
  }

  /* 2-digit suffix: call / [10..99] */
  if (is_wspr_std_call(left) && rlen == 2 &&
      isdigit((unsigned char)right[0]) && isdigit((unsigned char)right[1]) &&
      right[0] >= '1') {
    if (!pack_wspr_call6(left, out_n)) return false;
    int num = (right[0] - '0') * 10 + (right[1] - '0');
    *out_ng = (uint32_t)(60000 - 32768 + 26 + num);
    *out_nadd = 1;
    return true;
  }
  return false;
}

static uint8_t parity32(uint32_t x)
{
  x ^= x >> 16;
  x ^= x >> 8;
  x ^= x >> 4;
  x &= 0x0fU;
  return (uint8_t)((0x6996U >> x) & 1U);
}

static void wspr_convolve_and_interleave(uint8_t const data[11], uint8_t symbols[WSPR_NSYM])
{
  uint8_t bits[162];
  uint32_t reg = 0;
  int bi = 0;
  for (int i = 0; i < 11 && bi < 162; ++i) {
    for (int b = 7; b >= 0 && bi < 162; --b) {
      reg = (reg << 1) | ((uint32_t)(data[i] >> b) & 1U);
      if (bi < 162) bits[bi++] = parity32(reg & 0xF2D05351U);
      if (bi < 162) bits[bi++] = parity32(reg & 0xE4613C47U);
    }
  }

  uint8_t inter[WSPR_NSYM];
  int p = 0;
  for (unsigned int i = 0; i < 256 && p < WSPR_NSYM; ++i) {
    /* 8-bit bit reversal */
    unsigned int j = 0;
    for (int k = 0; k < 8; ++k) {
      j = (j << 1) | ((i >> k) & 1U);
    }
    if (j < (unsigned int)WSPR_NSYM) {
      inter[j] = bits[p++];
    }
  }

  for (int i = 0; i < WSPR_NSYM; ++i) {
    symbols[i] = (uint8_t)(2U * inter[i] + kWsprSync[i]);
  }
}

bool wspr_encode_symbols(char const * msg, uint8_t symbols_out[WSPR_NSYM],
                         char * err_out, size_t err_sz)
{
  if (!msg || !*msg || !symbols_out) {
    if (err_out) snprintf(err_out, err_sz, "Empty WSPR message");
    return false;
  }

  char buf[64];
  snprintf(buf, sizeof(buf), "%s", msg);
  for (char * p = buf; *p; ++p) *p = (char)toupper((unsigned char)*p);

  char * tok[4] = {0};
  int ntok = 0;
  char * sp = NULL;
  for (char * w = strtok_r(buf, " \t", &sp); w && ntok < 4; w = strtok_r(NULL, " \t", &sp)) {
    tok[ntok++] = w;
  }

  uint32_t n = 0;
  uint32_t m = 0;

  if (ntok == 3 && tok[0][0] == '<') {
    /* Type 3: <CALL> GRID6 PWR */
    char call[32];
    size_t cn = 0;
    for (char const * p = tok[0]; *p && cn + 1 < sizeof(call); ++p) {
      if (*p != '<' && *p != '>') call[cn++] = *p;
    }
    call[cn] = '\0';
    if (cn < 3) {
      if (err_out) snprintf(err_out, err_sz, "Invalid WSPR Type 3 callsign");
      return false;
    }
    char const * grid = tok[1];
    size_t gl = strlen(grid);
    if (gl != 4 && gl != 6) {
      if (err_out) snprintf(err_out, err_sz, "WSPR Type 3 grid must be 4 or 6 chars: '%.16s'", grid);
      return false;
    }
    char g6[7];
    /* Rotate 6-char grid: g6[0..4] = grid[1..5], g6[5] = grid[0] (matching wsprsim_utils.c) */
    if (gl == 6) {
      g6[0] = grid[1]; g6[1] = grid[2]; g6[2] = grid[3];
      g6[3] = grid[4]; g6[4] = grid[5]; g6[5] = grid[0]; g6[6] = '\0';
    } else {
      g6[0] = grid[1]; g6[1] = grid[2]; g6[2] = grid[3];
      g6[3] = ' ';     g6[4] = ' ';     g6[5] = grid[0]; g6[6] = '\0';
    }
    if (!pack_wspr_call6(g6, &n)) {
      if (err_out) snprintf(err_out, err_sz, "Invalid WSPR Type 3 grid: '%.16s'", grid);
      return false;
    }
    int pwr = wspr_snap_power_dbm(atoi(tok[2]));
    int ntype = -(pwr + 1);
    uint32_t ihash = wspr_nhash(call, strlen(call), 146U);
    m = (uint32_t)((int32_t)(128U * ihash) + ntype + 64);
  } else if (ntok == 2 && strchr(tok[0], '/') != NULL) {
    /* Type 2: PFX/CALL PWR or CALL/S PWR */
    uint32_t ng = 0;
    int nadd = 0;
    if (!pack_wspr_prefix(tok[0], &n, &ng, &nadd)) {
      if (err_out) snprintf(err_out, err_sz, "Invalid WSPR Type 2 compound call: '%.24s'", tok[0]);
      return false;
    }
    int pwr = wspr_snap_power_dbm(atoi(tok[1]));
    int ntype = pwr + 1 + nadd;
    m = 128U * ng + (uint32_t)(ntype + 64);
  } else if (ntok == 3 && strchr(tok[0], '/') == NULL) {
    /* Type 1: CALL GRID4 PWR */
    if (!pack_wspr_call6(tok[0], &n)) {
      if (err_out) snprintf(err_out, err_sz, "Invalid WSPR Type 1 callsign: '%.24s'", tok[0]);
      return false;
    }
    char const * grid = tok[1];
    if (strlen(grid) < 4) {
      if (err_out) snprintf(err_out, err_sz, "WSPR Type 1 grid must be >= 4 chars: '%.16s'", grid);
      return false;
    }
    int g0 = loc_char_code(grid[0]), g1 = loc_char_code(grid[1]);
    int g2 = loc_char_code(grid[2]), g3 = loc_char_code(grid[3]);
    if (g0 < 0 || g1 < 0 || g2 < 0 || g3 < 0 || g0 > 17 || g1 > 17 || g2 > 9 || g3 > 9) {
      if (err_out) snprintf(err_out, err_sz, "Invalid WSPR grid locator: '%.16s'", grid);
      return false;
    }
    int pwr = wspr_snap_power_dbm(atoi(tok[2]));
    uint32_t gm = (uint32_t)((179 - 10 * g0 - g2) * 180 + 10 * g1 + g3);
    m = gm * 128U + (uint32_t)(pwr + 64);
  } else {
    if (err_out) snprintf(err_out, err_sz, "Unsupported WSPR message format: '%.32s'", msg);
    return false;
  }

  uint8_t data[11] = {0};
  data[0] = (uint8_t)((n >> 20) & 0xFFU);
  data[1] = (uint8_t)((n >> 12) & 0xFFU);
  data[2] = (uint8_t)((n >> 4)  & 0xFFU);
  data[3] = (uint8_t)(((n & 0x0FU) << 4) | ((m >> 18) & 0x0FU));
  data[4] = (uint8_t)((m >> 10) & 0xFFU);
  data[5] = (uint8_t)((m >> 2)  & 0xFFU);
  data[6] = (uint8_t)((m & 0x03U) << 6);

  wspr_convolve_and_interleave(data, symbols_out);
  return true;
}

void wspr_tx_init(wspr_tx_state_t * s, char const * my_call, char const * my_grid,
                  int power_dbm, int tx_pct, int tx_freq_hz)
{
  memset(s, 0, sizeof(*s));
  s->tx_enabled = false;
  s->tx_next = false;
  s->tx_pct = (tx_pct < 0) ? 0 : (tx_pct > 100 ? 100 : tx_pct);
  s->power_dbm = wspr_snap_power_dbm(power_dbm);
  s->tx_freq_hz = (tx_freq_hz >= 1400 && tx_freq_hz <= 1600) ? tx_freq_hz : 1500;
  wspr_tx_set_station(s, my_call, my_grid);
}

void wspr_tx_set_station(wspr_tx_state_t * s, char const * my_call, char const * my_grid)
{
  snprintf(s->my_call, sizeof(s->my_call), "%s", my_call ? my_call : "");
  for (char * p = s->my_call; *p; ++p) *p = (char)toupper((unsigned char)*p);
  snprintf(s->my_grid, sizeof(s->my_grid), "%.6s", my_grid ? my_grid : "");
  for (char * p = s->my_grid; *p; ++p) *p = (char)toupper((unsigned char)*p);
  if (!wspr_normalize_call(s->my_call, s->wspr_call, sizeof(s->wspr_call), &s->is_compound)) {
    s->wspr_call[0] = '\0';
    s->is_compound = false;
  }
  s->send_type3 = false;
  wspr_tx_refresh_preview(s);
}

void wspr_tx_refresh_preview(wspr_tx_state_t * s)
{
  if (!s->wspr_call[0]) {
    snprintf(s->next_msg, sizeof(s->next_msg), "(invalid callsign)");
    return;
  }
  int pwr = wspr_snap_power_dbm(s->power_dbm);
  char grid4[5] = "AA00";
  if (strlen(s->my_grid) >= 4) {
    memcpy(grid4, s->my_grid, 4);
    grid4[4] = '\0';
  }
  if (!s->is_compound) {
    snprintf(s->next_msg, sizeof(s->next_msg), "%s %s %d", s->wspr_call, grid4, pwr);
  } else if (s->send_type3 && strlen(s->my_grid) >= 4) {
    snprintf(s->next_msg, sizeof(s->next_msg), "<%s> %s %d", s->wspr_call, s->my_grid, pwr);
  } else {
    snprintf(s->next_msg, sizeof(s->next_msg), "%s %d", s->wspr_call, pwr);
  }
}

void wspr_mod_start(wspr_mod_t * m, uint8_t const symbols[WSPR_NSYM], double f0_hz, double amp)
{
  memcpy(m->symbols, symbols, WSPR_NSYM);
  m->f0_hz = f0_hz;
  m->amp = (amp > 0.0 && amp <= 1.0) ? amp : 0.90;
  m->phi = 0.0;
  m->pos = 0;
  m->active = true;
}

size_t wspr_mod_pull(wspr_mod_t * m, int16_t * out, size_t frames)
{
  if (!m->active || m->pos >= (size_t)WSPR_NWAVE) {
    m->active = false;
    return 0;
  }
  size_t avail = (size_t)WSPR_NWAVE - m->pos;
  size_t take = (frames < avail) ? frames : avail;

  double const twopi = 2.0 * M_PI;
  double const df = (double)WSPR_FS / (double)WSPR_NSPS; /* 12000/8192 = 1.46484375 Hz */
  double const gain = 32767.0 * m->amp;
  size_t const nramp = 960; /* 20 ms raised-cosine ramp at 48 kHz */

  for (size_t i = 0; i < take; ++i) {
    size_t k = m->pos + i;
    size_t sym_idx = k / (size_t)WSPR_NSPS;
    if (sym_idx >= (size_t)WSPR_NSYM) sym_idx = WSPR_NSYM - 1;
    double freq = m->f0_hz + ((double)m->symbols[sym_idx] - 1.5) * df;

    double env = 1.0;
    if (k < nramp) {
      env = 0.5 * (1.0 - cos(M_PI * (double)k / (double)nramp));
    } else if (k >= (size_t)WSPR_NWAVE - nramp) {
      size_t r = k - ((size_t)WSPR_NWAVE - nramp);
      env = 0.5 * (1.0 + cos(M_PI * (double)r / (double)nramp));
    }

    double sample = sin(m->phi) * env * gain;
    if (sample > 32767.0) sample = 32767.0;
    if (sample < -32768.0) sample = -32768.0;
    out[i] = (int16_t)lrint(sample);

    m->phi += twopi * freq / (double)WSPR_FS;
    if (m->phi >= twopi) m->phi = fmod(m->phi, twopi);
  }

  m->pos += take;
  if (m->pos >= (size_t)WSPR_NWAVE) m->active = false;
  return take;
}

size_t wspr_tx_to_tsv(wspr_tx_state_t const * s, char * out, size_t out_sz)
{
  int n = snprintf(out, out_sz,
      "tx_enabled=%d\ttx_next=%d\ttx_pct=%d\tpower_dbm=%d\ttx_freq_hz=%d\t"
      "tx_count=%d\tis_compound=%d\twspr_call=%s\tnext_msg=%s\tlast_msg=%s",
      s->tx_enabled ? 1 : 0, s->tx_next ? 1 : 0, s->tx_pct, s->power_dbm,
      s->tx_freq_hz, s->tx_count, s->is_compound ? 1 : 0,
      s->wspr_call, s->next_msg, s->last_msg);
  if (n < 0) return 0;
  return (size_t)n < out_sz ? (size_t)n : (out_sz ? out_sz - 1 : 0);
}
