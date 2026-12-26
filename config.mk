# forkedjtx build configuration (pure POSIX C11 + Fortran, zero C++)
VERSION = 0.8.0
PREFIX  = /usr/local

CC      = gcc
FC      = gfortran
AR      = ar

# Optional CPU-specific tuning, e.g.: make ARCH_FLAGS="-march=native -mfpmath=sse"
ARCH_FLAGS =

CPPFLAGS   = -I. -IEngine -D_GNU_SOURCE -DUNIX -DBIGSYM=1
CFLAGS     = -O2 -std=c11 -Wall -Wextra $(ARCH_FLAGS)
LIB_CFLAGS = -O2 -Wall $(ARCH_FLAGS)
FFLAGS     = -O2 -fno-f2c -fno-second-underscore -fopenmp -Wall -Wno-conversion $(ARCH_FLAGS)

ALSA_LIBS    = -lasound
RT_LIBS      = -lrt
MATH_LIBS    = -lm
PTHREAD_LIBS = -lpthread
