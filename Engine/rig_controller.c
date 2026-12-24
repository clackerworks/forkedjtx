#include "Engine/rig_controller.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

typedef struct rig_backend rig_backend_t;

typedef struct {
  bool (*open)(rig_backend_t * b, char * err, size_t err_sz);
  void (*close)(rig_backend_t * b);
  bool (*get_freq)(rig_backend_t * b, freq_hz_t * hz);
  bool (*set_freq)(rig_backend_t * b, freq_hz_t hz);
  bool (*get_mode)(rig_backend_t * b, rig_mode_t * mode);
  bool (*set_mode)(rig_backend_t * b, rig_mode_t mode);
  bool (*get_ptt)(rig_backend_t * b, bool * on);
  bool (*set_ptt)(rig_backend_t * b, bool on);
} rig_backend_ops_t;

struct rig_backend {
  rig_backend_ops_t const * ops;
  rig_params_t params;
  int fd;
  int ptt_fd;
  bool ptt_state;
  bool tq_supported;
  freq_hz_t dummy_freq;
  rig_mode_t dummy_mode;
  char rx_buf[1024];
  size_t rx_len;
};

static int64_t mono_ms(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

/* --- 1. Dummy backend --- */
static bool dummy_open(rig_backend_t * b, char * err, size_t err_sz) { (void)b; (void)err; (void)err_sz; return true; }
static void dummy_close(rig_backend_t * b) { b->ptt_state = false; }
static bool dummy_get_freq(rig_backend_t * b, freq_hz_t * hz) { *hz = b->dummy_freq; return true; }
static bool dummy_set_freq(rig_backend_t * b, freq_hz_t hz) { b->dummy_freq = hz; return true; }
static bool dummy_get_mode(rig_backend_t * b, rig_mode_t * m) { *m = b->dummy_mode; return true; }
static bool dummy_set_mode(rig_backend_t * b, rig_mode_t m) { b->dummy_mode = m; return true; }
static bool dummy_get_ptt(rig_backend_t * b, bool * on) { *on = b->ptt_state; return true; }
static bool dummy_set_ptt(rig_backend_t * b, bool on) { b->ptt_state = on; return true; }

static rig_backend_ops_t const kDummyOps = {
  dummy_open, dummy_close, dummy_get_freq, dummy_set_freq,
  dummy_get_mode, dummy_set_mode, dummy_get_ptt, dummy_set_ptt
};

/* --- Serial helpers --- */
static speed_t baud_to_speed(int baud)
{
  switch (baud) {
  case 1200:   return B1200;
  case 2400:   return B2400;
  case 4800:   return B4800;
  case 9600:   return B9600;
  case 19200:  return B19200;
  case 38400:  return B38400;
  case 57600:  return B57600;
  case 115200: return B115200;
  default:     return B4800;
  }
}

static void set_modem_line(int fd, int bit, bool high)
{
  if (fd < 0) return;
  int st = 0;
  if (ioctl(fd, TIOCMGET, &st) != 0) return;
  if (high) st |= bit;
  else      st &= ~bit;
  ioctl(fd, TIOCMSET, &st);
}

static int open_serial_port(char const * dev, rig_params_t const * p, char * err, size_t err_sz)
{
  int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    snprintf(err, err_sz, "Failed to open serial port '%s': %s", dev, strerror(errno));
    return -1;
  }
  struct termios tio;
  if (tcgetattr(fd, &tio) != 0) {
    snprintf(err, err_sz, "tcgetattr failed on '%s': %s", dev, strerror(errno));
    close(fd);
    return -1;
  }
  cfmakeraw(&tio);
  tio.c_cflag |= (CLOCAL | CREAD);
  tio.c_cflag &= ~CSIZE;
  tio.c_cflag |= (p->data_bits == DATA_BITS_7) ? CS7 : CS8;
  if (p->stop_bits == STOP_BITS_2) tio.c_cflag |= CSTOPB;
  else tio.c_cflag &= ~CSTOPB;
  tio.c_cflag &= ~PARENB;
  if (p->handshake == HANDSHAKE_HARDWARE) tio.c_cflag |= CRTSCTS;
  else tio.c_cflag &= ~CRTSCTS;
  if (p->handshake == HANDSHAKE_XONXOFF) tio.c_iflag |= (IXON | IXOFF);
  else tio.c_iflag &= ~(IXON | IXOFF | IXANY);

  speed_t spd = baud_to_speed(p->baud > 0 ? p->baud : 4800);
  cfsetispeed(&tio, spd);
  cfsetospeed(&tio, spd);
  if (tcsetattr(fd, TCSANOW, &tio) != 0) {
    snprintf(err, err_sz, "tcsetattr failed on '%s': %s", dev, strerror(errno));
    close(fd);
    return -1;
  }
  tcflush(fd, TCIOFLUSH);
  if (p->force_dtr) set_modem_line(fd, TIOCM_DTR, p->dtr_high);
  if (p->force_rts) set_modem_line(fd, TIOCM_RTS, p->rts_high);
  return fd;
}

