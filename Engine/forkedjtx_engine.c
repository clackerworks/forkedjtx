#include "Engine/forkedjtx_engine.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fftw3.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern dec_data_t dec_data;

static int64_t now_utc_ms(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static struct tm utc_tm_from_ms(int64_t ms)
{
  time_t secs = (time_t)(ms / 1000LL);
  struct tm out;
  gmtime_r(&secs, &out);
  return out;
}

static void mkdir_p(char const * dir)
{
  if (!dir || !*dir) return;
  char tmp[512];
  snprintf(tmp, sizeof(tmp), "%s", dir);
  size_t len = strlen(tmp);
  if (len > 1 && tmp[len - 1] == '/') tmp[len - 1] = '\0';
  for (char * p = tmp + 1; *p; ++p) {
    if (*p == '/') {
      *p = '\0';
      mkdir(tmp, 0755);
      *p = '/';
    }
  }
  mkdir(tmp, 0755);
}

static void rm_rf_dir(char const * dir)
{
  if (!dir || !*dir) return;
  DIR * d = opendir(dir);
  if (!d) return;
  struct dirent * ent;
  char path[512];
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
    unlink(path);
  }
  closedir(d);
  rmdir(dir);
}

static void executable_dir(char * out, size_t out_sz)
{
  char buf[512];
  ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) { snprintf(out, out_sz, "."); return; }
  buf[n] = '\0';
  char * slash = strrchr(buf, '/');
  if (slash) *slash = '\0';
  snprintf(out, out_sz, "%s", buf);
}

static bool is_exec_file(char const * path)
{
  if (!path || !*path) return false;
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

static void clean_tsv_str(char const * src, char * dst, size_t dst_sz)
{
  size_t i = 0;
  for (; src && src[i] && i + 1 < dst_sz; ++i) {
    char c = src[i];
    dst[i] = (c == '\t' || c == '\r' || c == '\n') ? ' ' : c;
  }
  dst[i] = '\0';
}

void decoded_msg_to_tsv(decoded_msg_t const * m, char * out, size_t out_sz)
{
  char msg_c[128], raw_c[192], call_c[32], grid_c[16];
  clean_tsv_str(m->message, msg_c, sizeof(msg_c));
  clean_tsv_str(m->raw, raw_c, sizeof(raw_c));
  if (strcmp(m->mode, "WSPR") == 0) {
    clean_tsv_str(m->callsign, call_c, sizeof(call_c));
    clean_tsv_str(m->grid, grid_c, sizeof(grid_c));
    snprintf(out, out_sz,
             "%s\t%s\t%d\t%.1f\t%d\t%llu\t%d\t%s\t%s\t%.6f\t%d\t%s\t%s\t%d",
             m->mode, m->utc, m->snr, m->dt, m->freq_hz,
             (unsigned long long)m->dial_freq_hz, m->is_cq ? 1 : 0,
             msg_c, raw_c, m->rf_freq_mhz, m->drift, call_c, grid_c, m->power_dbm);
  } else {
    snprintf(out, out_sz, "%s\t%s\t%d\t%.1f\t%d\t%llu\t%d\t%s\t%s",
             m->mode, m->utc, m->snr, m->dt, m->freq_hz,
             (unsigned long long)m->dial_freq_hz, m->is_cq ? 1 : 0,
             msg_c, raw_c);
  }
}

/* --- Callback helpers --- */
#define EMIT_CB(e, field, ...) do { \
  pthread_mutex_lock(&(e)->cb_mu); \
  engine_callbacks_t _cbs = (e)->cbs; \
  pthread_mutex_unlock(&(e)->cb_mu); \
  if (_cbs.field) _cbs.field(_cbs.ctx, __VA_ARGS__); \
} while (0)

static void emit_status(forkedjtx_engine_t * e, char const * msg)                { EMIT_CB(e, on_status, msg); }
static void emit_error(forkedjtx_engine_t * e, char const * err)                 { EMIT_CB(e, on_error, err); }
static void emit_qso_state(forkedjtx_engine_t * e, ft8_qso_t const * snap)       { EMIT_CB(e, on_qso_state, snap); }
static void emit_wspr_tx_state(forkedjtx_engine_t * e, wspr_tx_state_t const *w) { EMIT_CB(e, on_wspr_tx_state, w); }
static void emit_tx_state(forkedjtx_engine_t * e, bool tx)                       { EMIT_CB(e, on_tx_state, tx); }

static void emit_qso_logged(forkedjtx_engine_t * e, ft8_qso_log_t const * entry)
{
  mkdir_p(e->data_dir);
  ft8_adif_append(e->data_dir, entry);
  char msg[192];
  snprintf(msg, sizeof(msg), "Logged %s QSO: %s (%s) sent=%s rcvd=%s",
           entry->mode[0] ? entry->mode : "FT8", entry->dx_call, entry->dx_grid[0] ? entry->dx_grid : "-",
           entry->rpt_sent, entry->rpt_rcvd);
  emit_status(e, msg);
  EMIT_CB(e, on_qso_logged, entry);
}

/* --- Child subprocess helper (fork/execvp/pipe + reader thread) --- */
static void drain_buf_lines(char * buf, size_t * len, child_line_cb cb, void * ctx)
{
  char * nl;
  while ((nl = (char *)memchr(buf, '\n', *len)) != NULL) {
    size_t l = (size_t)(nl - buf);
    char line[512];
    size_t cp = (l < sizeof(line) - 1) ? l : (sizeof(line) - 1);
    memcpy(line, buf, cp);
    while (cp > 0 && line[cp - 1] == '\r') --cp;
    line[cp] = '\0';
    size_t rem = *len - (l + 1);
    memmove(buf, nl + 1, rem);
    *len = rem;
    if (cb) cb(ctx, line);
  }
}

static void * child_reader_main(void * arg)
{
  child_proc_t * p = (child_proc_t *)arg;
  int ofd = p->stdout_fd;
  int efd = p->stderr_fd;
  pid_t pid = (pid_t)atomic_load(&p->pid);

  char obuf[4096], ebuf[2048];
  size_t olen = 0, elen = 0;

  while (ofd >= 0 || efd >= 0) {
    struct pollfd pfds[2];
    nfds_t nfds = 0;
    int oidx = -1, eidx = -1;
    if (ofd >= 0) { oidx = (int)nfds; pfds[nfds++] = (struct pollfd){ .fd = ofd, .events = POLLIN }; }
    if (efd >= 0) { eidx = (int)nfds; pfds[nfds++] = (struct pollfd){ .fd = efd, .events = POLLIN }; }

    int r = poll(pfds, nfds, 200);
    if (r < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (r == 0) continue;

    if (oidx >= 0 && (pfds[oidx].revents & (POLLIN | POLLHUP | POLLERR))) {
      if (olen >= sizeof(obuf) - 1) olen = 0;
      ssize_t n = read(ofd, obuf + olen, sizeof(obuf) - 1 - olen);
      if (n > 0) {
        olen += (size_t)n;
        drain_buf_lines(obuf, &olen, p->on_stdout, p->cb_ctx);
      } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
        close(ofd);
        ofd = -1;
      }
    }
    if (eidx >= 0 && (pfds[eidx].revents & (POLLIN | POLLHUP | POLLERR))) {
      if (elen >= sizeof(ebuf) - 1) elen = 0;
      ssize_t n = read(efd, ebuf + elen, sizeof(ebuf) - 1 - elen);
      if (n > 0) {
        elen += (size_t)n;
        drain_buf_lines(ebuf, &elen, p->on_stderr, p->cb_ctx);
      } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
        close(efd);
        efd = -1;
      }
    }
  }

  if (olen > 0 && p->on_stdout) { obuf[olen] = '\0'; p->on_stdout(p->cb_ctx, obuf); }
  if (elen > 0 && p->on_stderr) { ebuf[elen] = '\0'; p->on_stderr(p->cb_ctx, ebuf); }
  if (ofd >= 0) close(ofd);
  if (efd >= 0) close(efd);
  p->stdout_fd = -1;
  p->stderr_fd = -1;

  int status = 0;
  waitpid(pid, &status, 0);
  atomic_store(&p->pid, -1);
  int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  if (p->on_exit) p->on_exit(p->cb_ctx, code);
  return NULL;
}

static void stop_child(child_proc_t * p, int grace_ms)
{
  int pid = atomic_load(&p->pid);
  if (pid > 0) {
    int waited = 0;
    while (waited < grace_ms && atomic_load(&p->pid) > 0) {
      usleep(20000);
      waited += 20;
    }
    pid = atomic_load(&p->pid);
    if (pid > 0) {
      kill((pid_t)pid, SIGTERM);
      int tw = 0;
      while (tw < 1000 && atomic_load(&p->pid) > 0) {
        usleep(20000);
        tw += 20;
      }
      pid = atomic_load(&p->pid);
      if (pid > 0) kill((pid_t)pid, SIGKILL);
    }
  }
  if (p->thread_started) {
    pthread_join(p->reader, NULL);
    p->thread_started = false;
  }
}

static bool spawn_child(child_proc_t * p, char const * exe, char * const argv[],
                        bool set_omp_stack,
                        child_line_cb on_out, child_line_cb on_err,
                        child_exit_cb on_exit, void * ctx)
{
  stop_child(p, 500);
  int outp[2] = {-1, -1}, errp[2] = {-1, -1};
  if (pipe(outp) != 0) return false;
  if (pipe(errp) != 0) { close(outp[0]); close(outp[1]); return false; }

  pid_t pid = fork();
  if (pid < 0) {
    close(outp[0]); close(outp[1]);
    close(errp[0]); close(errp[1]);
    return false;
  }
  if (pid == 0) {
    dup2(outp[1], STDOUT_FILENO);
    dup2(errp[1], STDERR_FILENO);
    close(outp[0]); close(outp[1]);
    close(errp[0]); close(errp[1]);
    if (set_omp_stack) setenv("OMP_STACKSIZE", "4M", 1);
    execvp(exe, argv);
    _exit(127);
  }

  close(outp[1]);
  close(errp[1]);
  fcntl(outp[0], F_SETFL, O_NONBLOCK);
  fcntl(errp[0], F_SETFL, O_NONBLOCK);
  fcntl(outp[0], F_SETFD, FD_CLOEXEC);
  fcntl(errp[0], F_SETFD, FD_CLOEXEC);

  atomic_store(&p->pid, (int)pid);
  p->stdout_fd = outp[0];
  p->stderr_fd = errp[0];
  p->on_stdout = on_out;
  p->on_stderr = on_err;
  p->on_exit = on_exit;
  p->cb_ctx = ctx;

  if (pthread_create(&p->reader, NULL, child_reader_main, p) != 0) {
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    close(outp[0]); close(errp[0]);
    atomic_store(&p->pid, -1);
    return false;
  }
  p->thread_started = true;
  return true;
}

