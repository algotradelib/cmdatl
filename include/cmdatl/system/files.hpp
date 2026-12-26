#pragma once

// Reading and writing the operator's file, the bars and the account's state files, and where
// cmdatl's cache is.

#include "./syscalls.hpp"

#include <algotradelib/src/network/folders.hpp>

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cmdatl {

/**
 * @brief A folder of cmdatl's cache: `cmdatl/<name>` in the user's cache (`network::cache_folder`).
 * @param name The folder's name, such as `drivers`.
 * @return The folder, or nothing.
 */
inline std::optional<std::string> cache_folder(const char* name) {
  return algotradelib::network::cache_folder(std::filesystem::path("cmdatl") / name);
}

/**
 * @brief The folder of the broker access tokens every cmdatl process on one key shares; the library names its files.
 * @return `cache_folder("tokens")`.
 */
inline std::optional<std::string> token_folder() {
  return cache_folder("tokens");
}

using algotradelib::network::make_private_folders;

/**
 * @brief What the operator does after the token store refused: `chmod` only when the reason is that the folder or a
 *   file in it is not private.
 * @param reason The store's reason (the library's fixed text).
 * @param then What follows, such as `starts the run again`.
 * @return The text.
 */
inline std::string token_store_next(const std::string& reason, const std::string& then) {
  const auto folder = token_folder().value_or("the token folder");
  if (reason.find("not private") != std::string::npos) {
    return "the operator makes " + folder + " private (chmod 700 on it, chmod 600 on each file in it), then " + then;
  }
  return "the operator checks " + folder + ", then " + then;
}

/** @brief How reading a whole file ended. */
struct FileRead {
  /** @brief What happened. */
  enum class Status {
    OK,
    NOT_REGULAR,
    TOO_LARGE,
    FAILED,
    SHORT,
    CHANGED,
  };
  /** @brief What happened. */
  Status status_{Status::OK};
  /** @brief The error number, for `FAILED`. */
  int error_{0};

  /**
   * @brief The outcome for a person.
   * @param limit The size limit that applied.
   * @return The text, such as `it is not a regular file`.
   */
  std::string text(std::size_t limit) const {
    switch (status_) {
      case Status::OK:
        return "read";
      case Status::NOT_REGULAR:
        return "it is not a regular file";
      case Status::TOO_LARGE:
        return "it is larger than " + std::to_string(limit) + " bytes";
      case Status::FAILED:
        return std::string("it could not be read: ") + std::strerror(error_);
      case Status::SHORT:
        return "it ended before its size was read";
      case Status::CHANGED:
        return "its size changed while it was read";
    }
    return "unknown";
  }
};

#if !defined(_WIN32)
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

#endif

/**
 * @brief Reads a regular file whole, following a link: its size first, then one read, which must end at that size.
 * @param path The file.
 * @param limit The largest size accepted.
 * @param out Where the bytes go.
 * @return How it ended.
 */
inline FileRead read_whole(const std::filesystem::path& path, std::size_t limit, std::string& out) {
  std::error_code ec;
  const auto status = std::filesystem::status(path, ec);
  if (std::filesystem::exists(status) && !std::filesystem::is_regular_file(status)) {
    return {FileRead::Status::NOT_REGULAR};
  }
  const auto size = std::filesystem::file_size(path, ec);
  if (ec) {
    return {FileRead::Status::FAILED, ec.default_error_condition().value()};
  }
  if (size > limit) {
    return {FileRead::Status::TOO_LARGE};
  }
  errno = 0;
  std::ifstream in(path, std::ios::binary);
  // One byte more than the size, so a file that grew does not match.
  out.resize(static_cast<std::size_t>(size) + 1);
  in.read(out.data(), static_cast<std::streamsize>(out.size()));
  if (!in.is_open() || in.bad()) {
    return {FileRead::Status::FAILED, errno != 0 ? errno : EIO};
  }
  const auto got = static_cast<std::uintmax_t>(in.gcount());
  out.resize(static_cast<std::size_t>(size));
  if (got != size) {
    return {got < size ? FileRead::Status::SHORT : FileRead::Status::CHANGED};
  }
  return {};
}

/**
 * @brief Whether a path, no link followed, is a regular file with one name.
 * @param path The path.
 * @param ec Set when its status cannot be read, also when nothing is there.
 * @return Whether it is.
 */
inline bool single_regular(const std::filesystem::path& path, std::error_code& ec) noexcept {
  return std::filesystem::is_regular_file(sys::symlink_status(path, ec)) &&
    std::filesystem::hard_link_count(path, ec) == 1;
}

/**
 * @brief `read_whole` for a file of the account's folder: a link or a file with a second name is `NOT_REGULAR`.
 * @param path The file.
 * @param limit The largest size accepted.
 * @param out Where the bytes go.
 * @return How it ended; `FAILED` with `ENOENT` when there is none.
 */
inline FileRead read_state_file(const std::filesystem::path& path, std::size_t limit, std::string& out) {
  std::error_code ec;
  if (!single_regular(path, ec)) {
    return {ec ? FileRead::Status::FAILED : FileRead::Status::NOT_REGULAR, ec.default_error_condition().value()};
  }
  return read_whole(path, limit, out);
}

} // namespace cmdatl
