/*
 * This file is part of pocketfft.
 * Licensed under a 3-clause BSD style license - see pocketfft_LICENSE.md
 */

/*! \file pocketfft.h
 *  Public interface of the pocketfft library (double + float precision)
 *
 *  Copyright (C) 2008-2018 Max-Planck-Society
 *  \author Martin Reinecke
 */

#ifndef POCKETFFT_H
#define POCKETFFT_H

#include <stdlib.h>

/* Double-precision API */
struct cfft_plan_i;
typedef struct cfft_plan_i * cfft_plan;
cfft_plan make_cfft_plan (size_t length);
void destroy_cfft_plan (cfft_plan plan);
int cfft_backward(cfft_plan plan, double c[], double fct);
int cfft_forward(cfft_plan plan, double c[], double fct);
size_t cfft_length(cfft_plan plan);

struct rfft_plan_i;
typedef struct rfft_plan_i * rfft_plan;
rfft_plan make_rfft_plan (size_t length);
void destroy_rfft_plan (rfft_plan plan);
int rfft_backward(rfft_plan plan, double c[], double fct);
int rfft_forward(rfft_plan plan, double c[], double fct);
size_t rfft_length(rfft_plan plan);

/* Single-precision (float) API */
struct cfftf_plan_i;
typedef struct cfftf_plan_i * cfftf_plan;
cfftf_plan make_cfftf_plan (size_t length);
void destroy_cfftf_plan (cfftf_plan plan);
int cfftf_backward(cfftf_plan plan, float c[], float fct);
int cfftf_forward(cfftf_plan plan, float c[], float fct);
size_t cfftf_length(cfftf_plan plan);

struct rfftf_plan_i;
typedef struct rfftf_plan_i * rfftf_plan;
rfftf_plan make_rfftf_plan (size_t length);
void destroy_rfftf_plan (rfftf_plan plan);
int rfftf_backward(rfftf_plan plan, float c[], float fct);
int rfftf_forward(rfftf_plan plan, float c[], float fct);
size_t rfftf_length(rfftf_plan plan);

#endif