/* --- Spectrum FFT --- */
static void init_spectrum_fft(forkedjtx_engine_t * e)
{
  e->fft_in = fftwf_alloc_real(ENGINE_SPECTRUM_FFT_SIZE);
  e->fft_out = (float (*)[2])fftwf_alloc_complex(ENGINE_SPECTRUM_FFT_SIZE / 2 + 1);
  e->fft_plan = fftwf_plan_dft_r2c_1d(ENGINE_SPECTRUM_FFT_SIZE, e->fft_in,
                                      (fftwf_complex *)e->fft_out, FFTW_ESTIMATE);
  double const two_pi = 6.28318530717958647692;
  for (int i = 0; i < ENGINE_SPECTRUM_FFT_SIZE; ++i) {
    e->hann_win[i] = (float)(0.5 * (1.0 - cos(two_pi * i / (ENGINE_SPECTRUM_FFT_SIZE - 1))));
  }
}

static void destroy_spectrum_fft(forkedjtx_engine_t * e)
{
  if (e->fft_plan) { fftwf_destroy_plan(e->fft_plan); e->fft_plan = NULL; }
  if (e->fft_in)   { fftwf_free(e->fft_in); e->fft_in = NULL; }
  if (e->fft_out)  { fftwf_free(e->fft_out); e->fft_out = NULL; }
}

static void compute_spectrum(forkedjtx_engine_t * e, int kin)
{
  if (!e->fft_plan || kin < ENGINE_SPECTRUM_FFT_SIZE) return;
  int start = kin - ENGINE_SPECTRUM_FFT_SIZE;
  for (int i = 0; i < ENGINE_SPECTRUM_FFT_SIZE; ++i) {
    e->fft_in[i] = (float)dec_data.d2[start + i] * e->hann_win[i];
  }
  fftwf_execute(e->fft_plan);

  float const kMinDb = 0.0f, kMaxDb = 100.0f;
  float const kNorm = 2.0f / (float)ENGINE_SPECTRUM_FFT_SIZE;
  float const kDfHz = 12000.0f / (float)ENGINE_SPECTRUM_FFT_SIZE;

  uint8_t bins[ENGINE_SPECTRUM_BINS];
  for (int b = 0; b < ENGINE_SPECTRUM_BINS; ++b) {
    float re = e->fft_out[b][0] * kNorm;
    float im = e->fft_out[b][1] * kNorm;
    float pwr = re * re + im * im;
    float db = (pwr > 1.0e-6f) ? (10.0f * log10f(pwr)) : 0.0f;
    float norm = (db - kMinDb) / (kMaxDb - kMinDb);
    int v = (int)lrintf(norm * 255.0f);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    bins[b] = (uint8_t)v;
  }

  pthread_mutex_lock(&e->cb_mu);
  engine_callbacks_t cbs = e->cbs;
  pthread_mutex_unlock(&e->cb_mu);
  if (cbs.on_spectrum) cbs.on_spectrum(cbs.ctx, bins, ENGINE_SPECTRUM_BINS, kDfHz, kMinDb, kMaxDb);
}

static void compute_rx_level(forkedjtx_engine_t * e, int kin)
{
  int start = kin - e->samples_per_fft;
  if (start < 0) start = 0;
  int count = kin - start;
  if (count <= 0) return;
  double sum_sq = 0.0;
  for (int i = start; i < kin; ++i) {
    double v = (double)dec_data.d2[i];
    sum_sq += v * v;
  }
  double rms = sqrt(sum_sq / (double)count);
  double db = (rms > 1.0) ? (20.0 * log10(rms)) : 0.0;
  atomic_store(&e->last_rx_db_x10, (int)lrint(db * 10.0));

  pthread_mutex_lock(&e->cb_mu);
  engine_callbacks_t cbs = e->cbs;
  pthread_mutex_unlock(&e->cb_mu);
  if (cbs.on_rx_level) cbs.on_rx_level(cbs.ctx, db);
}

static void push_recent_decode(forkedjtx_engine_t * e, decoded_msg_t const * m)
{
  pthread_mutex_lock(&e->recent_mu);
  if (e->recent_count < ENGINE_MAX_RECENT) {
    size_t idx = (e->recent_head + e->recent_count) % ENGINE_MAX_RECENT;
    e->recent[idx] = *m;
    ++e->recent_count;
  } else {
    e->recent[e->recent_head] = *m;
    e->recent_head = (e->recent_head + 1) % ENGINE_MAX_RECENT;
  }
  pthread_mutex_unlock(&e->recent_mu);
}

/* --- jt9 IPC & decode --- */
static void to_jt9(forkedjtx_engine_t * e, int32_t n, int32_t istart, int32_t idone)
{
  if (!posix_shm_is_attached(&e->mem_jt9)) return;
  dec_data_t * dd = (dec_data_t *)e->mem_jt9.data;
  posix_shm_lock(&e->mem_jt9);
  dd->ipc[0] = n;
  if (istart >= 0) dd->ipc[1] = istart;
  if (idone >= 0)  dd->ipc[2] = idone;
  posix_shm_unlock(&e->mem_jt9);
}

static void copy_padded(char * dst, size_t dst_len, char const * src)
{
  memset(dst, ' ', dst_len);
  if (!src) return;
  size_t n = strlen(src);
  if (n > dst_len) n = dst_len;
  memcpy(dst, src, n);
}

static void populate_params(forkedjtx_engine_t * e, dec_params_t * p, int ihsym, int kin)
{
  pthread_mutex_lock(&e->state_mu);
  double trp = e->tr_period;
  char mode[16];
  snprintf(mode, sizeof(mode), "%s", e->mode_name);
  int nfa = e->nfa, nfb = e->nfb;
  pthread_mutex_unlock(&e->state_mu);

  int64_t period_ms = (int64_t)(trp * 1000.0);
  int64_t now_ms = now_utc_ms();
  int64_t seq_start_ms = (now_ms / period_ms) * period_ms;
  struct tm t = utc_tm_from_ms(seq_start_ms);
  int nutc = (t.tm_hour * 100 + t.tm_min) * 100 + t.tm_sec;

  memset(p, 0, sizeof(*p));
  p->nutc = nutc;
  p->ndiskdat = false;
  p->ntrperiod = (int)lrint(trp);
  char his_call[32] = "", his_grid[16] = "";
  int qso_prog = 0;
  pthread_mutex_lock(&e->qso_mu);
  snprintf(his_call, sizeof(his_call), "%s", e->qso.dx_call);
  snprintf(his_grid, sizeof(his_grid), "%s", e->qso.dx_grid);
  switch (e->qso.state) {
  case QSO_CALLING: qso_prog = 1; break;
  case QSO_REPORT:  qso_prog = 2; break;
  case QSO_RREPORT: qso_prog = 3; break;
  case QSO_RR73:    qso_prog = 4; break;
  case QSO_SENT73:  qso_prog = 5; break;
  default:          qso_prog = 0; break;
  }
  pthread_mutex_unlock(&e->qso_mu);

  p->nQSOProgress = qso_prog;
  p->nfqso = atomic_load(&e->rx_freq_hz);
  p->nftx = atomic_load(&e->tx_freq_hz);
  p->newdat = true;
  p->npts8 = (ihsym * e->samples_per_fft) / 8;
  p->nfa = nfa;
  p->nfSplit = 2700;
  p->nfb = nfb;
  p->ntol = 20;
  p->kin = kin;
  p->nzhsym = ihsym;
  p->nsubmode = 0;
  p->nagain = false;
  p->ndepth = atomic_load(&e->decode_depth);
  p->lft8apon = true;
  p->lapcqonly = false;
  p->ljt65apon = false;
  p->napwid = 50;
  p->nmode = (strcmp(mode, "FT4") == 0) ? 5 : 8;
  p->ntxmode = p->nmode;
  p->dttol = 3.0f;
  p->n2pass = 2;
  p->nranera = 6;
  p->b_even_seq = ((seq_start_ms / period_ms) % 2LL) == 0LL;
  p->yymmdd = -1;

  char dt_str[32];
  snprintf(dt_str, sizeof(dt_str), "%02d%02d%02d_%02d%02d%02d",
           (t.tm_year + 1900) % 100, t.tm_mon + 1, t.tm_mday,
           t.tm_hour, t.tm_min, t.tm_sec);
  copy_padded(p->datetime, sizeof(p->datetime), dt_str);
  copy_padded(p->mycall, sizeof(p->mycall), e->config ? e->config->my_callsign : "");
  copy_padded(p->mygrid, sizeof(p->mygrid), e->config ? e->config->my_grid : "");
  copy_padded(p->hiscall, sizeof(p->hiscall), his_call);
  copy_padded(p->hisgrid, sizeof(p->hisgrid), his_grid);
}

