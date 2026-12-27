#pragma once

// Credentials handed from `cmdatl run` to the driver it becomes, on a pipe at descriptor 3, never on the command line
// or in the environment (both readable by other processes of the same user).
//
// `cmdatl` reads the logins from the system's store (whose access list names `cmdatl`, not the driver, a new binary
// per program shape), writes them here, closes the write end and `execve`s the driver; the driver reads descriptor 3 to
// its end and closes it. The payload is bounded below a pipe's buffer, so the write before the exec never blocks.
// On Windows the pipe is the driver's stdin, written once the driver has started.
//
// Framing: for each document, its length in decimal and a newline, then its bytes. An empty document (length 0) is
// "none". The reader refuses anything else and never repeats what it read.

#include "./files.hpp"
#include "./process.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cmdatl {
namespace sys {

/** @brief The descriptor the driver reads its credentials from. */
inline constexpr int CREDENTIAL_FD = 3;

/** @brief The most a payload may hold: under the smallest pipe buffer (macOS 16 KiB), so one write completes. */
inline constexpr std::size_t CREDENTIAL_PAYLOAD_MAX = 15 * 1024;

/**
 * @brief Frames documents for the pipe.
 * @param documents The documents, in the order the reader expects; an empty one means none.
 * @return The payload, or nothing when it would exceed `CREDENTIAL_PAYLOAD_MAX`.
 */
inline std::optional<std::string> frame_credentials(const std::vector<std::string>& documents) {
  std::string payload;
  for (const auto& document : documents) {
    payload += std::to_string(document.size());
    payload += '\n';
    payload += document;
  }
  if (payload.size() > CREDENTIAL_PAYLOAD_MAX) {
    return std::nullopt;
  }
  return payload;
}

/**
 * @brief Reads framed documents from a payload.
 * @param payload The bytes read.
 * @param count How many documents the payload must hold, no more and no fewer.
 * @return The documents, or nothing when the payload is malformed or truncated.
 */
inline std::optional<std::vector<std::string>> unframe_credentials(const std::string& payload, std::size_t count) {
  std::vector<std::string> documents;
  std::size_t at = 0;
  while (documents.size() < count) {
    const auto end = payload.find('\n', at);
    if (end == std::string::npos || end == at || end - at > 5) {
      return std::nullopt;
    }
    std::size_t length = 0;
    for (std::size_t i = at; i < end; ++i) {
      if (payload[i] < '0' || payload[i] > '9') {
        return std::nullopt;
      }
      length = length * 10 + static_cast<std::size_t>(payload[i] - '0');
    }
    at = end + 1;
    if (length > payload.size() - at) {
      return std::nullopt;
    }
    documents.push_back(payload.substr(at, length));
    at += length;
  }
  if (at != payload.size()) {
    return std::nullopt;
  }
  return documents;
}

} // namespace sys

/** @brief Why a run's driver did not start in cmdatl's place (`become_driver`). */
struct DriverFailure {
  /** @brief What happened. */
  enum class Kind {
    /** @brief A stop arrived first. */
    INTERRUPTED,
    /** @brief The logins could not be handed to it. */
    NOT_HANDED,
    /** @brief The system could not start it. */
    NOT_STARTED,
  };
  /** @brief What happened. */
  Kind kind_;
  /** @brief The system's reason. */
  std::string error_{};
  /** @brief Whether the command may be run again as it is. */
  bool retry_{false};
};

} // namespace cmdatl

#if defined(_WIN32)
#include "./credential_pipe_windows.hpp"
#else
#include "./credential_pipe_posix.hpp"
#endif