/* --- 2. Native Kenwood / QDX / QMX / Elecraft serial backend --- */
static bool kw_write(rig_backend_t * b, char const * cmd)
{
  if (b->fd < 0) return false;
  size_t len = strlen(cmd);
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(b->fd, cmd + off, len - off);
    if (n > 0) {
      off += (size_t)n;
    } else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
      struct pollfd pfd = { .fd = b->fd, .events = POLLOUT };
      if (poll(&pfd, 1, 200) <= 0) return false;
    } else {
      return false;
    }
  }
  return true;
}

static bool kw_query(rig_backend_t * b, char const * cmd, char * out, size_t out_sz, int timeout_ms)
{
  if (b->fd < 0 || out_sz < 2) return false;
  tcflush(b->fd, TCIFLUSH);
  if (!kw_write(b, cmd)) return false;

  size_t len = 0;
  out[0] = '\0';
  int64_t deadline = mono_ms() + timeout_ms;
  while (true) {
    int64_t rem = deadline - mono_ms();
    if (rem <= 0) break;
    struct pollfd pfd = { .fd = b->fd, .events = POLLIN };
    int r = poll(&pfd, 1, (int)rem);
    if (r < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (r == 0) break;
    if (pfd.revents & POLLIN) {
      ssize_t n = read(b->fd, out + len, out_sz - 1 - len);
      if (n > 0) {
        len += (size_t)n;
        out[len] = '\0';
        if (strchr(out, ';')) return true;
        if (len + 1 >= out_sz) break;
      } else if (n == 0) {
        return false;
      }
    } else if (pfd.revents & (POLLERR | POLLHUP)) {
      return false;
    }
  }
  return strchr(out, ';') != NULL;
}

static bool kw_get_freq(rig_backend_t * b, freq_hz_t * hz)
{
  char resp[128];
  if (!kw_query(b, "FA;", resp, sizeof(resp), 400)) return false;
  char const * p = strstr(resp, "FA");
  if (!p) return false;
  p += 2;
  char digits[32];
  size_t dn = 0;
  while (*p && *p != ';' && dn + 1 < sizeof(digits)) {
    if (*p >= '0' && *p <= '9') digits[dn++] = *p;
    ++p;
  }
  digits[dn] = '\0';
  if (dn == 0) return false;
  *hz = (freq_hz_t)strtoull(digits, NULL, 10);
  return *hz > 0;
}

static bool kw_set_freq(rig_backend_t * b, freq_hz_t hz)
{
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "FA%011llu;", (unsigned long long)hz);
  return kw_write(b, cmd);
}

static bool kw_get_mode(rig_backend_t * b, rig_mode_t * mode)
{
  char resp[64];
  if (!kw_query(b, "MD;", resp, sizeof(resp), 300)) return false;
  char const * p = strstr(resp, "MD");
  if (!p || !p[2]) return false;
  switch (p[2]) {
  case '1': *mode = RIG_MODE_LSB; break;
  case '2': *mode = RIG_MODE_USB; break;
  case '3': *mode = RIG_MODE_CW; break;
  case '4': *mode = RIG_MODE_FM; break;
  case '5': *mode = RIG_MODE_AM; break;
  case '6': *mode = RIG_MODE_FSK; break;
  case '7': *mode = RIG_MODE_CWR; break;
  case '9': *mode = RIG_MODE_FSKR; break;
  default:  *mode = RIG_MODE_UNK; break;
  }
  return true;
}