static void dispatch_decode_locked(forkedjtx_engine_t * e, dec_params_t const * p,
                                   short int const * samples, int kin)
{
  if (!posix_shm_is_attached(&e->mem_jt9)) return;
  if (p->nutc != e->active_period_utc) {
    e->active_period_utc = p->nutc;
    e->seen_count = 0;
    e->decodes_in_period = 0;
  }

  pthread_mutex_lock(&e->state_mu);
  double trp = e->tr_period;
  pthread_mutex_unlock(&e->state_mu);

  int max_samples = (int)(trp * 12000.0);
  if (max_samples > NTMAX * RX_SAMPLE_RATE) max_samples = NTMAX * RX_SAMPLE_RATE;
  int copy_n = (kin < max_samples) ? kin : max_samples;

  posix_shm_lock(&e->mem_jt9);
  dec_data_t * shm_dd = (dec_data_t *)e->mem_jt9.data;
  shm_dd->params = *p;
  if (copy_n > 0) memcpy(shm_dd->d2, samples, (size_t)copy_n * sizeof(short int));
  if (copy_n < max_samples) memset(&shm_dd->d2[copy_n], 0, (size_t)(max_samples - copy_n) * sizeof(short int));
  posix_shm_unlock(&e->mem_jt9);

  e->decoder_busy = true;
  to_jt9(e, p->nzhsym, 1, -1);
}

static void trigger_decode(forkedjtx_engine_t * e, int ihsym, int kin, bool queue_if_busy)
{
  if (!posix_shm_is_attached(&e->mem_jt9)) return;

  dec_params_t params;
  populate_params(e, &params, ihsym, kin);
  double rx_db = (double)atomic_load(&e->last_rx_db_x10) / 10.0;

  char status_buf[192] = "";
  pthread_mutex_lock(&e->decode_mu);
  if (e->decoder_busy) {
    if (queue_if_busy) {
      int copy_n = (kin < NTMAX * RX_SAMPLE_RATE) ? kin : (NTMAX * RX_SAMPLE_RATE);
      if ((size_t)copy_n > e->pending_d2_cap) {
        short int * nb = (short int *)realloc(e->pending_d2, (size_t)copy_n * sizeof(short int));
        if (nb) { e->pending_d2 = nb; e->pending_d2_cap = (size_t)copy_n; }
      }
      if (e->pending_d2 && (size_t)copy_n <= e->pending_d2_cap) {
        e->pending_params = params;
        e->pending_kin = copy_n;
        e->pending_rx_db = rx_db;
        memcpy(e->pending_d2, dec_data.d2, (size_t)copy_n * sizeof(short int));
        e->has_pending_decode = true;
      }
    }
    pthread_mutex_unlock(&e->decode_mu);
    return;
  }

  dispatch_decode_locked(e, &params, dec_data.d2, kin);
  pthread_mutex_lock(&e->state_mu);
  double trp = e->tr_period;
  char mode[16];
  snprintf(mode, sizeof(mode), "%s", e->mode_name);
  pthread_mutex_unlock(&e->state_mu);
  int shown_kin = (kin < (int)(trp * 12000.0)) ? kin : (int)(trp * 12000.0);
  snprintf(status_buf, sizeof(status_buf),
           "Decode pass: %s utc=%06d ihsym=%d kin=%d depth=%d rx=%.1f dB",
           mode, params.nutc, params.nzhsym, shown_kin, params.ndepth, rx_db);
  pthread_mutex_unlock(&e->decode_mu);

  if (status_buf[0]) emit_status(e, status_buf);
}

static bool parse_jt9_line(char const * line, decoded_msg_t * msg)
{
  char utc[16], mode_ch[8];
  int snr = 0, freq = 0, consumed = 0;
  double dt = 0.0;
  if (sscanf(line, "%15s %d %lf %d %7s %n", utc, &snr, &dt, &freq, mode_ch, &consumed) < 5) {
    return false;
  }
  char rest[128];
  snprintf(rest, sizeof(rest), "%s", line + consumed);
  char * tr = str_trim_inplace(rest);

  memset(msg, 0, sizeof(*msg));
  snprintf(msg->raw, sizeof(msg->raw), "%s", line);
  snprintf(msg->utc, sizeof(msg->utc), "%s", utc);
  msg->snr = snr;
  msg->dt = round(dt * 10.0) / 10.0;
  msg->freq_hz = freq;
  snprintf(msg->message, sizeof(msg->message), "%s", tr);
  msg->is_cq = (strncmp(tr, "CQ ", 3) == 0 || strncmp(tr, "CQDX ", 5) == 0 ||
                strncmp(tr, "DE ", 3) == 0 || strncmp(tr, "QRZ ", 4) == 0);
  msg->power_dbm = -1;
  return true;
}

static void on_jt9_stdout(void * ctx, char const * line)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  if (strstr(line, "<DecodeFinished>")) {
    to_jt9(e, atomic_load(&e->last_ihsym), -1, 1);
    int total = 0;
    char pend_status[192] = "";
    pthread_mutex_lock(&e->decode_mu);
    e->decoder_busy = false;
    total = e->decodes_in_period;
    if (e->has_pending_decode && atomic_load(&e->running) && e->pending_d2) {
      e->has_pending_decode = false;
      dispatch_decode_locked(e, &e->pending_params, e->pending_d2, e->pending_kin);
      pthread_mutex_lock(&e->state_mu);
      char mode[16];
      snprintf(mode, sizeof(mode), "%s", e->mode_name);
      pthread_mutex_unlock(&e->state_mu);
      snprintf(pend_status, sizeof(pend_status),
               "Decode pass: %s utc=%06d ihsym=%d kin=%d depth=%d rx=%.1f dB",
               mode, e->pending_params.nutc, e->pending_params.nzhsym,
               e->pending_kin, e->pending_params.ndepth, e->pending_rx_db);
    }
    pthread_mutex_unlock(&e->decode_mu);

    pthread_mutex_lock(&e->cb_mu);
    engine_callbacks_t cbs = e->cbs;
    pthread_mutex_unlock(&e->cb_mu);
    if (cbs.on_decode_finished) cbs.on_decode_finished(cbs.ctx, total);
    if (pend_status[0]) emit_status(e, pend_status);
    return;
  }

  char copy[192];
  snprintf(copy, sizeof(copy), "%s", line);
  if (!*str_trim_inplace(copy)) return;

  bool dup = false;
  pthread_mutex_lock(&e->decode_mu);
  for (size_t i = 0; i < e->seen_count; ++i) {
    if (strcmp(e->seen_lines[i], line) == 0) { dup = true; break; }
  }
  if (!dup) {
    if (e->seen_count < ENGINE_MAX_SEEN) {
      snprintf(e->seen_lines[e->seen_count++], sizeof(e->seen_lines[0]), "%s", line);
    }
    ++e->decodes_in_period;
  }
  pthread_mutex_unlock(&e->decode_mu);
  if (dup) return;

  decoded_msg_t msg;
  if (!parse_jt9_line(line, &msg)) return;
  pthread_mutex_lock(&e->state_mu);
  snprintf(msg.mode, sizeof(msg.mode), "%s", e->mode_name);
  msg.dial_freq_hz = e->dial_freq_hz;
  pthread_mutex_unlock(&e->state_mu);

  push_recent_decode(e, &msg);

  pthread_mutex_lock(&e->cb_mu);
  engine_callbacks_t cbs = e->cbs;
  pthread_mutex_unlock(&e->cb_mu);
  if (cbs.on_decode) cbs.on_decode(cbs.ctx, &msg);

  if (strcmp(msg.mode, "FT8") == 0 || strcmp(msg.mode, "FT4") == 0) {
    bool should_log = false;
    ft8_qso_log_t log_entry;
    ft8_qso_t snap;
    pthread_mutex_lock(&e->qso_mu);
    ft8_qso_state_t prev_st = e->qso.state;
    bool changed = ft8_qso_on_decode(&e->qso, msg.message, msg.snr, msg.dial_freq_hz,
                                     &should_log, &log_entry);
    snap = e->qso;
    pthread_mutex_unlock(&e->qso_mu);
    if (changed && prev_st == QSO_CALLING_CQ && msg.freq_hz >= 200 && msg.freq_hz <= 3000) {
      atomic_store(&e->rx_freq_hz, msg.freq_hz);
    }
    if (should_log) {
      snprintf(log_entry.mode, sizeof(log_entry.mode), "%s", msg.mode);
      emit_qso_logged(e, &log_entry);
    }
    if (changed) emit_qso_state(e, &snap);
  }
}

static void on_jt9_stderr(void * ctx, char const * line)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  char buf[256];
  snprintf(buf, sizeof(buf), "%s", line);
  char * t = str_trim_inplace(buf);
  if (*t) {
    char msg[280];
    snprintf(msg, sizeof(msg), "jt9 stderr: %.255s", t);
    emit_status(e, msg);
  }
}

static void on_jt9_exit(void * ctx, int code)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  pthread_mutex_lock(&e->decode_mu);
  e->decoder_busy = false;
  pthread_mutex_unlock(&e->decode_mu);
  if (atomic_load(&e->running)) {
    char msg[128];
    snprintf(msg, sizeof(msg), "jt9 exited unexpectedly (code=%d)", code);
    emit_error(e, msg);
  }
}

