#pragma once

// Handing logins to a driver on Windows, included by credential_pipe.hpp.

#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>

#include <system_error>

namespace cmdatl {
namespace sys {

/** @brief Reads the payload from stdin, a pipe on Windows, to its end, then closes it. @return As elsewhere. */
inline std::optional<std::string> read_staged_credentials() {
  struct stat info{};
  if (::fstat(::_fileno(stdin), &info) != 0 || (info.st_mode & _S_IFMT) != _S_IFIFO) {
    return std::nullopt;
  }
  ::_setmode(::_fileno(stdin), _O_BINARY);
  std::string payload(CREDENTIAL_PAYLOAD_MAX + 1, '\0');
  payload.resize(std::fread(payload.data(), 1, payload.size(), stdin));
  const bool whole = std::ferror(stdin) == 0 && payload.size() <= CREDENTIAL_PAYLOAD_MAX;
  std::fclose(stdin);
  return whole ? std::optional<std::string>(std::move(payload)) : std::nullopt;
}

} // namespace sys

/** @brief A login framed for the pipe `run_child` makes. */
class StagedLogin {
public:
  /** @brief Frames the login. @param document It. @return 0, or the error number. */
  int stage(const std::string& document) {
    auto payload = sys::frame_credentials({document});
    if (!payload) {
      return EMSGSIZE;
    }
    login_ = std::move(*payload);
    return 0;
  }
  /** @brief The framed login. @return It, or empty before `stage`. */
  const std::string& for_child() const noexcept {
    return login_;
  }

private:
  std::string login_;
};

/**
 * @brief Runs a run's driver in cmdatl's place, with the logins on its stdin; it returns only when it failed.
 * @param argv The driver (a path) and its arguments.
 * @param environment Its environment, as `NAME=VALUE` entries.
 * @param logins The broker's logins, or null for a mock run.
 * @return Why it did not start.
 */
inline DriverFailure become_driver(
  const std::vector<std::string>& argv, const std::vector<std::string>& environment,
  const std::vector<std::string>* logins
) {
  const auto payload = logins != nullptr ? sys::frame_credentials(*logins) : std::string();
  if (!payload) {
    return {DriverFailure::Kind::NOT_HANDED, "they are too long", false};
  }
  const auto error = run_in_place(argv, environment, *payload);
  if (error == ERROR_CANCELLED) {
    return {DriverFailure::Kind::INTERRUPTED};
  }
  return {DriverFailure::Kind::NOT_STARTED, std::system_category().message(static_cast<int>(error)), true};
}

} // namespace cmdatl