static bool kw_set_mode(rig_backend_t * b, rig_mode_t mode)
{
  char code = '2';
  switch (mode) {
  case RIG_MODE_LSB: code = '1'; break;
  case RIG_MODE_USB:
  case RIG_MODE_DIG_U: code = '2'; break;
  case RIG_MODE_CW: code = '3'; break;
  case RIG_MODE_FM:
  case RIG_MODE_DIG_FM: code = '4'; break;
  case RIG_MODE_AM: code = '5'; break;
  case RIG_MODE_FSK:
  case RIG_MODE_DIG_L: code = '6'; break;
  case RIG_MODE_CWR: code = '7'; break;
  case RIG_MODE_FSKR: code = '9'; break;
  default: return true;
  }
  char cmd[8] = { 'M', 'D', code, ';', '\0' };
  return kw_write(b, cmd);
}

static bool kw_set_ptt(rig_backend_t * b, bool on)
{
  if (b->params.ptt_type == PTT_CAT) {
    bool ok = kw_write(b, on ? "TX;" : "RX;");
    if (ok) b->ptt_state = on;
    return ok;
  }
  if (b->params.ptt_type == PTT_DTR || b->params.ptt_type == PTT_RTS) {
    int tfd = (b->ptt_fd >= 0) ? b->ptt_fd : b->fd;
    int bit = (b->params.ptt_type == PTT_DTR) ? TIOCM_DTR : TIOCM_RTS;
    set_modem_line(tfd, bit, on);
    b->ptt_state = on;
    return true;
  }
  b->ptt_state = on;
  return true;
}

static bool kw_get_ptt(rig_backend_t * b, bool * on)
{
  if (b->params.ptt_type != PTT_CAT) {
    *on = b->ptt_state;
    return true;
  }
  char resp[128];
  if (b->tq_supported && kw_query(b, "TQ;", resp, sizeof(resp), 250)) {
    char const * p = strstr(resp, "TQ");
    if (p && (p[2] == '0' || p[2] == '1')) {
      *on = (p[2] == '1');
      b->ptt_state = *on;
      return true;
    }
    if (strstr(resp, "?;")) b->tq_supported = false;
  }
  if (kw_query(b, "IF;", resp, sizeof(resp), 300)) {
    char const * p = strstr(resp, "IF");
    if (p && strlen(p) > 28) {
      *on = (p[28] == '1');
      b->ptt_state = *on;
      return true;
    }
  }
  *on = b->ptt_state;
  return true;
}

static void kw_close(rig_backend_t * b)
{
  if (b->ptt_state) kw_set_ptt(b, false);
  if (b->ptt_fd >= 0) { close(b->ptt_fd); b->ptt_fd = -1; }
  if (b->fd >= 0)     { close(b->fd); b->fd = -1; }
}

