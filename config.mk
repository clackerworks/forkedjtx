# forkedjtx build configuration (suckless style)
VERSION = 0.7.0
PREFIX  = /usr/local

CC      = gcc
CXX     = g++
FC      = gfortran
AR      = ar

CPPFLAGS = -I. -IEngine -DUNIX -DBIGSYM=1
CFLAGS   = -O2 -Wall
CXXFLAGS = -O2 -std=c++17 -Wall -Wextra
FFLAGS   = -O2 -fbounds-check -funroll-all-loops -fno-f2c \
           -ffpe-summary=invalid,zero,overflow,underflow \
           -Wall -Wno-conversion -fno-second-underscore -fopenmp

ALSA_LIBS         = -lasound
FFTW_LIBS         = -lfftw3f
FFTW_THREADS_LIBS = -lfftw3f_threads
RT_LIBS           = -lrt
MATH_LIBS         = -lm
PTHREAD_LIBS      = -lpthread