/* --- WSPR WAV & wsprd --- */
static void write_le16(uint8_t * p, uint16_t v) { p[0] = (uint8_t)(v & 0xffu); p[1] = (uint8_t)((v >> 8) & 0xffu); }
static void write_le32(uint8_t * p, uint32_t v)
{
  p[0] = (uint8_t)(v & 0xffu); p[1] = (uint8_t)((v >> 8) & 0xffu);
  p[2] = (uint8_t)((v >> 16) & 0xffu); p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static bool write_wav_12k(char const * path, short int const * samples, int count)
{
  FILE * f = fopen(path, "wb");
  if (!f) return false;
  uint32_t data_bytes = (uint32_t)count * 2u;
  uint8_t hdr[44] = {0};
  memcpy(hdr + 0, "RIFF", 4);
  write_le32(hdr + 4, 36u + data_bytes);
  memcpy(hdr + 8, "WAVE", 4);
  memcpy(hdr + 12, "fmt ", 4);
  write_le32(hdr + 16, 16u);
  write_le16(hdr + 20, 1u);
  write_le16(hdr + 22, 1u);
  write_le32(hdr + 24, 12000u);
  write_le32(hdr + 28, 24000u);
  write_le16(hdr + 32, 2u);
  write_le16(hdr + 34, 16u);
  memcpy(hdr + 36, "data", 4);
  write_le32(hdr + 40, data_bytes);
  bool ok = fwrite(hdr, 1, 44, f) == 44 &&
            fwrite(samples, 2, (size_t)count, f) == (size_t)count;
  fclose(f);
  return ok;
}

static void on_wsprd_stdout(void * ctx, char const * raw_line)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  char line[256];
  snprintf(line, sizeof(line), "%s", raw_line);
  char * t = str_trim_inplace(line);
  if (!*t) return;

  if (strstr(t, "<DecodeFinished>")) {
    pthread_mutex_lock(&e->wspr_mu);
    int cnt = e->wspr_decodes_in_cycle;
    pthread_mutex_unlock(&e->wspr_mu);
    char sbuf[96];
    snprintf(sbuf, sizeof(sbuf), "WSPR decode finished (%d spots)", cnt);
    emit_status(e, sbuf);
    pthread_mutex_lock(&e->cb_mu);
    engine_callbacks_t cbs = e->cbs;
    pthread_mutex_unlock(&e->cb_mu);
    if (cbs.on_decode_finished) cbs.on_decode_finished(cbs.ctx, cnt);
    return;
  }

  char tok[10][48];
  int ntok = 0;
  char * saveptr = NULL;
  char copy[256];
  snprintf(copy, sizeof(copy), "%s", t);
  for (char * w = strtok_r(copy, " \t", &saveptr); w && ntok < 10; w = strtok_r(NULL, " \t", &saveptr)) {
    snprintf(tok[ntok++], sizeof(tok[0]), "%s", w);
  }
  if (ntok < 6) return;

  char * e1 = NULL, * e2 = NULL, * e3 = NULL, * e4 = NULL;
  long snr = strtol(tok[1], &e1, 10);
  double dt = strtod(tok[2], &e2);
  double rf_mhz = strtod(tok[3], &e3);
  long drift = strtol(tok[4], &e4, 10);
  if (!e1 || *e1 || !e2 || *e2 || !e3 || *e3 || !e4 || *e4) return;

  pthread_mutex_lock(&e->wspr_mu);
  freq_hz_t dial_hz = e->wspr_decode_dial_hz;
  ++e->wspr_decodes_in_cycle;
  pthread_mutex_unlock(&e->wspr_mu);

  decoded_msg_t msg;
  memset(&msg, 0, sizeof(msg));
  snprintf(msg.mode, sizeof(msg.mode), "WSPR");
  snprintf(msg.utc, sizeof(msg.utc), "%.15s", tok[0]);
  msg.snr = (int)snr;
  msg.dt = round(dt * 10.0) / 10.0;
  msg.rf_freq_mhz = rf_mhz;
  msg.drift = (int)drift;
  msg.dial_freq_hz = dial_hz;
  msg.freq_hz = (dial_hz > 0) ? (int)lrint(rf_mhz * 1.0e6 - (double)dial_hz) : 1500;
  snprintf(msg.callsign, sizeof(msg.callsign), "%.31s", tok[5]);
  msg.power_dbm = -1;
  if (ntok >= 8) {
    snprintf(msg.grid, sizeof(msg.grid), "%.15s", tok[6]);
    msg.power_dbm = atoi(tok[7]);
  } else if (ntok == 7) {
    char * ep = NULL;
    long p = strtol(tok[6], &ep, 10);
    if (ep && !*ep) msg.power_dbm = (int)p;
    else snprintf(msg.grid, sizeof(msg.grid), "%.15s", tok[6]);
  }
  size_t off = 0;
  for (int i = 5; i < ntok && off + 2 < sizeof(msg.message); ++i) {
    off += (size_t)snprintf(msg.message + off, sizeof(msg.message) - off, "%s%s", i > 5 ? " " : "", tok[i]);
  }
  snprintf(msg.raw, sizeof(msg.raw), "%.191s", t);

  push_recent_decode(e, &msg);
  pthread_mutex_lock(&e->cb_mu);
  engine_callbacks_t cbs = e->cbs;
  pthread_mutex_unlock(&e->cb_mu);
  if (cbs.on_decode) cbs.on_decode(cbs.ctx, &msg);
}

static void on_wsprd_stderr(void * ctx, char const * line)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  char buf[256];
  snprintf(buf, sizeof(buf), "%s", line);
  char * t = str_trim_inplace(buf);
  if (*t) {
    char msg[280];
    snprintf(msg, sizeof(msg), "wsprd stderr: %.255s", t);
    emit_status(e, msg);
  }
}

static void on_wsprd_exit(void * ctx, int code)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  char wav[320] = "";
  pthread_mutex_lock(&e->wspr_mu);
  e->wspr_running = false;
  snprintf(wav, sizeof(wav), "%s", e->wspr_active_wav);
  e->wspr_active_wav[0] = '\0';
  pthread_mutex_unlock(&e->wspr_mu);
  if (wav[0]) unlink(wav);
  if (atomic_load(&e->running) && code != 0) {
    char msg[128];
    snprintf(msg, sizeof(msg), "wsprd exited abnormally (code=%d)", code);
    emit_error(e, msg);
  }
}

static bool find_binary(char const * override_path, char const * name, char * out, size_t out_sz)
{
  if (override_path && override_path[0] && is_exec_file(override_path)) {
    snprintf(out, out_sz, "%s", override_path);
    return true;
  }
  char dir[512], cand[600];
  executable_dir(dir, sizeof(dir));
  snprintf(cand, sizeof(cand), "%s/%s", dir, name);
  if (is_exec_file(cand)) { snprintf(out, out_sz, "%.*s", (int)(out_sz - 1), cand); return true; }
  snprintf(cand, sizeof(cand), "/usr/local/bin/%s", name);
  if (is_exec_file(cand)) { snprintf(out, out_sz, "%.*s", (int)(out_sz - 1), cand); return true; }
  snprintf(cand, sizeof(cand), "/usr/bin/%s", name);
  if (is_exec_file(cand)) { snprintf(out, out_sz, "%.*s", (int)(out_sz - 1), cand); return true; }
  out[0] = '\0';
  return false;
}

static void trigger_wspr_decode(forkedjtx_engine_t * e, int kin)
{
  pthread_mutex_lock(&e->wspr_mu);
  bool busy = e->wspr_running;
  pthread_mutex_unlock(&e->wspr_mu);
  if (busy) {
    emit_status(e, "WSPR decode skipped: previous wsprd still running");
    return;
  }

  char wsprd_bin[320];
  if (!find_binary(e->wsprd_path, "wsprd", wsprd_bin, sizeof(wsprd_bin))) {
    emit_error(e, "Could not locate wsprd binary (pass --wsprd <path>)");
    return;
  }

  int const kWsprSamples = 114 * 12000;
  int copy_n = (kin < kWsprSamples) ? kin : kWsprSamples;
  int64_t slot_ms = (now_utc_ms() / 120000LL) * 120000LL;
  struct tm t = utc_tm_from_ms(slot_ms);

  char wav_path[320];
  snprintf(wav_path, sizeof(wav_path), "%.255s/%02d%02d%02d_%02d%02d.wav",
           e->temp_dir, (t.tm_year + 1900) % 100, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
  if (!write_wav_12k(wav_path, dec_data.d2, copy_n)) {
    emit_error(e, "Failed to write WSPR WAV file");
    return;
  }

  mkdir_p(e->data_dir);
  pthread_mutex_lock(&e->state_mu);
  freq_hz_t dial_hz = e->dial_freq_hz;
  pthread_mutex_unlock(&e->state_mu);
  pthread_mutex_lock(&e->wspr_mu);
  e->wspr_running = true;
  snprintf(e->wspr_active_wav, sizeof(e->wspr_active_wav), "%s", wav_path);
  e->wspr_decode_dial_hz = dial_hz;
  e->wspr_decodes_in_cycle = 0;
  pthread_mutex_unlock(&e->wspr_mu);

  int depth = atomic_load(&e->decode_depth);
  char dial_str[32];
  snprintf(dial_str, sizeof(dial_str), "%.6f", (double)dial_hz / 1.0e6);

  char * argv[16];
  int ac = 0;
  argv[ac++] = wsprd_bin;
  if (depth == 1) {
    argv[ac++] = "-qB";
  } else if (depth == 2) {
    argv[ac++] = "-C"; argv[ac++] = "500"; argv[ac++] = "-o"; argv[ac++] = "4";
  } else {
    argv[ac++] = "-C"; argv[ac++] = "500"; argv[ac++] = "-o"; argv[ac++] = "4"; argv[ac++] = "-d";
  }
  argv[ac++] = "-w";
  argv[ac++] = "-a"; argv[ac++] = e->data_dir;
  argv[ac++] = "-f"; argv[ac++] = dial_str;
  argv[ac++] = wav_path;
  argv[ac] = NULL;

  char status_buf[192];
  snprintf(status_buf, sizeof(status_buf),
           "Decode pass: WSPR utc=%02d%02d dial=%s MHz depth=%d rx=%.1f dB",
           t.tm_hour, t.tm_min, dial_str, depth, (double)atomic_load(&e->last_rx_db_x10) / 10.0);
  emit_status(e, status_buf);

  if (!spawn_child(&e->proc_wsprd, wsprd_bin, argv, false,
                   on_wsprd_stdout, on_wsprd_stderr, on_wsprd_exit, e)) {
    pthread_mutex_lock(&e->wspr_mu);
    e->wspr_running = false;
    pthread_mutex_unlock(&e->wspr_mu);
    emit_error(e, "Failed to spawn wsprd");
  }
}

/* --- Detector & Audio & Rig callbacks --- */
static void on_detector_frames(void * ctx, int64_t kin64)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  int kin = (int)kin64;
  if (kin <= 0 || !atomic_load(&e->running)) return;

  compute_rx_level(e, kin);
  compute_spectrum(e, kin);

  int ihsym = kin / e->samples_per_fft;
  atomic_store(&e->last_ihsym, ihsym);

  pthread_mutex_lock(&e->state_mu);
  char mode[16];
  snprintf(mode, sizeof(mode), "%s", e->mode_name);
  pthread_mutex_unlock(&e->state_mu);

  if (strcmp(mode, "FT8") == 0) {
    to_jt9(e, ihsym, -1, -1);
    if (ihsym == 41 || ihsym == 47) trigger_decode(e, ihsym, kin, false);
    else if (ihsym == 50)           trigger_decode(e, ihsym, kin, true);
  } else if (strcmp(mode, "FT4") == 0) {
    if (ihsym == 21) trigger_decode(e, ihsym, kin, true);
  } else if (strcmp(mode, "WSPR") == 0) {
    if (kin >= 114 * 12000) {
      int64_t slot = now_utc_ms() / 120000LL;
      bool fire = false;
      pthread_mutex_lock(&e->wspr_mu);
      if (slot != e->last_wspr_slot) {
        e->last_wspr_slot = slot;
        if (slot != e->last_wspr_tx_slot) fire = true;
      }
      pthread_mutex_unlock(&e->wspr_mu);
      if (fire) trigger_wspr_decode(e, kin);
    }
  }
}

