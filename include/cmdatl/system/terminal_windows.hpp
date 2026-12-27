#pragma once

// The terminal on Windows, included by terminal.hpp.

#include <io.h>

namespace cmdatl {
namespace sys {

/**
 * @brief The console behind a descriptor.
 * @param fd The descriptor.
 * @return Its handle, or null for a file, a pipe or `NUL`.
 */
inline HANDLE console_of(int fd) {
  const auto handle = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
  DWORD mode = 0;
  return ::GetConsoleMode(handle, &mode) ? handle : nullptr;
}

/**
 * @brief Whether a descriptor is a terminal.
 * @param fd The descriptor.
 * @return Whether it is.
 */
inline bool is_terminal(int fd) {
  return console_of(fd) != nullptr;
}

/** @brief Turns a console's echo off for its lifetime and restores its mode when it ends, on every path out. */
class EchoOff {
public:
  /**
   * @brief Saves the console's mode and turns echo off.
   * @param console The console, or null.
   */
  explicit EchoOff(HANDLE console) : console_(console) {
    DWORD now = 0;
    restore_ = ::GetConsoleMode(console_, &saved_) && ::SetConsoleMode(console_, saved_ & ~DWORD{ENABLE_ECHO_INPUT});
    on_ = restore_ && ::GetConsoleMode(console_, &now) && (now & ENABLE_ECHO_INPUT) == 0;
  }

  EchoOff(const EchoOff&) = delete;
  EchoOff& operator=(const EchoOff&) = delete;

  /** @brief Restores the saved mode. */
  ~EchoOff() {
    if (restore_) {
      ::SetConsoleMode(console_, saved_);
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
  HANDLE console_;
  DWORD saved_{0};
  bool on_{false};
  bool restore_{false};
};

/**
 * @brief Discards what is typed and not yet read on a terminal.
 * @param fd The descriptor; nothing happens unless it is a terminal.
 */
inline void discard_input(int fd) {
  if (const HANDLE console = console_of(fd)) {
    ::FlushConsoleInputBuffer(console);
  }
}

/**
 * @brief Reads one line typed on a console.
 * @param console The console.
 * @return The read, its text in UTF-8 with the line break; `END` for a line that starts with Ctrl-Z.
 */
inline LineRead read_typed_line(HANDLE console) {
  std::wstring line;
  while (line.empty() || line.back() != L'\n') {
    wchar_t typed[1024];
    DWORD count = 0;
    ::SetLastError(0);
    const bool read = ::ReadConsoleW(console, typed, 1024, &count, nullptr) != 0;
    // Ctrl-C ends the read with this error, before its handler has run.
    if (::GetLastError() == ERROR_OPERATION_ABORTED || interrupted()) {
      return {ReadStatus::INTERRUPTED, {}};
    }
    if (!read || count == 0 || line.size() + count > INPUT_LIMIT) {
      return {};
    }
    line.append(typed, count);
  }
  if (line.front() == L'\x1a') {
    return {ReadStatus::END, {}};
  }
  const int length = static_cast<int>(line.size());
  std::string text(line.size() * 3, '\0');
  const int size = ::WideCharToMultiByte(
    CP_UTF8, 0, line.data(), length, text.data(), static_cast<int>(text.size()), nullptr, nullptr
  );
  text.resize(static_cast<std::size_t>(size));
  return {ReadStatus::OK, std::move(text)};
}

/**
 * @brief Reads up to a line break or the end of input: a console's typed lines, a file or a pipe a byte at a time.
 * @param fd The descriptor.
 * @param whole Whether to read to the end of input instead of to a line break.
 * @return The read; on a terminal, an interrupted or failed read discards what was typed and not read.
 */
inline LineRead read_input(int fd, bool whole) {
  const HANDLE console = console_of(fd);
  std::string text;
  while (true) {
    LineRead next;
    if (interrupted()) {
      next.status_ = ReadStatus::INTERRUPTED;
    } else if (console != nullptr) {
      next = read_typed_line(console);
    } else {
      char byte = 0;
      const int got = ::_read(fd, &byte, 1);
      if (got >= 0) {
        next.status_ = got == 0 ? ReadStatus::END : ReadStatus::OK;
        next.text_.assign(&byte, static_cast<std::size_t>(got));
      }
    }
    text += next.text_;
    if (text.size() > INPUT_LIMIT) {
      next.status_ = ReadStatus::FAILED;
    }
    if (next.status_ == ReadStatus::INTERRUPTED || next.status_ == ReadStatus::FAILED) {
      discard_input(fd);
      return {next.status_, {}};
    }
    if (next.status_ == ReadStatus::END) {
      return whole ? LineRead{ReadStatus::OK, std::move(text)} : LineRead{ReadStatus::END, {}};
    }
    if (!whole && text.back() == '\n') {
      text.erase(text.find_last_not_of("\r\n") + 1);
      return {ReadStatus::OK, std::move(text)};
    }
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
  const EchoOff quiet(console_of(fd));
  prompts << prompt << std::flush;
  LineRead answer;
  if (quiet.on()) {
    answer = read_input(fd, false);
  } else {
    discard_input(fd);
  }
  // The line break typed was not echoed either.
  prompts << "\n" << std::flush;
  return answer;
}

} // namespace sys
} // namespace cmdatl
