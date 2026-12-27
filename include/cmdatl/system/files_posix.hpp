#pragma once

// Files on macOS and Linux, included by files.hpp; the state files' calls go through `sys` for the fault test.

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace cmdatl {
namespace sys {

#if defined(CMDATL_FAULT_HOOKS)
/**
 * @brief `read(2)`, or the fault test's stand-in.
 * @param fd The descriptor.
 * @param buffer Where the bytes go.
 * @param size How many at most.
 * @return As `read`.
 */
ssize_t read(int fd, void* buffer, std::size_t size);
/**
 * @brief `write(2)`, or the fault test's stand-in.
 * @param fd The descriptor.
 * @param buffer The bytes.
 * @param size How many.
 * @return As `write`.
 */
ssize_t write(int fd, const void* buffer, std::size_t size);
/**
 * @brief `fstat(2)`, or the fault test's stand-in.
 * @param fd The descriptor.
 * @param info Where the status goes.
 * @return As `fstat`.
 */
int fstat(int fd, struct stat* info);
#else
/**
 * @brief `read(2)`.
 * @param fd The descriptor.
 * @param buffer Where the bytes go.
 * @param size How many at most.
 * @return As `read`.
 */
inline ssize_t read(int fd, void* buffer, std::size_t size) {
  return ::read(fd, buffer, size);
}

/**
 * @brief `write(2)`.
 * @param fd The descriptor.
 * @param buffer The bytes.
 * @param size How many.
 * @return As `write`.
 */
inline ssize_t write(int fd, const void* buffer, std::size_t size) {
  return ::write(fd, buffer, size);
}

/**
 * @brief `fstat(2)`.
 * @param fd The descriptor.
 * @param info Where the status goes.
 * @return As `fstat`.
 */
inline int fstat(int fd, struct stat* info) {
  return ::fstat(fd, info);
}
#endif

/** @brief This process's id. @return It. */
inline int process_id() noexcept {
  return ::getpid();
}

} // namespace sys

/** @brief A file descriptor, closed when its owner goes, on every path, an exception's included. */
class ScopedFd {
public:
  /**
   * @brief Takes a descriptor.
   * @param fd The descriptor, or -1 for none.
   */
  explicit ScopedFd(int fd = -1) noexcept : fd_(fd) {}

  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;

  /** @brief Closes the descriptor, if any. */
  ~ScopedFd() {
    reset();
  }

  /**
   * @brief The descriptor.
   * @return It, or -1.
   */
  int get() const noexcept {
    return fd_;
  }

  /** @brief Closes the descriptor now. */
  void reset() noexcept {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  /**
   * @brief Closes the descriptor, if any, and takes another.
   * @param fd The descriptor, or -1 for none.
   */
  void reset(int fd) noexcept {
    reset();
    fd_ = fd;
  }

private:
  int fd_;
};

/**
 * @brief `open(2)`, with the descriptor moved above the standard ones: with stdin, stdout or stderr closed, a state
 *   file's descriptor is never taken for an output stream (a reply written to it would land in the file).
 * @param path The file.
 * @param flags The flags; `O_CLOEXEC` is kept.
 * @param mode The mode, when creating.
 * @return The descriptor, or -1 with `errno` set.
 */
inline int open_lifted(const char* path, int flags, mode_t mode = 0) noexcept {
  const int fd = ::open(path, flags, mode);
  if (fd < 0 || fd > STDERR_FILENO) {
    return fd;
  }
  const int lifted = ::fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
  const int error = errno;
  ::close(fd);
  errno = error;
  return lifted;
}

/**
 * @brief Reads a regular file whole through an open descriptor: its size from `fstat`, at most `limit` bytes, read to
 *   that size (a read error or an early end is a failure), and its size read again afterwards, which must not have
 *   changed.
 * @param fd The descriptor, at offset 0.
 * @param limit The largest size accepted.
 * @param out Where the bytes go.
 * @return How it ended.
 */
inline FileRead read_whole(int fd, std::size_t limit, std::string& out) {
  FileRead read;
  struct stat before{};
  if (sys::fstat(fd, &before) != 0) {
    read.status_ = FileRead::Status::FAILED;
    read.error_ = errno;
    return read;
  }
  if (!S_ISREG(before.st_mode)) {
    read.status_ = FileRead::Status::NOT_REGULAR;
    return read;
  }
  if (before.st_size < 0 || static_cast<unsigned long long>(before.st_size) > limit) {
    read.status_ = FileRead::Status::TOO_LARGE;
    return read;
  }
  const auto size = static_cast<std::size_t>(before.st_size);
  out.assign(size, '\0');
  std::size_t done = 0;
  while (done < size) {
    const auto n = sys::read(fd, &out[done], size - done);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      read.status_ = FileRead::Status::FAILED;
      read.error_ = errno;
      return read;
    }
    if (n == 0) {
      read.status_ = FileRead::Status::SHORT;
      return read;
    }
    done += static_cast<std::size_t>(n);
  }
  struct stat after{};
  if (sys::fstat(fd, &after) != 0) {
    read.status_ = FileRead::Status::FAILED;
    read.error_ = errno;
    return read;
  }
  if (after.st_size != before.st_size) {
    read.status_ = FileRead::Status::CHANGED;
  }
  return read;
}

/**
 * @brief Writes bytes whole to a descriptor, again after `EINTR` and after a short write; a write of zero bytes is a
 *   failure (`EIO`), so a descriptor that takes nothing never loops.
 * @param fd The descriptor.
 * @param data The bytes.
 * @param size How many.
 * @param written Set to how many were written, whatever the outcome.
 * @return 0, or the error number.
 */
inline int write_whole(int fd, const char* data, std::size_t size, std::size_t& written) noexcept {
  written = 0;
  while (written < size) {
    const auto n = sys::write(fd, data + written, size - written);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return errno;
    }
    if (n == 0) {
      return EIO;
    }
    written += static_cast<std::size_t>(n);
  }
  return 0;
}

/**
 * @brief Describes what a path names, from one `lstat`.
 * @param path The path.
 * @return The description, or nothing when its status cannot be read.
 */
inline std::optional<PathFacts> path_facts(const std::filesystem::path& path) {
  struct stat info{};
  if (::lstat(path.c_str(), &info) != 0) {
    return std::nullopt;
  }
  PathFacts facts;
  facts.single_regular_ = S_ISREG(info.st_mode) && info.st_nlink == 1;
  facts.size_ = static_cast<std::uintmax_t>(info.st_size);
  facts.identity_ = {static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino)};
  return facts;
}

/** @brief The calls the account's lock makes: `open_lifted`, and `sys::fstat` for the fault test. */
struct LockCalls {
  /** @brief `open_lifted`. @param path The path. @param flags The flags. @param mode The mode. @return As `open`. */
  static int open(const char* path, int flags, mode_t mode) {
    return open_lifted(path, flags, mode);
  }
  /** @brief `sys::fstat`. @param fd The descriptor. @param info Where the status goes. @return As `fstat`. */
  static int fstat(int fd, struct stat* info) {
    return sys::fstat(fd, info);
  }
};

} // namespace cmdatl
