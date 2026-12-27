#pragma once

#include "./files.hpp"

#include <algotradelib/src/runner/signal_stop.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cmdatl {

/**
 * @brief An environment variable's value, or nothing when it is unset or empty.
 * @param name The variable.
 * @return The value.
 */
inline std::optional<std::string> variable(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr || *value == '\0') {
    return std::nullopt;
  }
  return std::string(value);
}

/** @brief Set to 1 by SIGINT, SIGTERM or SIGHUP, once `handle_signals` has installed the handlers. */
inline volatile std::sig_atomic_t interruption = 0;

/**
 * @brief The handler of SIGINT, SIGTERM and SIGHUP (Ctrl-C and Ctrl-Break on Windows): it only notes the signal; the
 *   loop waiting on a child reads the note.
 * @param sig The signal.
 */
inline void note_interruption(int sig) {
  interruption = 1;
  algotradelib::runner::keep_handler(sig, note_interruption);
}

/**
 * @brief Whether SIGINT, SIGTERM or SIGHUP has arrived.
 * @return Whether one has.
 */
inline bool interrupted() noexcept {
  return interruption != 0;
}

/** @brief How a child run by `run_child` ended. */
struct ChildResult {
  /** @brief What happened. */
  enum class Kind {
    NOT_STARTED,
    IO_FAILED,
    INTERRUPTED,
    FINISHED,
  };
  /** @brief What happened. */
  Kind kind_{Kind::NOT_STARTED};
  /** @brief When it did not start or its output was lost: the system's message. */
  std::string error_;
  /** @brief When it finished: whether a signal ended it, `code_` then being the signal. */
  bool signaled_{false};
  /** @brief When it finished: its exit code, or the signal that ended it. */
  int code_{0};
  /** @brief Everything it wrote on stdout. */
  std::string stdout_;
  /** @brief The last lines it wrote on stderr, oldest first. */
  std::deque<std::string> stderr_tail_;
};

/** @brief The most stderr lines a `ChildResult` keeps. */
inline constexpr std::size_t STDERR_TAIL_LINES = 20;
/** @brief The most stderr bytes a `ChildResult` keeps. */
inline constexpr std::size_t STDERR_TAIL_BYTES = 8192;
/** @brief The longest stderr line handed on whole; a longer one is handed on in pieces of this size. */
inline constexpr std::size_t STDERR_LINE_BYTES = 8192;
/** @brief The longest stdout line handed to a line callback; a longer one fails the run. */
inline constexpr std::size_t STDOUT_LINE_BYTES = std::size_t{1} << 20;
/** @brief How long the loop waiting on a child sleeps at most before it looks at the interruption note again. */
inline constexpr int CHILD_POLL_MS = 100;
/** @brief How long a child's group has, after SIGTERM, or after its leader ended, before it is killed. */
inline constexpr std::chrono::milliseconds CHILD_GRACE{2000};
/** @brief How long the output of a killed group is still read before cmdatl stops waiting for its end. */
inline constexpr std::chrono::milliseconds CHILD_KILLED_WAIT{1000};

/** @brief What a child run by `run_child` reads on stdin. */
enum class ChildInput {
  /** @brief `/dev/null`. */
  NUL,
  /** @brief This process's own stdin (`bars.source = stdin`); never a terminal, which would stop the child's group. */
  INHERITED,
};

} // namespace cmdatl

#if defined(_WIN32)
#include "./process_windows.hpp"
#else
#include "./process_posix.hpp"
#endif

namespace cmdatl {

/**
 * @brief The first executable file of this name on `PATH`.
 * @param name The program's name.
 * @return Its path, or nothing.
 */
inline std::optional<std::string> find_on_path(const std::string& name) {
  const auto path = variable("PATH");
  if (!path) {
    return std::nullopt;
  }
  const auto files = program_files(name);
  std::string dir;
  for (std::size_t start = 0; start <= path->size();) {
    const auto end = path->find(PATH_SEPARATOR, start);
    dir = path->substr(start, end == std::string::npos ? std::string::npos : end - start);
    for (const auto& file : files) {
      const auto candidate = std::filesystem::path(dir.empty() ? "." : dir) / file;
      std::error_code ec;
      if (std::filesystem::is_regular_file(candidate, ec) && can_run(candidate)) {
        return candidate.string();
      }
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  return std::nullopt;
}

/**
 * @brief Runs a program with arguments, no shell, and returns what it printed on stdout.
 *
 * Only for short probes such as `atlc --version`: a failure to run, a failing exit and an interruption read alike
 * (the caller checks `interrupted()`). Never use it for a command whose outcome must be known (a send).
 *
 * @param argv The program (a path) and its arguments.
 * @return The output, or nothing when it could not run, was interrupted or exited with an error.
 */
inline std::optional<std::string> capture(const std::vector<std::string>& argv) {
  auto result = run_child(argv, [](const std::string&) {});
  if (result.kind_ != ChildResult::Kind::FINISHED || result.signaled_ || result.code_ != 0) {
    return std::nullopt;
  }
  return std::move(result.stdout_);
}

} // namespace cmdatl
