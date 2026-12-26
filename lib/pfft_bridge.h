#ifndef FORKEDJTX_PFFT_BRIDGE_H_
#define FORKEDJTX_PFFT_BRIDGE_H_

#include <stddef.h>
#include "pocketfft/pocketfft.h"

/* Single-precision 1D FFT helpers matching FFTW3 interleaved complex layout
 * and unnormalized sign conventions (sign < 0: forward, sign > 0: backward).
 * Both in-place (in == out) and out-of-place (in != out) are supported. */

int pfft_c2c_1d_f(cfftf_plan plan, float const * in_c, float * out_c, int sign);
int pfft_r2c_1d_f(rfftf_plan plan, float const * in_r, float * out_c);
int pfft_c2r_1d_f(rfftf_plan plan, float const * in_c, float * out_r);

/* C / Fortran bind(C) interface */
void * pfft_make_c2c_f(int n);
void   pfft_destroy_c2c_f(void * plan);
void   pfft_exec_c2c_f(void * plan, float const * in_c, float * out_c, int sign);

void * pfft_make_r2c_f(int n);
void   pfft_destroy_r2c_f(void * plan);
void   pfft_exec_r2c_f(void * plan, float const * in_r, float * out_c);
void   pfft_exec_c2r_f(void * plan, float const * in_c, float * out_r);

void   pfft_four2a_f(float * a, int nfft, int isign, int iform);
void   pfft_four2a_cleanup(void);

#endif