static void on_audio_samples(void * ctx, int16_t const * samples, size_t frames)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  detector_process_samples(&e->detector, samples, frames);
}

static void on_audio_err(void * ctx, char const * msg)    { emit_error((forkedjtx_engine_t *)ctx, msg); }
static void on_audio_status(void * ctx, char const * msg) { emit_status((forkedjtx_engine_t *)ctx, msg); }

static void on_rig_update(void * ctx, rig_state_t const * st)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  pthread_mutex_lock(&e->state_mu);
  e->last_rig_state = *st;
  pthread_mutex_unlock(&e->state_mu);
  if (st->online && st->frequency > 0) {
    pthread_mutex_lock(&e->state_mu);
    e->dial_freq_hz = st->frequency;
    pthread_mutex_unlock(&e->state_mu);
  }
  pthread_mutex_lock(&e->cb_mu);
  engine_callbacks_t cbs = e->cbs;
  pthread_mutex_unlock(&e->cb_mu);
  if (cbs.on_rig_state) cbs.on_rig_state(cbs.ctx, st);
}

static void on_rig_failure(void * ctx, char const * reason)
{
  char msg[300];
  snprintf(msg, sizeof(msg), "Rig failure: %s", reason);
  emit_error((forkedjtx_engine_t *)ctx, msg);
}


/* --- Timed 15 s FT8 TX Scheduler --- */
static size_t ft8_pcm_pull(void * ctx, int16_t * out, size_t frames)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  size_t pos = atomic_load(&e->tx_pcm_pos);
  size_t len = atomic_load(&e->tx_pcm_len);
  if (!e->tx_pcm || pos >= len) {
    return 0; /* signal natural EOF so sound_out drains ALSA buffer cleanly */
  }
  size_t avail = len - pos;
  size_t take = (frames < avail) ? frames : avail;
  memcpy(out, e->tx_pcm + pos, take * sizeof(int16_t));
  atomic_store(&e->tx_pcm_pos, pos + take);
  return take;
}

static size_t wspr_pcm_pull(void * ctx, int16_t * out, size_t frames)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)ctx;
  return wspr_mod_pull(&e->wspr_mod, out, frames);
}

static bool start_tx_pcm(forkedjtx_engine_t * e, soundout_pull_cb pull_cb, bool is_wspr)
{
  sound_in_suspend(&e->sound_in);
  if (e->use_rig) rig_ctrl_set_ptt(&e->rig, true);
  int delay_ms = (e->config && e->config->tx_delay > 0.0)
      ? (int)lrint(e->config->tx_delay * 1000.0) : 200;
  if (delay_ms > 1000) delay_ms = 1000;
  if (delay_ms > 0) usleep((useconds_t)delay_ms * 1000u);

  if (atomic_load(&e->tx_sched_stop) || !atomic_load(&e->running)) {
    if (e->use_rig) rig_ctrl_set_ptt(&e->rig, false);
    sound_in_resume(&e->sound_in);
    return false;
  }

  atomic_store(&e->tx_is_wspr, is_wspr);
  atomic_store(&e->tx_pcm_active, true);
  atomic_store(&e->transmitting, true);
  sound_out_start(&e->sound_out, pull_cb, e);
  emit_tx_state(e, true);
  return true;
}

static void * tx_scheduler_main(void * arg)
{
  forkedjtx_engine_t * e = (forkedjtx_engine_t *)arg;
  int64_t last_tx_slot = -1;
  int64_t last_wspr_eval_slot = -1;
  uint32_t rng = (uint32_t)(now_utc_ms() ^ (int64_t)getpid());

  while (!atomic_load(&e->tx_sched_stop)) {
    /* 1a. Monitor Tune TX if ALSA playback exited unexpectedly (e.g. stall) */
    if (atomic_load(&e->transmitting) && !atomic_load(&e->tx_pcm_active) &&
        !sound_out_is_running(&e->sound_out)) {
      engine_stop_tune(e);
      continue;
    }

    /* 1. Monitor active FT8 / FT4 / WSPR TX frame completion */
    if (atomic_load(&e->tx_pcm_active)) {
      if (!sound_out_is_running(&e->sound_out)) {
        if (atomic_exchange(&e->tx_pcm_active, false)) {
          bool was_wspr = atomic_exchange(&e->tx_is_wspr, false);
          sound_out_stop(&e->sound_out);
          if (e->use_rig) rig_ctrl_set_ptt(&e->rig, false);
          sound_in_resume(&e->sound_in);
          atomic_store(&e->transmitting, false);
          emit_tx_state(e, false);

          if (was_wspr) {
            wspr_tx_state_t wsnap;
            pthread_mutex_lock(&e->wspr_mu);
            ++e->wspr_tx.tx_count;
            if (e->wspr_tx.is_compound && strlen(e->wspr_tx.my_grid) >= 4) {
              e->wspr_tx.send_type3 = !e->wspr_tx.send_type3;
            }
            wspr_tx_refresh_preview(&e->wspr_tx);
            wsnap = e->wspr_tx;
            pthread_mutex_unlock(&e->wspr_mu);
            emit_wspr_tx_state(e, &wsnap);
            emit_status(e, "WSPR TX complete");
          } else {
            pthread_mutex_lock(&e->state_mu);
            freq_hz_t dial = e->dial_freq_hz;
            char cur_mode[16];
            snprintf(cur_mode, sizeof(cur_mode), "%s", e->mode_name);
            pthread_mutex_unlock(&e->state_mu);

            bool should_log = false, wd = false;
            ft8_qso_log_t log_entry;
            ft8_qso_t snap;
            pthread_mutex_lock(&e->qso_mu);
            bool changed = ft8_qso_on_tx_done(&e->qso, dial, &should_log, &log_entry, &wd);
            snap = e->qso;
            pthread_mutex_unlock(&e->qso_mu);

            if (should_log) {
              snprintf(log_entry.mode, sizeof(log_entry.mode), "%s", cur_mode);
              emit_qso_logged(e, &log_entry);
            }
            if (wd) emit_status(e, "TX watchdog reached max cycles: TX halted");
            if (changed) emit_qso_state(e, &snap);
          }
        }
      }
      usleep(40000);
      continue;
    }

    /* 2. Trigger next armed FT8 (15 s), FT4 (7.5 s), or WSPR (120 s @ :01 s) TX slot */
    if (atomic_load(&e->running) && !atomic_load(&e->transmitting)) {
      pthread_mutex_lock(&e->state_mu);
      bool is_ft8  = (strcmp(e->mode_name, "FT8") == 0);
      bool is_ft4  = (strcmp(e->mode_name, "FT4") == 0);
      bool is_wspr = (strcmp(e->mode_name, "WSPR") == 0);
      pthread_mutex_unlock(&e->state_mu);

      if (is_ft8 || is_ft4) {
        int64_t period_ms = is_ft4 ? 7500LL : 15000LL;
        int64_t now_ms = now_utc_ms();
        int64_t slot = now_ms / period_ms;
        int ms_in_slot = (int)(now_ms % period_ms);
        bool is_even = ((slot % 2LL) == 0LL);

        if (slot != last_tx_slot && ms_in_slot <= (is_ft4 ? 700 : 1200)) {
          char msg[96] = "";
          bool armed = false;
          pthread_mutex_lock(&e->qso_mu);
          if (e->qso.tx_enabled && e->qso.tx_even == is_even && e->qso.active_msg[0]) {
            armed = true;
            snprintf(msg, sizeof(msg), "%s", e->qso.active_msg);
          }
          pthread_mutex_unlock(&e->qso_mu);

          if (armed) {
            last_tx_slot = slot;
            char enc_bin[320];
            if (!find_binary(e->ft8encode_path, "ft8encode", enc_bin, sizeof(enc_bin))) {
              emit_error(e, "Could not locate ft8encode binary; disabling TX");
              pthread_mutex_lock(&e->qso_mu);
              e->qso.tx_enabled = false;
              ft8_qso_t snap = e->qso;
              pthread_mutex_unlock(&e->qso_mu);
              emit_qso_state(e, &snap);
              usleep(40000);
              continue;
            }

            if (!e->tx_pcm) {
              e->tx_pcm = (int16_t *)malloc(FT8_NWAVE * sizeof(int16_t));
            }
            int tx_hz = atomic_load(&e->tx_freq_hz);
            char msgsent[64] = "", err[256] = "";
            bool enc_ok = false, gen_ok = false;
            if (is_ft4) {
              int tones4[FT4_NSYM];
              enc_ok = ft4_encode_tones(enc_bin, msg, tones4, msgsent, sizeof(msgsent), err, sizeof(err));
              if (enc_ok) gen_ok = e->tx_pcm && ft4_gen_gfsk(tones4, (double)tx_hz, 0.90, e->tx_pcm);
            } else {
              int tones8[FT8_NSYM];
              enc_ok = ft8_encode_tones(enc_bin, msg, tones8, msgsent, sizeof(msgsent), err, sizeof(err));
              if (enc_ok) gen_ok = e->tx_pcm && ft8_gen_gfsk(tones8, (double)tx_hz, 0.90, e->tx_pcm);
            }
            if (!enc_ok) {
              emit_error(e, err);
              pthread_mutex_lock(&e->qso_mu);
              e->qso.tx_enabled = false;
              ft8_qso_t snap = e->qso;
              pthread_mutex_unlock(&e->qso_mu);
              emit_qso_state(e, &snap);
              usleep(40000);
              continue;
            }
            if (!gen_ok) {
              emit_error(e, "Failed to generate GFSK waveform");
              usleep(40000);
              continue;
            }

            atomic_store(&e->tx_pcm_pos, 0);
            atomic_store(&e->tx_pcm_len, is_ft4 ? (size_t)FT4_NWAVE : (size_t)FT8_NWAVE);
            if (!start_tx_pcm(e, ft8_pcm_pull, false)) break;

            char sbuf[160];
            snprintf(sbuf, sizeof(sbuf), "TX %s [%s]: %s @ %d Hz",
                     is_ft4 ? "FT4" : "FT8", is_even ? "EVEN" : "ODD", msgsent, tx_hz);
            emit_status(e, sbuf);
          }
        }
      } else if (is_wspr) {
        int64_t now_ms = now_utc_ms();
        int64_t slot = now_ms / 120000LL;
        int ms_in_slot = (int)(now_ms % 120000LL);

        /* WSPR-2 starts at +1.0 s past even UTC minute */
        if (slot != last_wspr_eval_slot && ms_in_slot >= 1000 && ms_in_slot <= 2500) {
          last_wspr_eval_slot = slot;
          bool do_tx = false;
          char msg[48] = "";
          int tx_hz = 1500;
          wspr_tx_state_t wsnap;

          pthread_mutex_lock(&e->wspr_mu);
          if (e->wspr_tx.tx_next) {
            do_tx = true;
            e->wspr_tx.tx_next = false;
            ++e->wspr_tx.consec_tx;
          } else if (e->wspr_tx.tx_enabled && e->wspr_tx.tx_pct > 0) {
            if (e->wspr_tx.tx_pct >= 100) {
              do_tx = true;
            } else if (e->wspr_tx.tx_pct <= 50 && e->wspr_tx.consec_tx >= 2) {
              do_tx = false;
            } else {
              rng = rng * 1664525U + 1013904223U;
              do_tx = ((int)((rng >> 16) % 100U) < e->wspr_tx.tx_pct);
            }
            if (do_tx) ++e->wspr_tx.consec_tx;
            else e->wspr_tx.consec_tx = 0;
          } else {
            e->wspr_tx.consec_tx = 0;
          }
          if (do_tx) {
            wspr_tx_refresh_preview(&e->wspr_tx);
            snprintf(msg, sizeof(msg), "%s", e->wspr_tx.next_msg);
            tx_hz = e->wspr_tx.tx_freq_hz;
            snprintf(e->wspr_tx.last_msg, sizeof(e->wspr_tx.last_msg), "%s", msg);
            e->last_wspr_tx_slot = slot;
          }
          wsnap = e->wspr_tx;
          pthread_mutex_unlock(&e->wspr_mu);

          if (do_tx) {
            uint8_t syms[WSPR_NSYM];
            char err[160] = "";
            if (!wspr_encode_symbols(msg, syms, err, sizeof(err))) {
              emit_error(e, err);
              pthread_mutex_lock(&e->wspr_mu);
              e->wspr_tx.tx_enabled = false;
              e->wspr_tx.tx_next = false;
              wsnap = e->wspr_tx;
              pthread_mutex_unlock(&e->wspr_mu);
              emit_wspr_tx_state(e, &wsnap);
              usleep(40000);
              continue;
            }

            wspr_mod_start(&e->wspr_mod, syms, (double)tx_hz, 0.90);
            if (!start_tx_pcm(e, wspr_pcm_pull, true)) break;
            emit_wspr_tx_state(e, &wsnap);

            char sbuf[160];
            snprintf(sbuf, sizeof(sbuf), "TX WSPR: %s @ %d Hz", msg, tx_hz);
            emit_status(e, sbuf);
          }
        }
      }
    }

    usleep(40000);
  }
  return NULL;
}

