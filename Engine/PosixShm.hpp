#ifndef FORKEDJTX_POSIX_SHM_HPP_
#define FORKEDJTX_POSIX_SHM_HPP_

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace forkedjtx {

// Lightweight POSIX shared memory (shm_open + mmap + flock) shared by forkedjtxd and jt9.
// Zero Qt dependencies; flock automatically releases on process exit/crash.
class PosixShm
{
public:
  PosixShm() = default;
  ~PosixShm() { detach(); }

  PosixShm(PosixShm const&) = delete;
  PosixShm& operator=(PosixShm const&) = delete;

  void set_key(std::string const& key)
  {
    key_ = normalize_name(key);
  }

  std::string const& key() const { return key_; }

  bool create(size_t size)
  {
    detach();
    if (key_.empty() || size == 0) {
      last_error_ = "Invalid shared memory key or size";
      return false;
    }

    // Remove any stale segment with the same name before creating
    ::shm_unlink(key_.c_str());

    int fd = ::shm_open(key_.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) {
      last_error_ = std::string("shm_open(create) failed: ") + std::strerror(errno);
      return false;
    }
    if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
      last_error_ = std::string("ftruncate failed: ") + std::strerror(errno);
      ::close(fd);
      ::shm_unlink(key_.c_str());
      return false;
    }

    void * p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
      last_error_ = std::string("mmap failed: ") + std::strerror(errno);
      ::close(fd);
      ::shm_unlink(key_.c_str());
      return false;
    }

    fd_ = fd;
    data_ = p;
    size_ = size;
    owner_ = true;
    last_error_.clear();
    return true;
  }

  bool attach()
  {
    detach();
    if (key_.empty()) {
      last_error_ = "Empty shared memory key";
      return false;
    }

    int fd = ::shm_open(key_.c_str(), O_RDWR, 0600);
    if (fd < 0) {
      last_error_ = std::string("shm_open(attach) failed: ") + std::strerror(errno);
      return false;
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0 || st.st_size <= 0) {
      last_error_ = std::string("fstat failed: ") + std::strerror(errno);
      ::close(fd);
      return false;
    }

    size_t sz = static_cast<size_t>(st.st_size);
    void * p = ::mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
      last_error_ = std::string("mmap failed: ") + std::strerror(errno);
      ::close(fd);
      return false;
    }

    fd_ = fd;
    data_ = p;
    size_ = sz;
    owner_ = false;
    last_error_.clear();
    return true;
  }

  bool detach()
  {
    if (data_) {
      ::munmap(data_, size_);
      data_ = nullptr;
    }
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
    if (owner_ && !key_.empty()) {
      ::shm_unlink(key_.c_str());
    }
    size_ = 0;
    owner_ = false;
    return true;
  }

  bool lock()
  {
    if (fd_ < 0) return false;
    while (::flock(fd_, LOCK_EX) != 0) {
      if (errno == EINTR) continue;
      last_error_ = std::string("flock(LOCK_EX) failed: ") + std::strerror(errno);
      return false;
    }
    return true;
  }

  bool unlock()
  {
    if (fd_ < 0) return false;
    while (::flock(fd_, LOCK_UN) != 0) {
      if (errno == EINTR) continue;
      last_error_ = std::string("flock(LOCK_UN) failed: ") + std::strerror(errno);
      return false;
    }
    return true;
  }

  bool is_attached() const { return data_ != nullptr && fd_ >= 0; }
  void * data() const { return data_; }
  size_t size() const { return size_; }
  std::string const& last_error() const { return last_error_; }

private:
  static std::string normalize_name(std::string const& raw)
  {
    std::string out = "/";
    for (char c : raw) {
      if (c == '/') {
        if (out.size() > 1) out.push_back('_');
      } else {
        out.push_back(c);
      }
    }
    return (out.size() > 1) ? out : std::string();
  }

  std::string key_;
  int fd_ {-1};
  void * data_ {nullptr};
  size_t size_ {0};
  bool owner_ {false};
  std::string last_error_;
};

} // namespace forkedjtx

#endif // FORKEDJTX_POSIX_SHM_HPP_
