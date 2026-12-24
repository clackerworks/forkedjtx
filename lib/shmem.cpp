#include "Engine/PosixShm.hpp"

// Multiple instances: KK1D, 17 Jul 2013
// Ported from QSharedMemory to pure POSIX shm_open/mmap/flock (zero Qt).
static forkedjtx::PosixShm g_shmem;

struct jt9com;

extern "C"
{
  bool shmem_create (int nsize)
  {
    return (nsize > 0) && g_shmem.create (static_cast<size_t> (nsize));
  }
  void shmem_setkey (char * const mykey)
  {
    g_shmem.set_key (mykey ? std::string (mykey) : std::string ());
  }
  bool shmem_attach () { return g_shmem.attach (); }
  int shmem_size () { return static_cast<int> (g_shmem.size ()); }
  struct jt9com * shmem_address ()
  {
    return reinterpret_cast<struct jt9com *> (g_shmem.data ());
  }
  bool shmem_lock () { return g_shmem.lock (); }
  bool shmem_unlock () { return g_shmem.unlock (); }
  bool shmem_detach () { return g_shmem.detach (); }
}
