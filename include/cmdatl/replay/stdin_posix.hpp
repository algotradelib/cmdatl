#pragma once

// Reading standard input on macOS and Linux, included by stdin.hpp.

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace cmdatl {
namespace replay {

/**
 * @brief Reads what has arrived on a descriptor, waiting at most 100 ms.
 * @param fd The descriptor.
 * @param buffer Where the bytes go.
 * @param size How many at most.
 * @return What came.
 */
inline Arrived read_arrived(int fd, char* buffer, std::size_t size) {
  pollfd ready{fd, POLLIN, 0};
  const int got = ::poll(&ready, 1, 100);
  if (got == 0 || (got < 0 && errno == EINTR)) {
    return {};
  }
  // macOS answers POLLNVAL for a device it cannot poll (`< /dev/null`): only a closed descriptor is broken.
  if (got < 0 || ((ready.revents & POLLNVAL) != 0 && ::fcntl(fd, F_GETFD) < 0)) {
    return {std::nullopt, got < 0 ? std::strerror(errno) : "standard input is not open"};
  }
  const auto n = ::read(fd, buffer, size);
  if (n < 0) {
    return errno == EINTR || errno == EAGAIN ? Arrived{} : Arrived{std::nullopt, std::strerror(errno)};
  }
  return {static_cast<std::size_t>(n)};
}

} // namespace replay
} // namespace cmdatl
