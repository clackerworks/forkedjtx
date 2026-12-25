#include "Engine/ft8_tx.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static bool encode_tones_impl(char const * bin, bool is_ft4, char const * msg,
                              int * tones_out, int nsym, int max_tone,
                              char * msgsent_out, size_t msgsent_sz,
                              char * err_out, size_t err_sz)
{
  if (!bin || !*bin || !msg || !*msg) {
    if (err_out) snprintf(err_out, err_sz, "Missing ft8encode path or empty message");
    return false;
  }

  int outp[2] = {-1, -1};
  if (pipe(outp) != 0) {
    if (err_out) snprintf(err_out, err_sz, "pipe() failed: %s", strerror(errno));
    return false;
  }

  pid_t pid = fork();
  if (pid < 0) {
    close(outp[0]); close(outp[1]);
    if (err_out) snprintf(err_out, err_sz, "fork() failed: %s", strerror(errno));
    return false;
  }
  if (pid == 0) {
    dup2(outp[1], STDOUT_FILENO);
    dup2(outp[1], STDERR_FILENO);
    close(outp[0]); close(outp[1]);
    if (is_ft4) {
      char * const argv[] = { (char *)bin, (char *)"--ft4", (char *)msg, NULL };
      execvp(bin, argv);
    } else {
      char * const argv[] = { (char *)bin, (char *)msg, NULL };
      execvp(bin, argv);
    }
    _exit(127);
  }

  close(outp[1]);
  char buf[1024];
  size_t len = 0;
  while (len + 1 < sizeof(buf)) {
    ssize_t n = read(outp[0], buf + len, sizeof(buf) - 1 - len);
    if (n > 0) len += (size_t)n;
    else if (n < 0 && errno == EINTR) continue;
    else break;
  }
  buf[len] = '\0';
  close(outp[0]);

  int status = 0;
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    if (err_out) snprintf(err_out, err_sz, "ft8encode rejected '%.48s': %.160s", msg, buf);
    return false;
  }

  char * tp = strstr(buf, "TONES ");
  if (!tp) {
    if (err_out) snprintf(err_out, err_sz, "ft8encode output missing TONES");
    return false;
  }
  tp += 6;
  for (int i = 0; i < nsym; ++i) {
    char * endp = NULL;
    long v = strtol(tp, &endp, 10);
    if (!endp || endp == tp || v < 0 || v > max_tone) {
      if (err_out) snprintf(err_out, err_sz, "ft8encode invalid tone at index %d", i);
      return false;
    }
    tones_out[i] = (int)v;
    tp = endp;
  }

  if (msgsent_out && msgsent_sz > 0) {
    char * mp = strstr(buf, "MSG ");
    if (mp) {
      mp += 4;
      char * nl = strpbrk(mp, "\r\n");
      size_t ml = nl ? (size_t)(nl - mp) : strlen(mp);
      if (ml >= msgsent_sz) ml = msgsent_sz - 1;
      memcpy(msgsent_out, mp, ml);
      msgsent_out[ml] = '\0';
    } else {
      snprintf(msgsent_out, msgsent_sz, "%s", msg);
    }
  }
  return true;
}

bool ft8_encode_tones(char const * ft8encode_bin, char const * msg,
                      int tones_out[FT8_NSYM], char * msgsent_out, size_t msgsent_sz,
                      char * err_out, size_t err_sz)
{
  return encode_tones_impl(ft8encode_bin, false, msg, tones_out, FT8_NSYM, 7,
                           msgsent_out, msgsent_sz, err_out, err_sz);
}

bool ft4_encode_tones(char const * ft8encode_bin, char const * msg,
                      int tones_out[FT4_NSYM], char * msgsent_out, size_t msgsent_sz,
                      char * err_out, size_t err_sz)
{
  return encode_tones_impl(ft8encode_bin, true, msg, tones_out, FT4_NSYM, 3,
                           msgsent_out, msgsent_sz, err_out, err_sz);
}

