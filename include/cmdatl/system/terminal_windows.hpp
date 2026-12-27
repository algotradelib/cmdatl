#pragma once

// The terminal on Windows, included by terminal.hpp: cmdatl reads no typed answer there yet, so every read fails.

#include <io.h>

namespace cmdatl {
namespace sys {

/**
 * @brief Whether a descriptor is a terminal.
 * @param fd The descriptor.
 * @return Whether it is.
 */
inline bool is_terminal(int fd) {
  return ::_isatty(fd) != 0;
}

/**
 * @brief Discards nothing.
 * @param fd The descriptor.
 */
inline void discard_input(int fd) {
  (void)fd;
}

/**
 * @brief Reads nothing.
 * @param fd The descriptor.
 * @param whole Whether to read to the end of input instead of to a line break.
 * @return `FAILED`.
 */
inline LineRead read_input(int fd, bool whole) {
  (void)fd;
  (void)whole;
  return {};
}

/**
 * @brief Writes the prompt, and reads nothing.
 * @param fd The terminal.
 * @param prompts Where the prompt goes (stderr).
 * @param prompt The prompt.
 * @param hidden Whether to read with echo off (a secret).
 * @return `FAILED`.
 */
inline LineRead ask(int fd, std::ostream& prompts, const std::string& prompt, bool hidden) {
  (void)fd;
  (void)hidden;
  prompts << prompt << std::flush;
  return {};
}

} // namespace sys
} // namespace cmdatl