static bool kw_open(rig_backend_t * b, char * err, size_t err_sz)
{
  if (!b->params.serial_port[0]) {
    snprintf(err, err_sz, "No CAT serial port configured for %s", b->params.rig_name);
    return false;
  }
  b->fd = open_serial_port(b->params.serial_port, &b->params, err, err_sz);
  if (b->fd < 0) return false;
  b->tq_supported = true;

  if ((b->params.ptt_type == PTT_DTR || b->params.ptt_type == PTT_RTS) &&
      b->params.ptt_port[0] && strcmp(b->params.ptt_port, b->params.serial_port) != 0) {
    b->ptt_fd = open(b->params.ptt_port, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (b->ptt_fd < 0) {
      snprintf(err, err_sz, "Failed to open PTT port '%s': %s", b->params.ptt_port, strerror(errno));
      kw_close(b);
      return false;
    }
    set_modem_line(b->ptt_fd, b->params.ptt_type == PTT_DTR ? TIOCM_DTR : TIOCM_RTS, false);
  } else if (b->params.ptt_type == PTT_DTR || b->params.ptt_type == PTT_RTS) {
    set_modem_line(b->fd, b->params.ptt_type == PTT_DTR ? TIOCM_DTR : TIOCM_RTS, false);
  }

  freq_hz_t f = 0;
  if (!kw_get_freq(b, &f)) {
    usleep(80000);
    tcflush(b->fd, TCIOFLUSH);
    if (!kw_get_freq(b, &f)) {
      snprintf(err, err_sz, "No Kenwood/QDX CAT response to 'FA;' on %s", b->params.serial_port);
      kw_close(b);
      return false;
    }
  }
  return true;
}

static rig_backend_ops_t const kKenwoodOps = {
  kw_open, kw_close, kw_get_freq, kw_set_freq,
  kw_get_mode, kw_set_mode, kw_get_ptt, kw_set_ptt
};

/* --- 3. Native rigctld TCP client backend --- */
static bool rigctld_cmd(rig_backend_t * b, char const * req, int want_lines, char lines[][128], int * got_out)
{
  if (b->fd < 0) return false;
  size_t len = strlen(req), off = 0;
  while (off < len) {
    ssize_t n = send(b->fd, req + off, len - off, MSG_NOSIGNAL);
    if (n > 0) off += (size_t)n;
    else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
      struct pollfd pfd = { .fd = b->fd, .events = POLLOUT };
      if (poll(&pfd, 1, 500) <= 0) return false;
    } else return false;
  }

  int got = 0;
  int64_t deadline = mono_ms() + 1000;
  while (got < want_lines) {
    char * nl;
    while ((nl = (char *)memchr(b->rx_buf, '\n', b->rx_len)) != NULL) {
      size_t l = (size_t)(nl - b->rx_buf);
      size_t cp = l;
      if (cp > 0 && b->rx_buf[cp - 1] == '\r') --cp;
      if (cp >= 127) cp = 127;
      memcpy(lines[got], b->rx_buf, cp);
      lines[got][cp] = '\0';
      memmove(b->rx_buf, nl + 1, b->rx_len - (l + 1));
      b->rx_len -= (l + 1);
      ++got;
      if (got >= want_lines || strncmp(lines[got - 1], "RPRT", 4) == 0) {
        if (got_out) *got_out = got;
        return true;
      }
    }
    int64_t rem = deadline - mono_ms();
    if (rem <= 0) return false;
    struct pollfd pfd = { .fd = b->fd, .events = POLLIN };
    int r = poll(&pfd, 1, (int)rem);
    if (r <= 0) {
      if (r < 0 && errno == EINTR) continue;
      return false;
    }
    if (b->rx_len + 1 >= sizeof(b->rx_buf)) return false;
    ssize_t n = recv(b->fd, b->rx_buf + b->rx_len, sizeof(b->rx_buf) - 1 - b->rx_len, 0);
    if (n <= 0) return false;
    b->rx_len += (size_t)n;
  }
  if (got_out) *got_out = got;
  return true;
}

static bool rigctld_get_freq(rig_backend_t * b, freq_hz_t * hz)
{
  char lines[2][128];
  if (!rigctld_cmd(b, "f\n", 1, lines, NULL)) return false;
  if (strncmp(lines[0], "RPRT", 4) == 0) return false;
  *hz = (freq_hz_t)llround(strtod(lines[0], NULL));
  return *hz > 0;
}

static bool rigctld_set_freq(rig_backend_t * b, freq_hz_t hz)
{
  char req[64], lines[2][128];
  snprintf(req, sizeof(req), "F %llu\n", (unsigned long long)hz);
  return rigctld_cmd(b, req, 1, lines, NULL) && strncmp(lines[0], "RPRT 0", 6) == 0;
}