/* --- Public API --- */
void engine_init(forkedjtx_engine_t * e, engine_config_t * cfg)
{
  memset(e, 0, sizeof(*e));
  e->config = cfg;
  rig_ctrl_init(&e->rig, cfg);
  sound_in_init(&e->sound_in);
  sound_out_init(&e->sound_out);
  detector_init(&e->detector, 15.0, 4u);
  tone_gen_init(&e->tone_gen, 48000u);
  posix_shm_init(&e->mem_jt9);

  atomic_init(&e->proc_jt9.pid, -1);
  e->proc_jt9.stdout_fd = e->proc_jt9.stderr_fd = -1;
  atomic_init(&e->proc_wsprd.pid, -1);
  e->proc_wsprd.stdout_fd = e->proc_wsprd.stderr_fd = -1;

  pthread_mutex_init(&e->state_mu, NULL);
  pthread_mutex_init(&e->decode_mu, NULL);
  pthread_mutex_init(&e->wspr_mu, NULL);
  pthread_mutex_init(&e->recent_mu, NULL);
  pthread_mutex_init(&e->qso_mu, NULL);
  pthread_mutex_init(&e->cb_mu, NULL);
  ft8_qso_init(&e->qso, cfg ? cfg->my_callsign : "", cfg ? cfg->my_grid : "");
  wspr_tx_init(&e->wspr_tx, cfg ? cfg->my_callsign : "", cfg ? cfg->my_grid : "",
               cfg ? cfg->wspr_power_dbm : 37, cfg ? cfg->wspr_tx_pct : 20,
               cfg ? cfg->wspr_tx_freq_hz : 1500);
  e->last_wspr_tx_slot = -1;
  atomic_init(&e->tx_is_wspr, false);
  atomic_init(&e->tx_pcm_pos, 0);
  atomic_init(&e->tx_pcm_len, 0);
  atomic_init(&e->tx_pcm_active, false);
  atomic_init(&e->tx_sched_stop, false);

  pid_t mypid = getpid();
  snprintf(e->shm_key, sizeof(e->shm_key), "forkedjtx_%d", (int)mypid);
  snprintf(e->temp_dir, sizeof(e->temp_dir), "/tmp/forkedjtx_%d", (int)mypid);
  mkdir_p(e->temp_dir);

  char const * xdg = getenv("XDG_DATA_HOME");
  char const * home = getenv("HOME");
  if (xdg && *xdg) snprintf(e->data_dir, sizeof(e->data_dir), "%s/forkedjtx", xdg);
  else snprintf(e->data_dir, sizeof(e->data_dir), "%s/.local/share/forkedjtx", (home && *home) ? home : ".");

  snprintf(e->mode_name, sizeof(e->mode_name), "%s", FORKEDJTX_DEFAULT_MODE);
  e->tr_period = 15.0;
  atomic_init(&e->decode_depth, FORKEDJTX_DEFAULT_DEPTH);
  atomic_init(&e->rx_freq_hz, FORKEDJTX_DEFAULT_RX_HZ);
  atomic_init(&e->tx_freq_hz, FORKEDJTX_DEFAULT_TX_HZ);
  e->nfa = FORKEDJTX_DEFAULT_NFA;
  e->nfb = FORKEDJTX_DEFAULT_NFB;
  e->samples_per_fft = 3456;
  e->dial_freq_hz = 0;
  e->use_rig = true;
  atomic_init(&e->running, false);
  atomic_init(&e->transmitting, false);
  atomic_init(&e->last_rx_db_x10, 0);
  atomic_init(&e->last_ihsym, 0);
  e->active_period_utc = -1;
  e->last_wspr_slot = -1;

  init_spectrum_fft(e);

  e->detector.on_frames = on_detector_frames;
  e->detector.frames_ctx = e;
  e->sound_in.on_error = on_audio_err;     e->sound_in.error_ctx = e;
  e->sound_in.on_status = on_audio_status; e->sound_in.status_ctx = e;
  e->sound_out.on_error = on_audio_err;    e->sound_out.error_ctx = e;
  rig_ctrl_set_callbacks(&e->rig, on_rig_update, e, on_rig_failure, e);
}

void engine_destroy(forkedjtx_engine_t * e)
{
  engine_stop(e);
  destroy_spectrum_fft(e);
  detector_destroy(&e->detector);
  rig_ctrl_destroy(&e->rig);
  free(e->pending_d2);
  e->pending_d2 = NULL;
  free(e->tx_pcm);
  e->tx_pcm = NULL;
  rm_rf_dir(e->temp_dir);
  pthread_mutex_destroy(&e->cb_mu);
  pthread_mutex_destroy(&e->qso_mu);
  pthread_mutex_destroy(&e->recent_mu);
  pthread_mutex_destroy(&e->wspr_mu);
  pthread_mutex_destroy(&e->decode_mu);
  pthread_mutex_destroy(&e->state_mu);
}

void engine_set_callbacks(forkedjtx_engine_t * e, engine_callbacks_t const * cbs)
{
  pthread_mutex_lock(&e->cb_mu);
  e->cbs = *cbs;
  pthread_mutex_unlock(&e->cb_mu);
}

void engine_set_jt9_path(forkedjtx_engine_t * e, char const * path)
{
  snprintf(e->jt9_path, sizeof(e->jt9_path), "%s", path ? path : "");
}

void engine_set_wsprd_path(forkedjtx_engine_t * e, char const * path)
{
  snprintf(e->wsprd_path, sizeof(e->wsprd_path), "%s", path ? path : "");
}

void engine_set_data_dir(forkedjtx_engine_t * e, char const * dir)
{
  snprintf(e->data_dir, sizeof(e->data_dir), "%s", dir ? dir : "");
}

