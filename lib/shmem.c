#include "Engine/posix_shm.h"

static posix_shm_t g_shmem = { .fd = -1 };

struct jt9com;

bool shmem_create(int nsize)
{
  return (nsize > 0) && posix_shm_create(&g_shmem, (size_t)nsize);
}

void shmem_setkey(char * const mykey)
{
  posix_shm_set_key(&g_shmem, mykey);
}

bool shmem_attach(void) { return posix_shm_attach(&g_shmem); }
int shmem_size(void) { return (int)g_shmem.size; }
struct jt9com * shmem_address(void) { return (struct jt9com *)g_shmem.data; }
bool shmem_lock(void) { return posix_shm_lock(&g_shmem); }
bool shmem_unlock(void) { return posix_shm_unlock(&g_shmem); }
bool shmem_detach(void) { return posix_shm_detach(&g_shmem); }
