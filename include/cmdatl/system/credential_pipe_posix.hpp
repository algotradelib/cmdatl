#pragma once

// Handing logins to a driver on macOS and Linux, included by credential_pipe.hpp.

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>

namespace cmdatl {
namespace sys {

/**
 * @brief Writes a payload into a new pipe and leaves its read end at `CREDENTIAL_FD`, open across an exec; the write end
 *   is closed, so the reader sees the end of the payload.
 * @param payload The payload, at most `CREDENTIAL_PAYLOAD_MAX` bytes.
 * @return 0, or the error number (nothing is left open on failure).
 */
inline int stage_credentials(const std::string& payload) {
  if (payload.size() > CREDENTIAL_PAYLOAD_MAX) {
    return EMSGSIZE;
  }
  int fds[2];
  if (::pipe(fds) != 0) {
    return errno;
  }
  const auto fail = [&fds](int error) {
    ::close(fds[0]);
    if (fds[1] >= 0) {
      ::close(fds[1]);
    }
    return error;
  };
  // Nothing reads yet: a full pipe is an error, not a wait.
  if (::fcntl(fds[1], F_SETFL, O_NONBLOCK) != 0) {
    return fail(errno);
  }
  std::size_t written = 0;
  while (written < payload.size()) {
    const auto n = ::write(fds[1], payload.data() + written, payload.size() - written);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return fail(n < 0 ? errno : EIO);
    }
    written += static_cast<std::size_t>(n);
  }
  ::close(fds[1]);
  fds[1] = -1;
  if (fds[0] != CREDENTIAL_FD) {
    if (::dup2(fds[0], CREDENTIAL_FD) < 0) {
      return fail(errno);
    }
    ::close(fds[0]);
    fds[0] = CREDENTIAL_FD;
  }
  const int flags = ::fcntl(CREDENTIAL_FD, F_GETFD);
  if (flags < 0 || ::fcntl(CREDENTIAL_FD, F_SETFD, flags & ~FD_CLOEXEC) != 0) {
    return fail(errno);
  }
  return 0;
}

/**
 * @brief Reads the payload from `CREDENTIAL_FD` to its end, then closes the descriptor.
 * @return The payload, or nothing when the descriptor is not open, is not a pipe, or holds more than
 *   `CREDENTIAL_PAYLOAD_MAX`.
 */
inline std::optional<std::string> read_staged_credentials() {
  struct stat info{};
  if (::fstat(CREDENTIAL_FD, &info) != 0) {
    return std::nullopt;
  }
  if (!S_ISFIFO(info.st_mode)) {
    // Whatever else sits at descriptor 3 is not the logins: closed, so the strategy never inherits it either.
    ::close(CREDENTIAL_FD);
    return std::nullopt;
  }
  std::string payload;
  char buffer[4096];
  bool ok = true;
  for (;;) {
    const auto n = ::read(CREDENTIAL_FD, buffer, sizeof(buffer));
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n < 0) {
      ok = false;
      break;
    }
    if (n == 0) {
      break;
    }
    payload.append(buffer, static_cast<std::size_t>(n));
    if (payload.size() > CREDENTIAL_PAYLOAD_MAX) {
      ok = false;
      break;
    }
  }
  ::close(CREDENTIAL_FD);
  if (!ok) {
    return std::nullopt;
  }
  return payload;
}

} // namespace sys

/**
 * @brief A login written into a pipe whose read end this holds, on a descriptor above 3 closed on exec; the child gets
 *   it as descriptor 3 (`run_child`), and this process's own descriptor 3 is never touched. Closed when its owner
 *   goes, on every path.
 */
class StagedLogin {
public:
  StagedLogin() = default;
  StagedLogin(const StagedLogin&) = delete;
  StagedLogin& operator=(const StagedLogin&) = delete;

  /** @brief Closes the read end. */
  ~StagedLogin() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }

  /**
   * @brief Writes the framed login into a new pipe and keeps its read end.
   * @param document The login.
   * @return 0, or the error number.
   */
  int stage(const std::string& document) {
    const auto payload = sys::frame_credentials({document});
    if (!payload) {
      return EMSGSIZE;
    }
    int ends[2] = {-1, -1};
    if (::pipe(ends) != 0) {
      return errno;
    }
    // Above 3, so mapping it onto 3 in the child is never a no-op that leaves it closed on exec.
    fd_ = ::fcntl(ends[0], F_DUPFD_CLOEXEC, 4);
    const int lifted = errno;
    ::close(ends[0]);
    if (fd_ < 0) {
      ::close(ends[1]);
      return lifted;
    }
    std::size_t written = 0;
    // As above: a full pipe is an error.
    const int error = ::fcntl(ends[1], F_SETFL, O_NONBLOCK) != 0 ?
      errno :
      write_whole(ends[1], payload->data(), payload->size(), written);
    ::close(ends[1]);
    return error;
  }

  /**
   * @brief The read end.
   * @return The descriptor, or -1 before `stage`.
   */
  int for_child() const noexcept {
    return fd_;
  }

private:
  int fd_{-1};
};

/**
 * @brief Runs a run's driver in cmdatl's place, with the logins on descriptor 3; it returns only when it failed.
 * @param argv The driver (a path) and its arguments.
 * @param environment Its environment, as `NAME=VALUE` entries.
 * @param logins The broker's logins, or null for a mock run.
 * @return Why it did not start.
 */
inline DriverFailure become_driver(
  const std::vector<std::string>& argv, const std::vector<std::string>& environment,
  const std::vector<std::string>* logins
) {
  std::vector<char*> args;
  for (const auto& arg : argv) {
    args.push_back(const_cast<char*>(arg.c_str()));
  }
  args.push_back(nullptr);
  std::vector<char*> envp;
  for (const auto& entry : environment) {
    envp.push_back(const_cast<char*>(entry.c_str()));
  }
  envp.push_back(nullptr);
  // The stops are blocked from the last check through the exec: one arriving in between stays pending, and the
  // driver receives it once it has noted its own handlers (`handle_signals` unblocks them).
  const sigset_t stops = stop_signals();
  sigset_t before;
  ::sigprocmask(SIG_BLOCK, &stops, &before);
  if (interrupted()) {
    ::sigprocmask(SIG_SETMASK, &before, nullptr);
    return {DriverFailure::Kind::INTERRUPTED};
  }
  // A broker's logins on descriptor 3, staged last so no build child inherited them.
  if (logins != nullptr) {
    const auto payload = sys::frame_credentials(*logins);
    const int staged = payload ? sys::stage_credentials(*payload) : EMSGSIZE;
    if (staged != 0) {
      ::sigprocmask(SIG_SETMASK, &before, nullptr);
      return {DriverFailure::Kind::NOT_HANDED, std::strerror(staged), true};
    }
  }
  ::execve(args.front(), args.data(), envp.data());
  const int error = errno;
  if (logins != nullptr) {
    ::close(sys::CREDENTIAL_FD);
  }
  ::sigprocmask(SIG_SETMASK, &before, nullptr);
  return {DriverFailure::Kind::NOT_STARTED, std::strerror(error), true};
}

} // namespace cmdatl
