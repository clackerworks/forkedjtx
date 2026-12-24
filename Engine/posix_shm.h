#ifndef FORKEDJTX_POSIX_SHM_H_
#define FORKEDJTX_POSIX_SHM_H_

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
  char key[128];
  int fd;
  void * data;
  size_t size;
  bool owner;
  char last_error[256];
} posix_shm_t;

static inline void posix_shm_init(posix_shm_t * s)
{
  memset(s, 0, sizeof(*s));
  s->fd = -1;
}

static inline void posix_shm_set_key(posix_shm_t * s, char const * raw)
{
  s->key[0] = '\0';
  if (!raw || !*raw) return;
  size_t out = 0;
  s->key[out++] = '/';
  for (size_t i = 0; raw[i] && out + 1 < sizeof(s->key); ++i) {
    char c = raw[i];
    if (c == '/') {
      if (out > 1) s->key[out++] = '_';
    } else {
      s->key[out++] = c;
    }
  }
  s->key[out] = '\0';
  if (out <= 1) s->key[0] = '\0';
}

static inline bool posix_shm_detach(posix_shm_t * s)
{
  if (s->data) {
    munmap(s->data, s->size);
    s->data = NULL;
  }
  if (s->fd >= 0) {
    close(s->fd);
    s->fd = -1;
  }
  if (s->owner && s->key[0]) {
    shm_unlink(s->key);
  }
  s->size = 0;
  s->owner = false;
  return true;
}

static inline bool posix_shm_create(posix_shm_t * s, size_t size)
{
  posix_shm_detach(s);
  if (!s->key[0] || size == 0) {
    snprintf(s->last_error, sizeof(s->last_error), "Invalid shared memory key or size");
    return false;
  }
  shm_unlink(s->key);
  int fd = shm_open(s->key, O_CREAT | O_EXCL | O_RDWR, 0600);
  if (fd < 0) {
    snprintf(s->last_error, sizeof(s->last_error), "shm_open(create) failed: %s", strerror(errno));
    return false;
  }
  if (ftruncate(fd, (off_t)size) != 0) {
    snprintf(s->last_error, sizeof(s->last_error), "ftruncate failed: %s", strerror(errno));
    close(fd);
    shm_unlink(s->key);
    return false;
  }
  void * p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) {
    snprintf(s->last_error, sizeof(s->last_error), "mmap failed: %s", strerror(errno));
    close(fd);
    shm_unlink(s->key);
    return false;
  }
  s->fd = fd;
  s->data = p;
  s->size = size;
  s->owner = true;
  s->last_error[0] = '\0';
  return true;
}

static inline bool posix_shm_attach(posix_shm_t * s)
{
  posix_shm_detach(s);
  if (!s->key[0]) {
    snprintf(s->last_error, sizeof(s->last_error), "Empty shared memory key");
    return false;
  }
  int fd = shm_open(s->key, O_RDWR, 0600);
  if (fd < 0) {
    snprintf(s->last_error, sizeof(s->last_error), "shm_open(attach) failed: %s", strerror(errno));
    return false;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size <= 0) {
    snprintf(s->last_error, sizeof(s->last_error), "fstat failed: %s", strerror(errno));
    close(fd);
    return false;
  }
  size_t sz = (size_t)st.st_size;
  void * p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) {
    snprintf(s->last_error, sizeof(s->last_error), "mmap failed: %s", strerror(errno));
    close(fd);
    return false;
  }
  s->fd = fd;
  s->data = p;
  s->size = sz;
  s->owner = false;
  s->last_error[0] = '\0';
  return true;
}

static inline bool posix_shm_lock(posix_shm_t * s)
{
  if (s->fd < 0) return false;
  while (flock(s->fd, LOCK_EX) != 0) {
    if (errno == EINTR) continue;
    snprintf(s->last_error, sizeof(s->last_error), "flock(LOCK_EX) failed: %s", strerror(errno));
    return false;
  }
  return true;
}

static inline bool posix_shm_unlock(posix_shm_t * s)
{
  if (s->fd < 0) return false;
  while (flock(s->fd, LOCK_UN) != 0) {
    if (errno == EINTR) continue;
    snprintf(s->last_error, sizeof(s->last_error), "flock(LOCK_UN) failed: %s", strerror(errno));
    return false;
  }
  return true;
}

static inline bool posix_shm_is_attached(posix_shm_t const * s)
{
  return s->data != NULL && s->fd >= 0;
}

#endif
