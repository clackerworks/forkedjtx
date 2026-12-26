#include "pfft_bridge.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int pfft_c2c_1d_f(cfftf_plan plan, float const * in_c, float * out_c, int sign)
{
  if (!plan || !in_c || !out_c) return -1;
  size_t n = cfftf_length(plan);
  if (in_c != out_c) {
    memcpy(out_c, in_c, 2u * n * sizeof(float));
  }
  return (sign < 0) ? cfftf_forward(plan, out_c, 1.0f)
                    : cfftf_backward(plan, out_c, 1.0f);
}

int pfft_r2c_1d_f(rfftf_plan plan, float const * in_r, float * out_c)
{
  if (!plan || !in_r || !out_c) return -1;
  size_t n = rfftf_length(plan);
  if (in_r != out_c) {
    memcpy(out_c, in_r, n * sizeof(float));
  }
  int rc = rfftf_forward(plan, out_c, 1.0f);
  if (rc != 0) return rc;

  /* Unpack FFTPACK half-complex format into FFTW3 interleaved complex[n/2+1]. */
  if (n == 1u) {
    out_c[1] = 0.0f;
  } else if ((n & 1u) == 0u) {
    out_c[n] = out_c[n - 1u];
    out_c[n + 1u] = 0.0f;
    if (n > 2u) {
      memmove(out_c + 2, out_c + 1, (n - 2u) * sizeof(float));
    }
    out_c[1] = 0.0f;
  } else {
    memmove(out_c + 2, out_c + 1, (n - 1u) * sizeof(float));
    out_c[1] = 0.0f;
  }
  return 0;
}

int pfft_c2r_1d_f(rfftf_plan plan, float const * in_c, float * out_r)
{
  if (!plan || !in_c || !out_r) return -1;
  size_t n = rfftf_length(plan);

  /* Pack FFTW3 interleaved complex[n/2+1] into FFTPACK half-complex format. */
  if (n == 1u) {
    out_r[0] = in_c[0];
  } else if ((n & 1u) == 0u) {
    float nyq = in_c[n];
    out_r[0] = in_c[0];
    if (n > 2u) {
      memmove(out_r + 1, in_c + 2, (n - 2u) * sizeof(float));
    }
    out_r[n - 1u] = nyq;
  } else {
    out_r[0] = in_c[0];
    memmove(out_r + 1, in_c + 2, (n - 1u) * sizeof(float));
  }
  return rfftf_backward(plan, out_r, 1.0f);
}

void * pfft_make_c2c_f(int n)
{
  return (n > 0) ? (void *)make_cfftf_plan((size_t)n) : NULL;
}

void pfft_destroy_c2c_f(void * plan)
{
  if (plan) destroy_cfftf_plan((cfftf_plan)plan);
}

void pfft_exec_c2c_f(void * plan, float const * in_c, float * out_c, int sign)
{
  (void)pfft_c2c_1d_f((cfftf_plan)plan, in_c, out_c, sign);
}

void * pfft_make_r2c_f(int n)
{
  return (n > 0) ? (void *)make_rfftf_plan((size_t)n) : NULL;
}

void pfft_destroy_r2c_f(void * plan)
{
  if (plan) destroy_rfftf_plan((rfftf_plan)plan);
}

void pfft_exec_r2c_f(void * plan, float const * in_r, float * out_c)
{
  (void)pfft_r2c_1d_f((rfftf_plan)plan, in_r, out_c);
}

void pfft_exec_c2r_f(void * plan, float const * in_c, float * out_r)
{
  (void)pfft_c2r_1d_f((rfftf_plan)plan, in_c, out_r);
}

/* Thread-safe plan cache for four2a (keyed by length + real/complex only). */
enum { PFFT_CACHE_MAX = 256 };

typedef struct {
  int nfft;
  int is_real;
  void * plan;
} pfft_cache_entry_t;

static pthread_mutex_t g_cache_mu = PTHREAD_MUTEX_INITIALIZER;
static pfft_cache_entry_t g_cache[PFFT_CACHE_MAX];
static int g_cache_len = 0;

static void * get_cached_plan(int nfft, int is_real)
{
  pthread_mutex_lock(&g_cache_mu);
  for (int i = 0; i < g_cache_len; ++i) {
    if (g_cache[i].nfft == nfft && g_cache[i].is_real == is_real) {
      void * p = g_cache[i].plan;
      pthread_mutex_unlock(&g_cache_mu);
      return p;
    }
  }
  void * p = is_real ? (void *)make_rfftf_plan((size_t)nfft)
                     : (void *)make_cfftf_plan((size_t)nfft);
  if (p && g_cache_len < PFFT_CACHE_MAX) {
    g_cache[g_cache_len].nfft = nfft;
    g_cache[g_cache_len].is_real = is_real;
    g_cache[g_cache_len].plan = p;
    ++g_cache_len;
  }
  pthread_mutex_unlock(&g_cache_mu);
  return p;
}

void pfft_four2a_f(float * a, int nfft, int isign, int iform)
{
  if (nfft < 0) {
    pfft_four2a_cleanup();
    return;
  }
  if (nfft == 0 || !a) return;

  if (iform == 1) {
    cfftf_plan p = (cfftf_plan)get_cached_plan(nfft, 0);
    if (p) (void)pfft_c2c_1d_f(p, a, a, isign);
  } else if (isign == -1 && iform == 0) {
    rfftf_plan p = (rfftf_plan)get_cached_plan(nfft, 1);
    if (p) (void)pfft_r2c_1d_f(p, a, a);
  } else if (isign == 1 && iform == -1) {
    rfftf_plan p = (rfftf_plan)get_cached_plan(nfft, 1);
    if (p) (void)pfft_c2r_1d_f(p, a, a);
  } else {
    fprintf(stderr, "Unsupported request in four2a: nfft=%d isign=%d iform=%d\n",
            nfft, isign, iform);
    abort();
  }
}

void pfft_four2a_cleanup(void)
{
  pthread_mutex_lock(&g_cache_mu);
  for (int i = 0; i < g_cache_len; ++i) {
    if (g_cache[i].is_real) {
      destroy_rfftf_plan((rfftf_plan)g_cache[i].plan);
    } else {
      destroy_cfftf_plan((cfftf_plan)g_cache[i].plan);
    }
  }
  g_cache_len = 0;
  pthread_mutex_unlock(&g_cache_mu);
}