/* Matches lib/ft2/gfsk_pulse.f90 and lib/ft8/gen_ft8wave.f90 (bt=2.0, hmod=1.0). */
bool ft8_gen_gfsk(int const tones[FT8_NSYM], double f0_hz, double amp, int16_t * out_pcm)
{
  if (!tones || !out_pcm) return false;

  int const nsym = FT8_NSYM, nsps = FT8_NSPS, nwave = FT8_NWAVE;
  int const pulse_len = 3 * nsps, dphi_len = (nsym + 2) * nsps;

  float * pulse = (float *)malloc((size_t)pulse_len * sizeof(float));
  float * dphi = (float *)calloc((size_t)dphi_len, sizeof(float));
  if (!pulse || !dphi) { free(pulse); free(dphi); return false; }

  double const bt = 2.0, c = M_PI * sqrt(2.0 / log(2.0)), twopi = 2.0 * M_PI;
  double const dphi_peak = twopi / (double)nsps;
  double const dphi_carrier = twopi * f0_hz / (double)FT8_FS;

  for (int i = 0; i < pulse_len; ++i) {
    double tt = ((double)(i + 1) - 1.5 * (double)nsps) / (double)nsps;
    pulse[i] = (float)(0.5 * (erf(c * bt * (tt + 0.5)) - erf(c * bt * (tt - 0.5))));
  }

  for (int j = 0; j < nsym; ++j) {
    int ib = j * nsps;
    float scale = (float)(dphi_peak * (double)tones[j]);
    for (int k = 0; k < pulse_len; ++k) dphi[ib + k] += scale * pulse[k];
  }

  float s0 = (float)(dphi_peak * (double)tones[0]);
  for (int k = 0; k < 2 * nsps; ++k) dphi[k] += s0 * pulse[nsps + k];
  float slast = (float)(dphi_peak * (double)tones[nsym - 1]);
  for (int k = 0; k < 2 * nsps; ++k) dphi[nsym * nsps + k] += slast * pulse[k];

  int const nramp = nsps / 8; /* 960 samples = 20 ms */
  double phi = 0.0;
  double const gain = 32767.0 * ((amp > 0.0 && amp <= 1.0) ? amp : 0.9);

  for (int k = 0; k < nwave; ++k) {
    double env = 1.0;
    if (k < nramp) env = 0.5 * (1.0 - cos(M_PI * (double)k / (double)nramp));
    else if (k >= nwave - nramp) env = 0.5 * (1.0 + cos(M_PI * (double)(k - (nwave - nramp)) / (double)nramp));
    double sample = sin(phi) * env * gain;
    if (sample > 32767.0) sample = 32767.0;
    if (sample < -32768.0) sample = -32768.0;
    out_pcm[k] = (int16_t)lrint(sample);
    phi += (double)dphi[nsps + k] + dphi_carrier;
    if (phi >= twopi) phi = fmod(phi, twopi);
  }

  free(pulse);
  free(dphi);
  return true;
}

/* Matches lib/ft4/gen_ft4wave.f90 (bt=1.0, hmod=1.0, nsym=103, nwave=(103+2)*2304=241920). */
bool ft4_gen_gfsk(int const tones[FT4_NSYM], double f0_hz, double amp, int16_t * out_pcm)
{
  if (!tones || !out_pcm) return false;

  int const nsym = FT4_NSYM, nsps = FT4_NSPS, nwave = FT4_NWAVE;
  int const pulse_len = 3 * nsps;

  float * pulse = (float *)malloc((size_t)pulse_len * sizeof(float));
  float * dphi = (float *)calloc((size_t)nwave, sizeof(float));
  if (!pulse || !dphi) { free(pulse); free(dphi); return false; }

  double const bt = 1.0, c = M_PI * sqrt(2.0 / log(2.0)), twopi = 2.0 * M_PI;
  double const dphi_peak = twopi / (double)nsps;
  double const dphi_carrier = twopi * f0_hz / (double)FT8_FS;

  for (int i = 0; i < pulse_len; ++i) {
    double tt = ((double)(i + 1) - 1.5 * (double)nsps) / (double)nsps;
    pulse[i] = (float)(0.5 * (erf(c * bt * (tt + 0.5)) - erf(c * bt * (tt - 0.5))));
  }

  for (int j = 0; j < nsym; ++j) {
    int ib = j * nsps;
    float scale = (float)(dphi_peak * (double)tones[j]);
    for (int k = 0; k < pulse_len; ++k) dphi[ib + k] += scale * pulse[k];
  }

  double phi = 0.0;
  double const gain = 32767.0 * ((amp > 0.0 && amp <= 1.0) ? amp : 0.9);
  int const k_end_ramp = (nsym + 1) * nsps;

  for (int k = 0; k < nwave; ++k) {
    double env = 1.0;
    if (k < nsps) {
      env = 0.5 * (1.0 - cos(M_PI * (double)k / (double)nsps));
    } else if (k >= k_end_ramp) {
      env = 0.5 * (1.0 + cos(M_PI * (double)(k - k_end_ramp) / (double)nsps));
    }
    double sample = sin(phi) * env * gain;
    if (sample > 32767.0) sample = 32767.0;
    if (sample < -32768.0) sample = -32768.0;
    out_pcm[k] = (int16_t)lrint(sample);
    phi += (double)dphi[k] + dphi_carrier;
    if (phi >= twopi) phi = fmod(phi, twopi);
  }

  free(pulse);
  free(dphi);
  return true;
}
