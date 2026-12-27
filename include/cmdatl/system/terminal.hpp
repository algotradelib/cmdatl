#pragma once

#include "./process.hpp"

#include <cerrno>
#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace cmdatl {
namespace sys {

/** @brief How a read from the terminal ended. */
enum class ReadStatus {
  /** @brief A line was read. */
  OK,
  /** @brief The input ended before a line did. */
  END,
  /** @brief SIGINT, SIGTERM or SIGHUP arrived. */
  INTERRUPTED,
  /** @brief The read failed, the line was too long, or echo could not be turned off for a secret. */
  FAILED,
  /** @brief An answer that is not one of the choices. */
  INVALID,
};

/** @brief One line read from the terminal. */
struct LineRead {
  /** @brief How the read ended. */
  ReadStatus status_{ReadStatus::FAILED};
  /** @brief The line, without its line break; empty unless `status_` is `OK`. */
  std::string text_;
};

/** @brief The longest line or document read, in bytes. */
inline constexpr std::size_t INPUT_LIMIT = 65536;

} // namespace sys
} // namespace cmdatl

#if defined(_WIN32)
#include "./terminal_windows.hpp"
#else
#include "./terminal_posix.hpp"
#endif

namespace cmdatl {
namespace sys {

/**
 * @brief Asks for one of several choices by number: lists them, then reads the answer; Enter takes the default.
 * @param fd The terminal.
 * @param prompts Where the list and the prompt go (stderr).
 * @param question The question.
 * @param choices The choices, listed from 1.
 * @param fallback The choice Enter takes, or none.
 * @param chosen Where the chosen index (from 0) goes.
 * @return The read; `OK` with an empty `text_` when a choice was made, `INVALID` for an answer that is not one.
 */
inline LineRead choose(
  int fd, std::ostream& prompts, const std::string& question, const std::vector<std::string>& choices,
  std::optional<std::size_t> fallback, std::size_t& chosen
) {
  prompts << question << "\n";
  for (std::size_t i = 0; i < choices.size(); ++i) {
    prompts << "  " << i + 1 << ") " << choices[i] << (fallback && *fallback == i ? " (default)" : "") << "\n";
  }
  auto answer = ask(fd, prompts, "Choose 1-" + std::to_string(choices.size()) + ": ", false);
  if (answer.status_ != ReadStatus::OK) {
    return answer;
  }
  if (answer.text_.empty() && fallback) {
    chosen = *fallback;
    answer.text_.clear();
    return answer;
  }
  for (std::size_t i = 0; i < choices.size(); ++i) {
    if (answer.text_ == std::to_string(i + 1)) {
      chosen = i;
      answer.text_.clear();
      return answer;
    }
  }
  answer.status_ = ReadStatus::INVALID;
  answer.text_.clear();
  return answer;
}

} // namespace sys
} // namespace cmdatl
