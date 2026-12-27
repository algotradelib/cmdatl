#pragma once

// Reading standard input on Windows, included by stdin.hpp.

#include <io.h>

namespace cmdatl {
namespace replay {

/**
 * @brief Reads what has arrived on a descriptor, waiting until something has.
 * @param fd The descriptor.
 * @param buffer Where the bytes go.
 * @param size How many at most.
 * @return What came.
 */
inline Arrived read_arrived(int fd, char* buffer, std::size_t size) {
  const auto n = ::_read(fd, buffer, static_cast<unsigned>(size));
  if (n < 0) {
    return {std::nullopt, std::strerror(errno)};
  }
  return {static_cast<std::size_t>(n)};
}

} // namespace replay
} // namespace cmdatl