static bool rigctld_get_mode(rig_backend_t * b, rig_mode_t * mode)
{
  char lines[2][128];
  int got = 0;
  if (!rigctld_cmd(b, "m\n", 2, lines, &got) || got < 1) return false;
  char * m = str_trim_inplace(lines[0]);
  if (strcasecmp(m, "USB") == 0) *mode = RIG_MODE_USB;
  else if (strcasecmp(m, "LSB") == 0) *mode = RIG_MODE_LSB;
  else if (strcasecmp(m, "PKTUSB") == 0) *mode = RIG_MODE_DIG_U;
  else if (strcasecmp(m, "PKTLSB") == 0) *mode = RIG_MODE_DIG_L;
  else if (strcasecmp(m, "CW") == 0) *mode = RIG_MODE_CW;
  else if (strcasecmp(m, "CWR") == 0) *mode = RIG_MODE_CWR;
  else if (strcasecmp(m, "AM") == 0) *mode = RIG_MODE_AM;
  else if (strcasecmp(m, "FM") == 0) *mode = RIG_MODE_FM;
  else *mode = RIG_MODE_UNK;
  return true;
}

static bool rigctld_set_mode(rig_backend_t * b, rig_mode_t mode)
{
  char const * m = "USB";
  switch (mode) {
  case RIG_MODE_LSB: m = "LSB"; break;
  case RIG_MODE_USB: m = "USB"; break;
  case RIG_MODE_DIG_U: m = "PKTUSB"; break;
  case RIG_MODE_DIG_L: m = "PKTLSB"; break;
  case RIG_MODE_CW: m = "CW"; break;
  case RIG_MODE_CWR: m = "CWR"; break;
  case RIG_MODE_AM: m = "AM"; break;
  case RIG_MODE_FM: m = "FM"; break;
  default: return true;
  }
  char req[64], lines[2][128];
  snprintf(req, sizeof(req), "M %s 0\n", m);
  return rigctld_cmd(b, req, 1, lines, NULL) && strncmp(lines[0], "RPRT 0", 6) == 0;
}

static bool rigctld_get_ptt(rig_backend_t * b, bool * on)
{
  char lines[2][128];
  if (!rigctld_cmd(b, "t\n", 1, lines, NULL)) return false;
  if (strncmp(lines[0], "RPRT", 4) == 0) return false;
  *on = (atoi(lines[0]) != 0);
  b->ptt_state = *on;
  return true;
}

static bool rigctld_set_ptt(rig_backend_t * b, bool on)
{
  char lines[2][128];
  bool ok = rigctld_cmd(b, on ? "T 1\n" : "T 0\n", 1, lines, NULL) && strncmp(lines[0], "RPRT 0", 6) == 0;
  if (ok) b->ptt_state = on;
  return ok;
}

static void rigctld_close(rig_backend_t * b)
{
  if (b->fd >= 0) {
    if (b->ptt_state) rigctld_set_ptt(b, false);
    ssize_t ig = send(b->fd, "q\n", 2, MSG_NOSIGNAL);
    (void)ig;
    close(b->fd);
    b->fd = -1;
  }
}

static bool rigctld_open(rig_backend_t * b, char * err, size_t err_sz)
{
  char const * target = b->params.network_port[0] ? b->params.network_port : b->params.serial_port;
  char host[128] = "127.0.0.1";
  char port[32] = "4532";
  if (target && *target) {
    char const * colon = strrchr(target, ':');
    if (colon) {
      size_t hlen = (size_t)(colon - target);
      if (hlen > 0 && hlen < sizeof(host)) { memcpy(host, target, hlen); host[hlen] = '\0'; }
      if (colon[1]) snprintf(port, sizeof(port), "%s", colon + 1);
    } else {
      snprintf(host, sizeof(host), "%s", target);
    }
  }

  struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };
  struct addrinfo * res = NULL;
  int gai = getaddrinfo(host, port, &hints, &res);
  if (gai != 0 || !res) {
    snprintf(err, err_sz, "rigctld resolve failed (%s:%s): %s", host, port, gai_strerror(gai));
    return false;
  }

  int fd = -1;
  for (struct addrinfo * ai = res; ai; ai = ai->ai_next) {
    fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
    if (fd < 0) continue;
    int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (rc == 0) break;
    if (errno == EINPROGRESS) {
      struct pollfd pfd = { .fd = fd, .events = POLLOUT };
      if (poll(&pfd, 1, 3000) > 0) {
        int soerr = 0;
        socklen_t slen = sizeof(soerr);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) break;
      }
    }
    close(fd);
    fd = -1;
  }
  freeaddrinfo(res);

  if (fd < 0) {
    snprintf(err, err_sz, "Failed to connect to rigctld at %s:%s", host, port);
    return false;
  }
  b->fd = fd;
  b->rx_len = 0;
  freq_hz_t f = 0;
  if (!rigctld_get_freq(b, &f)) {
    snprintf(err, err_sz, "rigctld at %s:%s did not respond to 'f'", host, port);
    rigctld_close(b);
    return false;
  }
  return true;
}