void engine_set_mode(forkedjtx_engine_t * e, char const * mode)
{
  engine_halt_tx(e);

  char const * norm = "FT8";
  double period = 15.0;
  if (mode && strcasecmp(mode, "FT4") == 0) { norm = "FT4"; period = 7.5; }
  else if (mode && strcasecmp(mode, "WSPR") == 0) { norm = "WSPR"; period = 120.0; }

  pthread_mutex_lock(&e->state_mu);
  snprintf(e->mode_name, sizeof(e->mode_name), "%s", norm);
  e->tr_period = period;
  e->samples_per_fft = 3456;
  pthread_mutex_unlock(&e->state_mu);

  pthread_mutex_lock(&e->decode_mu);
  e->has_pending_decode = false;
  pthread_mutex_unlock(&e->decode_mu);

  pthread_mutex_lock(&e->wspr_mu);
  e->last_wspr_slot = -1;
  pthread_mutex_unlock(&e->wspr_mu);

  detector_set_tr_period(&e->detector, period);
  detector_set_block_size(&e->detector, 3456);
  if (atomic_load(&e->running)) {
    detector_reset(&e->detector);
    char msg[96];
    snprintf(msg, sizeof(msg), "Mode changed to %s (period=%.1f s)", norm, period);
    emit_status(e, msg);
  }
}

void engine_set_depth(forkedjtx_engine_t * e, int depth)
{
  if (depth < 1) depth = 1;
  if (depth > 3) depth = 3;
  atomic_store(&e->decode_depth, depth);
}

void engine_set_rx_tx_freq(forkedjtx_engine_t * e, int rx_hz, int tx_hz)
{
  atomic_store(&e->rx_freq_hz, rx_hz);
  atomic_store(&e->tx_freq_hz, tx_hz);
}

void engine_set_band_limits(forkedjtx_engine_t * e, int low_hz, int high_hz)
{
  pthread_mutex_lock(&e->state_mu);
  e->nfa = low_hz;
  e->nfb = high_hz;
  pthread_mutex_unlock(&e->state_mu);
}

void engine_set_use_rig(forkedjtx_engine_t * e, bool enable) { e->use_rig = enable; }

bool engine_start(forkedjtx_engine_t * e)
{
  if (atomic_load(&e->running)) return true;
  if (!e->config) { emit_error(e, "engine_config is NULL"); return false; }

  posix_shm_set_key(&e->mem_jt9, e->shm_key);
  if (!posix_shm_create(&e->mem_jt9, sizeof(dec_data_t))) {
    emit_error(e, e->mem_jt9.last_error);
    return false;
  }
  memset(&dec_data, 0, sizeof(dec_data));
  posix_shm_lock(&e->mem_jt9);
  memset(e->mem_jt9.data, 0, e->mem_jt9.size);
  posix_shm_unlock(&e->mem_jt9);

  char jt9_bin[320];
  if (!find_binary(e->jt9_path, "jt9", jt9_bin, sizeof(jt9_bin))) {
    emit_error(e, "Could not locate jt9 decoder binary (pass --jt9 <path>)");
    posix_shm_detach(&e->mem_jt9);
    return false;
  }
  mkdir_p(e->data_dir);
  char app_dir[320];
  snprintf(app_dir, sizeof(app_dir), "%s", jt9_bin);
  char * sl = strrchr(app_dir, '/');
  if (sl) *sl = '\0';

  long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
  int fftw_threads = (int)ncpu - 1;
  if (fftw_threads < 1) fftw_threads = 1;
  if (fftw_threads > 3) fftw_threads = 3;
  char thr_str[16];
  snprintf(thr_str, sizeof(thr_str), "%d", fftw_threads);

  char * argv[] = {
    jt9_bin, "-s", e->shm_key, "-w", "1", "-m", thr_str,
    "-e", app_dir, "-a", e->data_dir, "-t", e->temp_dir, NULL
  };
  if (!spawn_child(&e->proc_jt9, jt9_bin, argv, true,
                   on_jt9_stdout, on_jt9_stderr, on_jt9_exit, e)) {
    emit_error(e, "Failed to spawn jt9");
    posix_shm_detach(&e->mem_jt9);
    return false;
  }
  char msg[400];
  snprintf(msg, sizeof(msg), "Started jt9 (%.255s) shm=%.63s", jt9_bin, e->shm_key);
  emit_status(e, msg);

  pthread_mutex_lock(&e->state_mu);
  double trp = e->tr_period;
  engine_config_list_audio(true, &e->cached_inputs);
  engine_config_list_audio(false, &e->cached_outputs);
  pthread_mutex_unlock(&e->state_mu);

  detector_set_tr_period(&e->detector, trp);
  detector_set_block_size(&e->detector, (unsigned int)e->samples_per_fft);
  detector_reset(&e->detector);

  char const * in_dev = engine_config_resolve_in(e->config);
  char const * out_dev = engine_config_resolve_out(e->config);
  sound_out_set_format(&e->sound_out, out_dev, e->config->audio_out_channel, 4096);
  sound_out_reset_attenuation(&e->sound_out);

  snprintf(msg, sizeof(msg), "Opening RX audio (ALSA): %s (ch=%s)",
           in_dev, audio_channel_to_str(e->config->audio_in_channel));
  emit_status(e, msg);
  sound_in_start(&e->sound_in, in_dev, 48000u, e->config->audio_in_channel, on_audio_samples, e);

  if (e->use_rig) rig_ctrl_open(&e->rig, true);

  pthread_mutex_lock(&e->decode_mu);
  e->decoder_busy = false;
  e->has_pending_decode = false;
  e->active_period_utc = -1;
  e->decodes_in_period = 0;
  e->seen_count = 0;
  pthread_mutex_unlock(&e->decode_mu);

  pthread_mutex_lock(&e->wspr_mu);
  e->last_wspr_slot = -1;
  pthread_mutex_unlock(&e->wspr_mu);

  pthread_mutex_lock(&e->qso_mu);
  ft8_qso_set_station(&e->qso, e->config->my_callsign, e->config->my_grid);
  pthread_mutex_unlock(&e->qso_mu);

  atomic_store(&e->last_ihsym, 0);
  atomic_store(&e->running, true);
  atomic_store(&e->tx_sched_stop, false);
  if (pthread_create(&e->tx_sched_thread, NULL, tx_scheduler_main, e) == 0) {
    e->tx_sched_started = true;
  }

  pthread_mutex_lock(&e->cb_mu);
  engine_callbacks_t cbs = e->cbs;
  pthread_mutex_unlock(&e->cb_mu);
  if (cbs.on_started) cbs.on_started(cbs.ctx);
  return true;
}

void engine_stop(forkedjtx_engine_t * e)
{
  if (!atomic_exchange(&e->running, false)) return;
  pthread_mutex_lock(&e->decode_mu);
  e->has_pending_decode = false;
  pthread_mutex_unlock(&e->decode_mu);

  atomic_store(&e->tx_sched_stop, true);
  engine_halt_tx(e);
  if (e->tx_sched_started) {
    pthread_join(e->tx_sched_thread, NULL);
    e->tx_sched_started = false;
  }
  sound_in_stop(&e->sound_in);
  if (e->use_rig) rig_ctrl_close(&e->rig);

  stop_child(&e->proc_wsprd, 500);
  pthread_mutex_lock(&e->wspr_mu);
  e->wspr_running = false;
  if (e->wspr_active_wav[0]) { unlink(e->wspr_active_wav); e->wspr_active_wav[0] = '\0'; }
  pthread_mutex_unlock(&e->wspr_mu);

  if (atomic_load(&e->proc_jt9.pid) > 0) to_jt9(e, 0, 999, 1);
  stop_child(&e->proc_jt9, 1500);
  posix_shm_detach(&e->mem_jt9);

  pthread_mutex_lock(&e->cb_mu);
  engine_callbacks_t cbs = e->cbs;
  pthread_mutex_unlock(&e->cb_mu);
  if (cbs.on_stopped) cbs.on_stopped(cbs.ctx);
}

void engine_set_dial_freq(forkedjtx_engine_t * e, freq_hz_t hz)
{
  pthread_mutex_lock(&e->state_mu);
  e->dial_freq_hz = hz;
  pthread_mutex_unlock(&e->state_mu);
  if (e->use_rig) rig_ctrl_set_freq(&e->rig, hz);
}

void engine_set_ptt(forkedjtx_engine_t * e, bool on)
{
  if (e->use_rig) rig_ctrl_set_ptt(&e->rig, on);
}

void engine_start_tune(forkedjtx_engine_t * e, double audio_hz)
{
  if (!atomic_load(&e->running) || atomic_load(&e->transmitting)) return;
  e->tone_gen.freq_hz = audio_hz;
  e->tone_gen.amp = 0.90;
  e->tone_gen.phase = 0.0;
  sound_in_suspend(&e->sound_in);
  if (e->use_rig) rig_ctrl_set_ptt(&e->rig, true);
  int delay_ms = (e->config && e->config->tx_delay > 0.0)
      ? (int)lrint(e->config->tx_delay * 1000.0) : 200;
  if (delay_ms > 1000) delay_ms = 1000;
  if (delay_ms > 0) usleep((useconds_t)delay_ms * 1000u);

  if (!atomic_load(&e->running)) {
    if (e->use_rig) rig_ctrl_set_ptt(&e->rig, false);
    sound_in_resume(&e->sound_in);
    return;
  }

  sound_out_start(&e->sound_out, tone_gen_pull, &e->tone_gen);
  if (!sound_out_is_running(&e->sound_out)) {
    if (e->use_rig) rig_ctrl_set_ptt(&e->rig, false);
    sound_in_resume(&e->sound_in);
    return;
  }
  atomic_store(&e->transmitting, true);
  emit_tx_state(e, true);
}

void engine_stop_tune(forkedjtx_engine_t * e)
{
  if (!atomic_exchange(&e->transmitting, false)) return;
  sound_out_stop(&e->sound_out);
  if (e->use_rig) rig_ctrl_set_ptt(&e->rig, false);
  sound_in_resume(&e->sound_in);
  emit_tx_state(e, false);
}

