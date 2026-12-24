# forkedjtx build configuration (pure POSIX C11 + Fortran, zero C++)
VERSION = 0.8.0
PREFIX  = /usr/local

CC      = gcc
FC      = gfortran
AR      = ar

CPPFLAGS = -I. -IEngine -D_GNU_SOURCE -DUNIX -DBIGSYM=1
CFLAGS   = -O2 -std=c11 -Wall -Wextra
LIB_CFLAGS = -O2 -Wall
FFLAGS   = -O2 -fbounds-check -funroll-all-loops -fno-f2c \
           -ffpe-summary=invalid,zero,overflow,underflow \
           -Wall -Wno-conversion -fno-second-underscore -fopenmp

ALSA_LIBS         = -lasound
FFTW_LIBS         = -lfftw3f
FFTW_THREADS_LIBS = -lfftw3f_threads
RT_LIBS           = -lrt
MATH_LIBS         = -lm
PTHREAD_LIBS      = -lpthread