static rig_backend_ops_t const kRigctldOps = {
  rigctld_open, rigctld_close, rigctld_get_freq, rigctld_set_freq,
  rigctld_get_mode, rigctld_set_mode, rigctld_get_ptt, rigctld_set_ptt
};

static void select_backend(rig_backend_t * b, rig_params_t const * p)
{
  memset(b, 0, sizeof(*b));
  b->params = *p;
  b->fd = -1;
  b->ptt_fd = -1;
  b->dummy_mode = RIG_MODE_USB;

  char lower[128];
  size_t i = 0;
  for (; p->rig_name[i] && i + 1 < sizeof(lower); ++i) {
    lower[i] = (char)tolower((unsigned char)p->rig_name[i]);
  }
  lower[i] = '\0';
  char * trim = str_trim_inplace(lower);

  if (!*trim || strcmp(trim, "none") == 0 || strcmp(trim, "dummy") == 0) {
    b->ops = &kDummyOps;
  } else if (strstr(trim, "rigctld") || strstr(trim, "net rigctl") || strstr(trim, "hamlib net") ||
             (!p->serial_port[0] && p->network_port[0]) || strchr(p->serial_port, ':')) {
    b->ops = &kRigctldOps;
  } else {
    b->ops = &kKenwoodOps;
  }
}

/* --- Controller lifecycle & worker thread --- */
static void emit_update(rig_controller_t * rc, rig_state_t const * st)
{
  rig_state_t reported = *st;
  if (rc->config && reported.frequency > 0) {
    reported.frequency = engine_config_remove_cal(rc->config, reported.frequency);
  }
  pthread_mutex_lock(&rc->state_mu);
  rc->cached_state = *st;
  pthread_mutex_unlock(&rc->state_mu);

  pthread_mutex_lock(&rc->cb_mu);
  rig_update_cb cb = rc->on_update;
  void * ctx = rc->update_ctx;
  pthread_mutex_unlock(&rc->cb_mu);
  if (cb) cb(ctx, &reported);
}

static void emit_failure(rig_controller_t * rc, char const * reason)
{
  pthread_mutex_lock(&rc->state_mu);
  rc->cached_state.online = false;
  rc->rig_active = false;
  pthread_mutex_unlock(&rc->state_mu);

  pthread_mutex_lock(&rc->cb_mu);
  rig_failure_cb cb = rc->on_failure;
  void * ctx = rc->failure_ctx;
  pthread_mutex_unlock(&rc->cb_mu);
  if (cb) cb(ctx, reason);
}

static bool poll_rig(rig_backend_t * b, rig_state_t * out)
{
  freq_hz_t f = 0;
  if (!b->ops->get_freq(b, &f)) return false;
  out->frequency = f;
  rig_mode_t m = out->mode;
  if (b->ops->get_mode(b, &m)) out->mode = m;
  bool ptt = out->ptt;
  if (b->ops->get_ptt(b, &ptt)) out->ptt = ptt;
  return true;
}