void engine_get_status(forkedjtx_engine_t * e, engine_status_t * out)
{
  memset(out, 0, sizeof(*out));
  pthread_mutex_lock(&e->state_mu);
  snprintf(out->mode, sizeof(out->mode), "%s", e->mode_name);
  out->tr_period = e->tr_period;
  out->ptt = e->last_rig_state.ptt;
  out->dial_freq_hz = e->dial_freq_hz;
  pthread_mutex_unlock(&e->state_mu);

  pthread_mutex_lock(&e->recent_mu);
  out->recent_decodes_count = e->recent_count;
  pthread_mutex_unlock(&e->recent_mu);

  out->running = atomic_load(&e->running);
  out->decode_depth = atomic_load(&e->decode_depth);
  out->rx_freq_hz = atomic_load(&e->rx_freq_hz);
  out->tx_freq_hz = atomic_load(&e->tx_freq_hz);
  out->rx_level_db = (double)atomic_load(&e->last_rx_db_x10) / 10.0;
  out->transmitting = atomic_load(&e->transmitting);
  out->rig_online = rig_ctrl_is_online(&e->rig);
}

size_t engine_get_recent_decodes(forkedjtx_engine_t * e, int limit, decoded_msg_t * out, size_t max_out)
{
  pthread_mutex_lock(&e->recent_mu);
  size_t lim = (limit > 0) ? (size_t)limit : 0u;
  if (lim > max_out) lim = max_out;
  size_t n = (e->recent_count < lim) ? e->recent_count : lim;
  size_t skip = e->recent_count - n;
  for (size_t i = 0; i < n; ++i) {
    out[i] = e->recent[(e->recent_head + skip + i) % ENGINE_MAX_RECENT];
  }
  pthread_mutex_unlock(&e->recent_mu);
  return n;
}

void engine_get_cached_audio(forkedjtx_engine_t * e, audio_dev_list_t * ins, audio_dev_list_t * outs)
{
  pthread_mutex_lock(&e->state_mu);
  if (ins)  *ins = e->cached_inputs;
  if (outs) *outs = e->cached_outputs;
  pthread_mutex_unlock(&e->state_mu);
}

void engine_halt_tx(forkedjtx_engine_t * e)
{
  bool was_tx = atomic_exchange(&e->transmitting, false);
  bool was_pcm = atomic_exchange(&e->tx_pcm_active, false);
  if (was_tx || was_pcm) {
    sound_out_stop(&e->sound_out);
    if (e->use_rig) rig_ctrl_set_ptt(&e->rig, false);
    sound_in_resume(&e->sound_in);
    emit_tx_state(e, false);
  }
  pthread_mutex_lock(&e->qso_mu);
  bool was_armed = e->qso.tx_enabled;
  e->qso.tx_enabled = false;
  ft8_qso_t snap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
  if (was_armed) emit_qso_state(e, &snap);

  atomic_store(&e->tx_is_wspr, false);
  pthread_mutex_lock(&e->wspr_mu);
  bool w_armed = e->wspr_tx.tx_enabled || e->wspr_tx.tx_next;
  e->wspr_tx.tx_enabled = false;
  e->wspr_tx.tx_next = false;
  wspr_tx_state_t wsnap = e->wspr_tx;
  pthread_mutex_unlock(&e->wspr_mu);
  if (w_armed) emit_wspr_tx_state(e, &wsnap);
}

void engine_qso_get(forkedjtx_engine_t * e, ft8_qso_t * out)
{
  pthread_mutex_lock(&e->qso_mu);
  *out = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
}

void engine_qso_cq(forkedjtx_engine_t * e, bool tx_even, char const * modifier)
{
  pthread_mutex_lock(&e->qso_mu);
  if (e->config) ft8_qso_set_station(&e->qso, e->config->my_callsign, e->config->my_grid);
  ft8_qso_start_cq(&e->qso, tx_even, modifier);
  ft8_qso_t snap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
  emit_qso_state(e, &snap);
}

void engine_qso_call(forkedjtx_engine_t * e, char const * dx_call, char const * dx_grid,
                     int snr, bool tx_even, int rx_hz)
{
  bool hold = false;
  pthread_mutex_lock(&e->qso_mu);
  if (e->config) ft8_qso_set_station(&e->qso, e->config->my_callsign, e->config->my_grid);
  hold = e->qso.hold_tx_freq;
  ft8_qso_start_call(&e->qso, dx_call, dx_grid, snr, tx_even);
  ft8_qso_t snap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);

  if (rx_hz >= 200 && rx_hz <= 3000) {
    atomic_store(&e->rx_freq_hz, rx_hz);
    if (!hold) atomic_store(&e->tx_freq_hz, rx_hz);
  }
  emit_qso_state(e, &snap);
}

void engine_qso_set_enable(forkedjtx_engine_t * e, bool enable)
{
  if (!enable) {
    engine_halt_tx(e);
    return;
  }
  pthread_mutex_lock(&e->qso_mu);
  if (e->config) ft8_qso_set_station(&e->qso, e->config->my_callsign, e->config->my_grid);
  if (e->qso.state == QSO_IDLE) {
    ft8_qso_select_tx(&e->qso, e->qso.active_tx_idx ? e->qso.active_tx_idx : 6);
  }
  e->qso.tx_cycles = 0;
  e->qso.tx_enabled = true;
  ft8_qso_t snap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
  emit_qso_state(e, &snap);
}

void engine_qso_set_options(forkedjtx_engine_t * e, int auto_seq, int tx_even, int hold_tx)
{
  pthread_mutex_lock(&e->qso_mu);
  if (auto_seq >= 0) e->qso.auto_seq = (auto_seq != 0);
  if (tx_even >= 0)  e->qso.tx_even = (tx_even != 0);
  if (hold_tx >= 0)  e->qso.hold_tx_freq = (hold_tx != 0);
  ft8_qso_t snap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
  emit_qso_state(e, &snap);
}

void engine_qso_select_tx(forkedjtx_engine_t * e, int tx_idx)
{
  pthread_mutex_lock(&e->qso_mu);
  ft8_qso_select_tx(&e->qso, tx_idx);
  ft8_qso_t snap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
  emit_qso_state(e, &snap);
}

void engine_qso_set_msg(forkedjtx_engine_t * e, char const * msg)
{
  pthread_mutex_lock(&e->qso_mu);
  ft8_qso_set_custom_msg(&e->qso, msg);
  ft8_qso_t snap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
  emit_qso_state(e, &snap);
}

void engine_qso_clear(forkedjtx_engine_t * e)
{
  engine_halt_tx(e);
  pthread_mutex_lock(&e->qso_mu);
  ft8_qso_clear(&e->qso);
  ft8_qso_t snap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
  emit_qso_state(e, &snap);
}

void engine_wspr_get(forkedjtx_engine_t * e, wspr_tx_state_t * out)
{
  pthread_mutex_lock(&e->wspr_mu);
  wspr_tx_refresh_preview(&e->wspr_tx);
  *out = e->wspr_tx;
  pthread_mutex_unlock(&e->wspr_mu);
}

void engine_wspr_set_enable(forkedjtx_engine_t * e, bool enable)
{
  pthread_mutex_lock(&e->wspr_mu);
  e->wspr_tx.tx_enabled = enable;
  if (!enable) e->wspr_tx.consec_tx = 0;
  wspr_tx_refresh_preview(&e->wspr_tx);
  wspr_tx_state_t snap = e->wspr_tx;
  pthread_mutex_unlock(&e->wspr_mu);
  emit_wspr_tx_state(e, &snap);
}

void engine_wspr_set_tx_next(forkedjtx_engine_t * e, bool enable)
{
  pthread_mutex_lock(&e->wspr_mu);
  e->wspr_tx.tx_next = enable;
  wspr_tx_refresh_preview(&e->wspr_tx);
  wspr_tx_state_t snap = e->wspr_tx;
  pthread_mutex_unlock(&e->wspr_mu);
  emit_wspr_tx_state(e, &snap);
}

void engine_wspr_set_pct(forkedjtx_engine_t * e, int pct)
{
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  pthread_mutex_lock(&e->wspr_mu);
  e->wspr_tx.tx_pct = pct;
  if (e->config) e->config->wspr_tx_pct = pct;
  wspr_tx_refresh_preview(&e->wspr_tx);
  wspr_tx_state_t snap = e->wspr_tx;
  pthread_mutex_unlock(&e->wspr_mu);
  emit_wspr_tx_state(e, &snap);
}

void engine_wspr_set_power(forkedjtx_engine_t * e, int dbm)
{
  int snapped = wspr_snap_power_dbm(dbm);
  pthread_mutex_lock(&e->wspr_mu);
  e->wspr_tx.power_dbm = snapped;
  if (e->config) e->config->wspr_power_dbm = snapped;
  wspr_tx_refresh_preview(&e->wspr_tx);
  wspr_tx_state_t snap = e->wspr_tx;
  pthread_mutex_unlock(&e->wspr_mu);
  emit_wspr_tx_state(e, &snap);
}

void engine_wspr_set_freq(forkedjtx_engine_t * e, int hz)
{
  if (hz < 1400) hz = 1400;
  if (hz > 1600) hz = 1600;
  pthread_mutex_lock(&e->wspr_mu);
  e->wspr_tx.tx_freq_hz = hz;
  if (e->config) e->config->wspr_tx_freq_hz = hz;
  wspr_tx_refresh_preview(&e->wspr_tx);
  wspr_tx_state_t snap = e->wspr_tx;
  pthread_mutex_unlock(&e->wspr_mu);
  emit_wspr_tx_state(e, &snap);
}

void engine_refresh_station(forkedjtx_engine_t * e)
{
  char const * mc = e->config ? e->config->my_callsign : "";
  char const * mg = e->config ? e->config->my_grid : "";
  pthread_mutex_lock(&e->qso_mu);
  ft8_qso_set_station(&e->qso, mc, mg);
  ft8_qso_t qsnap = e->qso;
  pthread_mutex_unlock(&e->qso_mu);
  emit_qso_state(e, &qsnap);

  pthread_mutex_lock(&e->wspr_mu);
  wspr_tx_set_station(&e->wspr_tx, mc, mg);
  wspr_tx_state_t wsnap = e->wspr_tx;
  pthread_mutex_unlock(&e->wspr_mu);
  emit_wspr_tx_state(e, &wsnap);
}
