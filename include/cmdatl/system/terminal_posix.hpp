#pragma once

// The terminal on macOS and Linux, included by terminal.hpp.

#include <poll.h>
#include <termios.h>
#include <unistd.h>

namespace cmdatl {
namespace sys {

/**
 * @brief Whether a descriptor is a terminal.
 * @param fd The descriptor.
 * @return Whether it is.
 */
inline bool is_terminal(int fd) {
  return ::isatty(fd) != 0;
}

/**
 * @brief Turns a terminal's echo off for its lifetime and restores the whole terminal state when it ends, on every
 *   path out (return, exception, interruption).
 */
class EchoOff {
public:
  /**
   * @brief Saves the terminal's state and turns echo off (the line break still echoes).
   * @param fd The terminal.
   */
  explicit EchoOff(int fd) : fd_(fd) {
    if (::tcgetattr(fd_, &saved_) != 0) {
      return;
    }
    termios quiet = saved_;
    quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
    quiet.c_lflag |= ECHONL;
    if (::tcsetattr(fd_, TCSANOW, &quiet) != 0) {
      return;
    }
    termios now{};
    // tcsetattr succeeds when any one change applies, so the result is read back.
    on_ = ::tcgetattr(fd_, &now) == 0 && (now.c_lflag & ECHO) == 0;
    restore_ = true;
  }

  EchoOff(const EchoOff&) = delete;
  EchoOff& operator=(const EchoOff&) = delete;

  /** @brief Restores the saved state, again if a signal interrupts the call. */
  ~EchoOff() {
    if (restore_) {
      while (::tcsetattr(fd_, TCSANOW, &saved_) != 0 && errno == EINTR) {
      }
    }
  }

  /**
   * @brief Whether echo is off.
   * @return Whether it is.
   */
  bool on() const noexcept {
    return on_;
  }

private:
  int fd_;
  termios saved_{};
  bool on_{false};
  bool restore_{false};
};

/**
 * @brief Discards what is typed and not yet read on a terminal, so an answer cut short (a secret half typed when a
 *   signal arrives) is not left for the shell to read and show.
 * @param fd The descriptor; nothing happens unless it is a terminal.
 */
inline void discard_input(int fd) {
  if (::isatty(fd) != 0) {
    while (::tcflush(fd, TCIFLUSH) != 0 && errno == EINTR) {
    }
  }
}

/**
 * @brief Reads up to a line break or the end of input, a byte at a time, waking every 100 ms to check for SIGINT,
 *   SIGTERM or SIGHUP, so a signal that arrives just before the read cannot leave it waiting.
 * @param fd The descriptor.
 * @param whole Whether to read to the end of input instead of to a line break.
 * @return The read; on a terminal, an interrupted or failed read discards what was typed and not read.
 */
inline LineRead read_input(int fd, bool whole) {
  LineRead result;
  struct Discard {
    int fd_;
    const LineRead& result_;
    ~Discard() {
      if (result_.status_ == ReadStatus::INTERRUPTED || result_.status_ == ReadStatus::FAILED) {
        discard_input(fd_);
      }
    }
  } discard{fd, result};
  std::string text;
  for (;;) {
    if (interrupted()) {
      result.status_ = ReadStatus::INTERRUPTED;
      return result;
    }
    pollfd ready{fd, POLLIN, 0};
    const int polled = ::poll(&ready, 1, 100);
    if (polled < 0) {
      if (errno == EINTR) {
        continue;
      }
      return result;
    }
    if (polled == 0) {
      continue;
    }
    char byte = 0;
    const auto got = ::read(fd, &byte, 1);
    if (got < 0) {
      if (errno == EINTR || errno == EAGAIN) {
        continue;
      }
      return result;
    }
    if (got == 0) {
      if (whole) {
        result.status_ = ReadStatus::OK;
        result.text_ = std::move(text);
      } else {
        result.status_ = ReadStatus::END;
      }
      return result;
    }
    if (!whole && byte == '\n') {
      if (!text.empty() && text.back() == '\r') {
        text.pop_back();
      }
      result.status_ = ReadStatus::OK;
      result.text_ = std::move(text);
      return result;
    }
    if (text.size() >= INPUT_LIMIT) {
      return result;
    }
    text.push_back(byte);
  }
}

/**
 * @brief Asks for one line: writes the prompt, then reads the answer.
 * @param fd The terminal.
 * @param prompts Where the prompt goes (stderr).
 * @param prompt The prompt.
 * @param hidden Whether to read with echo off (a secret); the secret is not read if echo stays on.
 * @return The read.
 */
inline LineRead ask(int fd, std::ostream& prompts, const std::string& prompt, bool hidden) {
  if (!hidden) {
    prompts << prompt << std::flush;
    return read_input(fd, false);
  }
  // Echo goes off before the prompt shows, so an answer typed as soon as it appears is not echoed.
  const EchoOff quiet(fd);
  prompts << prompt << std::flush;
  if (!quiet.on()) {
    prompts << "\n";
    discard_input(fd);
    return {};
  }
  return read_input(fd, false);
}

} // namespace sys
} // namespace cmdatl