static void * worker_main(void * arg)
{
  rig_controller_t * rc = (rig_controller_t *)arg;
  pthread_mutex_lock(&rc->state_mu);
  rig_params_t params = rc->active_params;
  data_mode_t dmode = rc->active_data_mode;
  pthread_mutex_unlock(&rc->state_mu);

  rig_backend_t backend;
  select_backend(&backend, &params);
  char err[256] = "";
  if (!backend.ops->open(&backend, err, sizeof(err))) {
    emit_failure(rc, err[0] ? err : "Failed to open rig backend");
    return NULL;
  }

  rig_state_t st;
  memset(&st, 0, sizeof(st));
  st.online = true;
  if (poll_rig(&backend, &st)) {
    emit_update(rc, &st);
  }

  int poll_sec = (params.poll_interval > 0) ? params.poll_interval : 1;
  struct timespec next_poll;
  clock_gettime(CLOCK_MONOTONIC, &next_poll);
  next_poll.tv_sec += poll_sec;
  int poll_errors = 0;

  while (!atomic_load(&rc->stop_flag)) {
    rig_cmd_t batch[RIG_CMD_QUEUE_CAP];
    size_t nbatch = 0;

    pthread_mutex_lock(&rc->cmd_mu);
    if (rc->cmd_count == 0 && !atomic_load(&rc->stop_flag)) {
      pthread_cond_timedwait(&rc->cmd_cv, &rc->cmd_mu, &next_poll);
    }
    while (rc->cmd_count > 0 && nbatch < RIG_CMD_QUEUE_CAP) {
      batch[nbatch++] = rc->cmd_ring[rc->cmd_head];
      rc->cmd_head = (rc->cmd_head + 1) % RIG_CMD_QUEUE_CAP;
      --rc->cmd_count;
    }
    pthread_mutex_unlock(&rc->cmd_mu);

    if (atomic_load(&rc->stop_flag)) break;

    bool touched = false;
    for (size_t i = 0; i < nbatch; ++i) {
      if (batch[i].kind == RIG_CMD_SET_FREQ && batch[i].freq > 0) {
        if (backend.ops->set_freq(&backend, batch[i].freq)) {
          st.frequency = batch[i].freq;
          touched = true;
          if (dmode == DATA_MODE_USB) backend.ops->set_mode(&backend, RIG_MODE_USB);
          else if (dmode == DATA_MODE_DATA) backend.ops->set_mode(&backend, RIG_MODE_DIG_U);
        }
      } else if (batch[i].kind == RIG_CMD_SET_MODE && batch[i].mode != RIG_MODE_UNK) {
        if (backend.ops->set_mode(&backend, batch[i].mode)) {
          st.mode = batch[i].mode;
          touched = true;
        }
      } else if (batch[i].kind == RIG_CMD_SET_PTT) {
        if (backend.ops->set_ptt(&backend, batch[i].ptt)) {
          st.ptt = batch[i].ptt;
          touched = true;
        }
      }
    }
    if (touched) emit_update(rc, &st);

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec > next_poll.tv_sec ||
        (now.tv_sec == next_poll.tv_sec && now.tv_nsec >= next_poll.tv_nsec)) {
      next_poll = now;
      next_poll.tv_sec += poll_sec;
      rig_state_t polled = st;
      if (poll_rig(&backend, &polled)) {
        poll_errors = 0;
        if (memcmp(&polled, &st, sizeof(st)) != 0) {
          st = polled;
          emit_update(rc, &st);
        }
      } else if (++poll_errors >= 5) {
        backend.ops->close(&backend);
        emit_failure(rc, "Lost CAT communication with rig after 5 consecutive poll failures");
        return NULL;
      }
    }
  }

  backend.ops->close(&backend);
  return NULL;
}

void rig_ctrl_init(rig_controller_t * rc, engine_config_t const * cfg)
{
  memset(rc, 0, sizeof(*rc));
  rc->config = cfg;
  pthread_mutex_init(&rc->state_mu, NULL);
  pthread_mutex_init(&rc->cb_mu, NULL);
  pthread_mutex_init(&rc->cmd_mu, NULL);
  pthread_condattr_t attr;
  pthread_condattr_init(&attr);
  pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
  pthread_cond_init(&rc->cmd_cv, &attr);
  pthread_condattr_destroy(&attr);
  atomic_init(&rc->stop_flag, false);
}

void rig_ctrl_destroy(rig_controller_t * rc)
{
  rig_ctrl_close(rc);
  pthread_cond_destroy(&rc->cmd_cv);
  pthread_mutex_destroy(&rc->cmd_mu);
  pthread_mutex_destroy(&rc->cb_mu);
  pthread_mutex_destroy(&rc->state_mu);
}

