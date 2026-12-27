#pragma once

// A run's events and its reply, both on stdout.
//
// One JSON object per line (the journal is the authority; the events describe the run). The reply is the last line,
// always with `env`, `run`, `result` and `exit`; an event always has `event`. Every write, stderr's included, goes
// through `write_line`, so once a stop is noted no reader that stopped reading can hold the run.

#include "../core/errors.hpp"
#include "../core/reply.hpp"
#include "../core/time.hpp"
#include "../system/files.hpp"
#include "../system/process.hpp"
#include "../system/syscalls.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>

namespace cmdatl {
namespace driver {

namespace json = boost::json;

/** @brief The events' format. */
inline constexpr int EVENT_FORMAT = 1;

/**
 * @brief An instant as a run writes it: KST with `+09:00`.
 * @param at The instant.
 * @return The text.
 */
inline std::string at_text(std::chrono::system_clock::time_point at) {
  return kst_iso(at);
}

/**
 * @brief The `next` the catalog gives a code.
 * @param code The code.
 * @return The text, or empty.
 */
inline std::string next_of(const std::string& code) {
  for (const auto& entry : error_catalog()) {
    if (entry.code_ == code) {
      return entry.next_;
    }
  }
  return {};
}

/** @brief Whether the last line given up on was cut part-way, so the next one starts on a fresh line. */
inline bool& line_cut() noexcept {
  static bool cut = false;
  return cut;
}

/**
 * @brief Writes a line whole, waiting while the reader is slow; once a stop is noted, a write that cannot go ahead
 *   within a second fails instead, so a reader that stopped reading never keeps a stopped run from withdrawing
 *   (`write_or_stop`).
 * @param line The line.
 * @param out Where: stdout by default.
 * @return Whether it was written whole.
 */
inline bool write_line(const std::string& line, std::FILE* out = stdout) noexcept {
  std::size_t written = 0;
  if (write_or_stop(line, out, written)) {
    return true;
  }
  if (written > 0 && out == stdout) {
    line_cut() = true;
  }
  return false;
}

/** @brief The run's events on stdout; a line that cannot be written is remembered, and the run withdraws. */
class EventLog {
public:
  /**
   * @brief Whether every line so far was written whole.
   * @return Whether it was.
   */
  bool ok() const noexcept {
    return !failed_;
  }

  /**
   * @brief Writes one event.
   * @param event The event.
   * @return Whether it was written whole.
   */
  bool write(const json::object& event) {
    if (failed_) {
      return false;
    }
    if (!write_line(json::serialize(event) + "\n")) {
      failed_ = true;
    }
    return !failed_;
  }

private:
  bool failed_{false};
};

/**
 * @brief Writes the reply on stdout in one write, always with `exit` and `result`.
 * @param body The reply's body, with `env` and `run`.
 * @param exit The exit.
 * @return The exit, as an int.
 */
inline int write_run_reply(json::object body, Exit exit) {
  body["exit"] = static_cast<int>(exit);
  if (!body.contains("result")) {
    body["result"] = exit == Exit::OK ?
      "ended" :
      exit == Exit::REFUSED ?
      "refused" :
      exit == Exit::UNKNOWN ?
      "unknown" :
      "failed";
  }
  // After an event cut part-way, the reply still starts its own line.
  (void)write_line((line_cut() ? "\n" : "") + json::serialize(body) + "\n");
  return static_cast<int>(exit);
}

/**
 * @brief A refusal or failure as the run's reply.
 * @param base The fields every reply carries (`env`, `run`).
 * @param exit The exit.
 * @param code The code.
 * @param message What happened.
 * @param next What to do; the catalog's when empty.
 * @param extra The refusal's own fields.
 * @return The exit, as an int.
 */
inline int run_error(
  const json::object& base, Exit exit, const std::string& code, const std::string& message, std::string next = "",
  json::object extra = {}
) {
  json::object body = base;
  if (next.empty()) {
    next = next_of(code);
  }
  body["error"] = json::object{{"code", code}, {"message", message}, {"next", next}};
  for (const auto& [key, value] : extra) {
    body[key] = value;
  }
  return write_run_reply(std::move(body), exit);
}

/**
 * @brief A command's reply (a refusal) as the run's reply: its error and fields under the run's base.
 * @param base The fields every reply carries.
 * @param reply The reply.
 * @return The exit, as an int.
 */
inline int relay(const json::object& base, const Reply& reply) {
  json::object body = base;
  for (const auto& [key, value] : reply.body_) {
    body[key] = value;
  }
  return write_run_reply(std::move(body), reply.exit_);
}

} // namespace driver
} // namespace cmdatl