void rig_ctrl_set_callbacks(rig_controller_t * rc,
                            rig_update_cb on_update, void * update_ctx,
                            rig_failure_cb on_failure, void * failure_ctx)
{
  pthread_mutex_lock(&rc->cb_mu);
  rc->on_update = on_update;
  rc->update_ctx = update_ctx;
  rc->on_failure = on_failure;
  rc->failure_ctx = failure_ctx;
  pthread_mutex_unlock(&rc->cb_mu);
}

bool rig_ctrl_open(rig_controller_t * rc, bool force)
{
  if (!rc->config) return false;
  pthread_mutex_lock(&rc->state_mu);
  bool same = rc->rig_active &&
              memcmp(&rc->active_params, &rc->config->rig_params, sizeof(rig_params_t)) == 0;
  pthread_mutex_unlock(&rc->state_mu);
  if (!force && same) return true;

  rig_ctrl_close(rc);

  pthread_mutex_lock(&rc->state_mu);
  rc->active_params = rc->config->rig_params;
  rc->active_data_mode = rc->config->data_mode;
  memset(&rc->cached_state, 0, sizeof(rc->cached_state));
  rc->rig_active = true;
  pthread_mutex_unlock(&rc->state_mu);

  atomic_store(&rc->stop_flag, false);
  if (pthread_create(&rc->worker, NULL, worker_main, rc) != 0) {
    pthread_mutex_lock(&rc->state_mu);
    rc->rig_active = false;
    pthread_mutex_unlock(&rc->state_mu);
    return false;
  }
  rc->thread_started = true;
  return true;
}

void rig_ctrl_close(rig_controller_t * rc)
{
  atomic_store(&rc->stop_flag, true);
  pthread_mutex_lock(&rc->cmd_mu);
  pthread_cond_broadcast(&rc->cmd_cv);
  pthread_mutex_unlock(&rc->cmd_mu);

  if (rc->thread_started) {
    pthread_join(rc->worker, NULL);
    rc->thread_started = false;
  }

  pthread_mutex_lock(&rc->cmd_mu);
  rc->cmd_head = 0;
  rc->cmd_count = 0;
  pthread_mutex_unlock(&rc->cmd_mu);

  pthread_mutex_lock(&rc->state_mu);
  rc->rig_active = false;
  rc->cached_state.online = false;
  rc->cached_state.ptt = false;
  pthread_mutex_unlock(&rc->state_mu);
}

bool rig_ctrl_is_online(rig_controller_t * rc)
{
  pthread_mutex_lock(&rc->state_mu);
  bool ok = rc->rig_active && rc->cached_state.online;
  pthread_mutex_unlock(&rc->state_mu);
  return ok;
}

rig_state_t rig_ctrl_cached_state(rig_controller_t * rc)
{
  pthread_mutex_lock(&rc->state_mu);
  rig_state_t st = rc->cached_state;
  pthread_mutex_unlock(&rc->state_mu);
  return st;
}

static void push_cmd(rig_controller_t * rc, rig_cmd_t cmd)
{
  pthread_mutex_lock(&rc->cmd_mu);
  if (rc->cmd_count < RIG_CMD_QUEUE_CAP) {
    size_t tail = (rc->cmd_head + rc->cmd_count) % RIG_CMD_QUEUE_CAP;
    rc->cmd_ring[tail] = cmd;
    ++rc->cmd_count;
  }
  pthread_cond_signal(&rc->cmd_cv);
  pthread_mutex_unlock(&rc->cmd_mu);
}

void rig_ctrl_set_freq(rig_controller_t * rc, freq_hz_t hz)
{
  freq_hz_t cal = rc->config ? engine_config_apply_cal(rc->config, hz) : hz;
  rig_cmd_t c = { .kind = RIG_CMD_SET_FREQ, .freq = cal };
  push_cmd(rc, c);
}

void rig_ctrl_set_mode(rig_controller_t * rc, rig_mode_t mode)
{
  rig_cmd_t c = { .kind = RIG_CMD_SET_MODE, .mode = mode };
  push_cmd(rc, c);
}

void rig_ctrl_set_ptt(rig_controller_t * rc, bool on)
{
  rig_cmd_t c = { .kind = RIG_CMD_SET_PTT, .ptt = on };
  push_cmd(rc, c);
}
