#pragma once

// Processes and signals on macOS and Linux, included by process.hpp.

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;

namespace cmdatl {

/** @brief What separates the directories of `PATH`. */
inline constexpr char PATH_SEPARATOR = ':';

/**
 * @brief The file names a program has.
 * @param name The program's name.
 * @return The names, the first being the one a build gives it.
 */
inline std::vector<std::string> program_files(const std::string& name) {
  return {name};
}

/**
 * @brief Whether a regular file may be run.
 * @param path The file.
 * @return Whether it may.
 */
inline bool can_run(const std::filesystem::path& path) {
  return ::access(path.c_str(), X_OK) == 0;
}

/** @brief This process's environment, as `NAME=VALUE` entries ending with a null pointer. */
inline char** environment_entries() noexcept {
  return environ;
}

/**
 * @brief Removes an environment variable.
 * @param name The variable.
 */
inline void unset_variable(const char* name) {
  ::unsetenv(name);
}

/**
 * @brief A signal's name.
 * @param sig The signal.
 * @return The name, or null when the system has none.
 */
inline const char* signal_name(int sig) {
  return ::strsignal(sig);
}

/**
 * @brief A word in the shell's quotes.
 * @param word The word.
 * @return The quoted word.
 */
inline std::string in_quotes(const std::string& word) {
  std::string out = "'";
  for (const char c : word) {
    out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  }
  return out + "'";
}

/**
 * @brief Finds a program's shared libraries in a folder too; a program built here has their folder in its rpath.
 * @param folder The folder.
 */
inline void add_library_folder(const std::filesystem::path& folder) {
  (void)folder;
}

/** @brief `posix_spawn_file_actions_t`, destroyed when its owner goes if it was initialized. */
class ScopedSpawnActions {
public:
  /** @brief Initializes the actions; `ok()` says whether that worked. */
  ScopedSpawnActions() noexcept : ok_(posix_spawn_file_actions_init(&actions_) == 0) {}

  ScopedSpawnActions(const ScopedSpawnActions&) = delete;
  ScopedSpawnActions& operator=(const ScopedSpawnActions&) = delete;

  /** @brief Destroys the actions, only if they were initialized. */
  ~ScopedSpawnActions() {
    if (ok_) {
      posix_spawn_file_actions_destroy(&actions_);
    }
  }

  /**
   * @brief Whether the actions were initialized.
   * @return Whether they were.
   */
  bool ok() const noexcept {
    return ok_;
  }

  /**
   * @brief The actions.
   * @return A pointer to them.
   */
  posix_spawn_file_actions_t* get() noexcept {
    return &actions_;
  }

private:
  posix_spawn_file_actions_t actions_{};
  bool ok_;
};

/** @brief `posix_spawnattr_t`, destroyed when its owner goes if it was initialized. */
class ScopedSpawnAttr {
public:
  /** @brief Initializes the attributes; `status()` is the error number of that, 0 when it worked. */
  ScopedSpawnAttr() noexcept : status_(posix_spawnattr_init(&attr_)) {}

  ScopedSpawnAttr(const ScopedSpawnAttr&) = delete;
  ScopedSpawnAttr& operator=(const ScopedSpawnAttr&) = delete;

  /** @brief Destroys the attributes, only if they were initialized. */
  ~ScopedSpawnAttr() {
    if (status_ == 0) {
      posix_spawnattr_destroy(&attr_);
    }
  }

  /**
   * @brief The error number of the initialization.
   * @return 0 when it worked.
   */
  int status() const noexcept {
    return status_;
  }

  /**
   * @brief The attributes.
   * @return A pointer to them.
   */
  posix_spawnattr_t* get() noexcept {
    return &attr_;
  }

private:
  posix_spawnattr_t attr_{};
  int status_;
};

/**
 * @brief A child that leads its own process group, owned from the moment it is spawned: when its owner goes (an
 *   exception, an early return), the whole group is killed and the leader reaped.
 *
 * The leader is never reaped while the group may still be signalled: until then its process id, which is the
 * group's id, cannot be reused, so a signal to the group never reaches another process.
 */
class ChildGroup {
public:
  /**
   * @brief Takes a spawned child that leads its own process group.
   * @param pid The child's process id, which is its group's id.
   */
  explicit ChildGroup(pid_t pid) noexcept : pid_(pid) {}

  ChildGroup(const ChildGroup&) = delete;
  ChildGroup& operator=(const ChildGroup&) = delete;

  /** @brief Kills what is left of the group and reaps the leader, if that was not done. */
  ~ChildGroup() {
    int status = 0;
    (void)finish(status);
  }

  /**
   * @brief Sends a signal to every process of the group, while it is owned.
   * @param sig The signal.
   */
  void signal(int sig) noexcept {
    if (pid_ > 0) {
      ::killpg(pid_, sig);
    }
  }

  /**
   * @brief Whether the leader has ended, without reaping it, so the group's id stays reserved.
   * @return 1 when it has ended, 0 when it runs, -1 when it is no longer this process's child (the group is then
   *   given up unsignalled, since its id may already name another process).
   */
  int ended() noexcept {
    if (pid_ <= 0) {
      return -1;
    }
    siginfo_t info;
    std::memset(&info, 0, sizeof(info));
    int waited = 0;
    do {
      waited = ::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOHANG | WNOWAIT);
    } while (waited < 0 && errno == EINTR);
    if (waited < 0) {
      pid_ = -1;
      return -1;
    }
    return info.si_pid != 0 ? 1 : 0;
  }

  /**
   * @brief Kills what is left of the group, then reaps the leader (at once, since it was killed if it still ran).
   *
   * Ownership ends here: the leader was reaped, or it is no longer this process's child (`ECHILD`); either way its
   * id is no longer this owner's to signal, and the group was killed before.
   *
   * @param status Where the leader's wait status goes.
   * @return Whether the leader was reaped; false when it was not owned or not this process's child.
   */
  bool finish(int& status) noexcept {
    if (pid_ <= 0) {
      return false;
    }
    ::killpg(pid_, SIGKILL);
    pid_t waited = 0;
    do {
      waited = ::waitpid(pid_, &status, 0);
    } while (waited < 0 && errno == EINTR);
    pid_ = -1;
    return waited > 0;
  }

private:
  pid_t pid_;
};

/**
 * @brief The handler of SIGINT, SIGTERM and SIGHUP: it only notes the signal; the loop waiting on a child reads the
 *   note.
 * @param sig The signal.
 */
inline void note_interruption(int sig) {
  (void)sig;
  interruption = 1;
}

/**
 * @brief The signals that stop a command or a run: SIGINT, SIGTERM and SIGHUP.
 * @return The set.
 */
inline sigset_t stop_signals() noexcept {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGINT);
  sigaddset(&set, SIGTERM);
  sigaddset(&set, SIGHUP);
  return set;
}

/** @brief Blocks SIGINT, SIGTERM and SIGHUP on this thread for its life; restores the mask on every path. */
class StopSignalsBlocked {
public:
  /** @brief Blocks. */
  StopSignalsBlocked() noexcept {
    const auto blocked = stop_signals();
    restore_ = ::pthread_sigmask(SIG_BLOCK, &blocked, &saved_) == 0;
  }

  StopSignalsBlocked(const StopSignalsBlocked&) = delete;
  StopSignalsBlocked& operator=(const StopSignalsBlocked&) = delete;

  /** @brief Restores. */
  ~StopSignalsBlocked() {
    if (restore_) {
      ::pthread_sigmask(SIG_SETMASK, &saved_, nullptr);
    }
  }

private:
  sigset_t saved_{};
  bool restore_{false};
};

/**
 * @brief cmdatl's signal dispositions, set once at start: SIGINT, SIGTERM and SIGHUP are noted, never fatal, so a
 *   command stops its child and still replies, and a run withdraws when its terminal closes (a SIGHUP the caller
 *   ignores stays ignored), and all three are unblocked; SIGPIPE is ignored, so
 *   a write to a closed output fails through its stream; SIGCHLD is the default, so children are not reaped behind
 *   cmdatl's back.
 */
inline void handle_signals() noexcept {
  struct sigaction noted{};
  noted.sa_handler = note_interruption;
  sigemptyset(&noted.sa_mask);
  ::sigaction(SIGINT, &noted, nullptr);
  ::sigaction(SIGTERM, &noted, nullptr);
  // A SIGHUP the caller ignores (nohup) stays ignored, and an exec keeps it so.
  struct sigaction hangup{};
  if (::sigaction(SIGHUP, nullptr, &hangup) != 0 || hangup.sa_handler != SIG_IGN) {
    ::sigaction(SIGHUP, &noted, nullptr);
  }
  struct sigaction ignored{};
  ignored.sa_handler = SIG_IGN;
  sigemptyset(&ignored.sa_mask);
  ::sigaction(SIGPIPE, &ignored, nullptr);
  struct sigaction standard{};
  standard.sa_handler = SIG_DFL;
  sigemptyset(&standard.sa_mask);
  ::sigaction(SIGCHLD, &standard, nullptr);
  // Unblocked once noted: a stop the caller had blocked, or one held pending across `cmdatl run`'s exec, arrives now.
  const sigset_t stops = stop_signals();
  ::sigprocmask(SIG_UNBLOCK, &stops, nullptr);
}

/**
 * @brief A pipe whose ends are above the standard descriptors and close on exec, so a child's `dup2` onto stdout
 *   or stderr can never close its own end, and no other child inherits it.
 * @param fds Where the read and write ends go.
 * @return 0, or the error number.
 */
inline int lifted_pipe(int (&fds)[2]) noexcept {
  int raw[2];
  if (::pipe(raw) != 0) {
    return errno;
  }
  // The originals close on every path; an open copy of a write end would keep a read from ever ending.
  ScopedFd raw_read(raw[0]);
  ScopedFd raw_write(raw[1]);
  const int read_end = ::fcntl(raw_read.get(), F_DUPFD_CLOEXEC, 3);
  if (read_end < 0) {
    return errno;
  }
  const int write_end = ::fcntl(raw_write.get(), F_DUPFD_CLOEXEC, 3);
  if (write_end < 0) {
    const int error = errno;
    ::close(read_end);
    return error;
  }
  fds[0] = read_end;
  fds[1] = write_end;
  return 0;
}

/**
 * @brief Writes a text whole, waiting while the reader is slow; once a stop is noted, a write that cannot go ahead
 *   within a second fails instead. Stopping, it writes at most `PIPE_BUF` bytes at a time: a pipe or socket that polls
 *   writable takes that many without blocking, though a whole line may not fit. A descriptor left non-blocking by the
 *   caller waits as a slow reader does.
 * @param text The text.
 * @param out Where.
 * @param written Set to how many bytes were written.
 * @return Whether it was written whole.
 */
inline bool write_or_stop(const std::string& text, std::FILE* out, std::size_t& written) noexcept {
  const int fd = ::fileno(out);
  written = 0;
  while (written < text.size()) {
    if (interrupted()) {
      pollfd ready{fd, POLLOUT, 0};
      if (::poll(&ready, 1, 1000) <= 0) {
        return false;
      }
    }
    const std::size_t left = text.size() - written;
    const std::size_t size = interrupted() ? std::min<std::size_t>(left, PIPE_BUF) : left;
    const auto n = sys::write(fd, text.data() + written, size);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        pollfd ready{fd, POLLOUT, 0};
        if (::poll(&ready, 1, interrupted() ? 1000 : -1) <= 0 && interrupted()) {
          return false;
        }
        continue;
      }
      return false;
    }
    if (n == 0) {
      return false;
    }
    written += static_cast<std::size_t>(n);
  }
  return true;
}

/** @brief A child's login: a descriptor it receives as descriptor 3. */
using ChildLogin = int;
/** @brief No login. */
inline constexpr ChildLogin NO_LOGIN = -1;

/**
 * @brief What a build's tools printed on stdout about a failure: nothing, as they print it on stderr.
 * @param result The build's end.
 * @return The text.
 */
inline std::string printed_errors(const ChildResult& result) {
  (void)result;
  return {};
}

/**
 * @brief Runs a program with arguments, no shell, in its own process group, reading its stdout whole and handing
 *   each stderr line on as it arrives.
 *
 * For offline work only (atlc's replies): a command that may send never maps a child's end to an outcome through
 * it. stdin is `/dev/null` unless `input` says otherwise; the child starts with the default dispositions of SIGPIPE,
 * SIGINT, SIGTERM and SIGHUP and no signal blocked. One loop reads both pipes (whichever is ready, so neither fills), waits at most 100 ms between
 * looks at the interruption note, and checks the leader without blocking. On an interruption the group gets
 * SIGTERM, and SIGKILL two seconds later on the monotonic clock if it has not ended; a group whose leader ended
 * while another process holds its pipes gets the same two seconds. Every descriptor and the group are owned, so an
 * exception (an allocation, the callback) kills the group, reaps the leader and leaks nothing.
 *
 * @param argv The program (a path) and its arguments.
 * @param on_stderr_line Called with each stderr line, without its newline, and with an unterminated last one; what
 *   it throws ends the run.
 * @param environment The child's environment as `NAME=VALUE` entries, or nothing for cmdatl's own.
 * @param login The child's login, or `NO_LOGIN`; this process's own descriptor 3 is left alone.
 * @param on_stdout_line When set, called with each stdout line instead of keeping stdout whole (`stdout_` stays
 *   empty), as `on_stderr_line` is; a line longer than `STDOUT_LINE_BYTES` fails the run (`IO_FAILED`).
 * @param input What the child reads on stdin.
 * @return How it ended; partial output after a failure is never `FINISHED`.
 */
inline ChildResult run_child(
  const std::vector<std::string>& argv, const std::function<void(const std::string&)>& on_stderr_line,
  const std::vector<std::string>* environment = nullptr, const ChildLogin& login = NO_LOGIN,
  const std::function<void(const std::string&)>& on_stdout_line = {}, ChildInput input = ChildInput::NUL
) {
  ChildResult result;
  if (argv.empty()) {
    result.error_ = "no program to run";
    return result;
  }
  // Everything that allocates before any resource is taken.
  std::vector<char*> args;
  args.reserve(argv.size() + 1);
  for (const auto& arg : argv) {
    args.push_back(const_cast<char*>(arg.c_str()));
  }
  args.push_back(nullptr);
  std::vector<char*> envp;
  if (environment != nullptr) {
    envp.reserve(environment->size() + 1);
    for (const auto& entry : *environment) {
      envp.push_back(const_cast<char*>(entry.c_str()));
    }
    envp.push_back(nullptr);
  }
  std::string line;
  line.reserve(256);
  std::string out_line;
  int out_fds[2] = {-1, -1};
  if (const int error = lifted_pipe(out_fds)) {
    result.error_ = std::strerror(error);
    return result;
  }
  ScopedFd out_read(out_fds[0]);
  ScopedFd out_write(out_fds[1]);
  int err_fds[2] = {-1, -1};
  if (const int error = lifted_pipe(err_fds)) {
    result.error_ = std::strerror(error);
    return result;
  }
  ScopedFd err_read(err_fds[0]);
  ScopedFd err_write(err_fds[1]);
  pid_t pid = 0;
  {
    ScopedSpawnActions actions;
    ScopedSpawnAttr attr;
    sigset_t defaults;
    sigset_t unblocked;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    sigaddset(&defaults, SIGINT);
    sigaddset(&defaults, SIGTERM);
    sigaddset(&defaults, SIGHUP);
    sigemptyset(&unblocked);
    // Each of these returns an error number, not errno; the flags are what make the values below take effect.
    int error = actions.ok() ? attr.status() : ENOMEM;
    const short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK;
    if (error == 0 && input == ChildInput::NUL) {
      error = posix_spawn_file_actions_addopen(actions.get(), STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    }
    if (error == 0) {
      error = posix_spawn_file_actions_adddup2(actions.get(), out_write.get(), STDOUT_FILENO);
    }
    if (error == 0) {
      error = posix_spawn_file_actions_adddup2(actions.get(), err_write.get(), STDERR_FILENO);
    }
    if (error == 0 && login >= 0) {
      error = posix_spawn_file_actions_adddup2(actions.get(), login, 3);
    }
    if (error == 0) {
      error = posix_spawnattr_setflags(attr.get(), flags);
    }
    if (error == 0) {
      error = posix_spawnattr_setpgroup(attr.get(), 0);
    }
    if (error == 0) {
      error = posix_spawnattr_setsigdefault(attr.get(), &defaults);
    }
    if (error == 0) {
      error = posix_spawnattr_setsigmask(attr.get(), &unblocked);
    }
    if (error == 0) {
      error = posix_spawn(
        &pid, args[0], actions.get(), attr.get(), args.data(), environment != nullptr ? envp.data() : environ
      );
    }
    if (error != 0) {
      result.error_ = std::strerror(error);
      return result;
    }
  }
  ChildGroup group(pid);
  out_write.reset();
  err_write.reset();

  std::size_t tail_bytes = 0;
  const auto deliver = [&](const std::string& text) {
    result.stderr_tail_.push_back(text);
    tail_bytes += text.size();
    while (result.stderr_tail_.size() > STDERR_TAIL_LINES || tail_bytes > STDERR_TAIL_BYTES) {
      tail_bytes -= result.stderr_tail_.front().size();
      result.stderr_tail_.pop_front();
    }
    on_stderr_line(text);
  };
  const auto lost = [&](const char* what, int error) {
    result.kind_ = ChildResult::Kind::IO_FAILED;
    result.error_ = std::string(what) + ": " + std::strerror(error);
  };
  using Clock = std::chrono::steady_clock;
  std::optional<Clock::time_point> kill_at;
  std::optional<Clock::time_point> give_up_at;
  bool terminated = false;
  bool leader_ended = false;
  int idle_ms = 1;
  char buffer[16384];
  while (true) {
    const auto now = Clock::now();
    if (!terminated && interrupted()) {
      group.signal(SIGTERM);
      terminated = true;
      if (!kill_at || now + CHILD_GRACE < *kill_at) {
        kill_at = now + CHILD_GRACE;
      }
    }
    if (!leader_ended) {
      const int ended = group.ended();
      if (ended < 0) {
        lost("waiting for the child", ECHILD);
        return result;
      }
      leader_ended = ended > 0;
      if (leader_ended && !kill_at && (out_read.get() >= 0 || err_read.get() >= 0)) {
        kill_at = now + CHILD_GRACE;
      }
    }
    if (leader_ended && out_read.get() < 0 && err_read.get() < 0) {
      break;
    }
    if (kill_at && !give_up_at && now >= *kill_at) {
      group.signal(SIGKILL);
      give_up_at = now + CHILD_KILLED_WAIT;
    }
    if (give_up_at && leader_ended && now >= *give_up_at) {
      // Whoever still holds the pipes left the group; the leader's end is what counts.
      break;
    }
    pollfd fds[2];
    nfds_t count = 0;
    for (const int fd : {out_read.get(), err_read.get()}) {
      if (fd >= 0) {
        fds[count].fd = fd;
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        ++count;
      }
    }
    int timeout = CHILD_POLL_MS;
    if (count == 0) {
      // Both pipes closed and the leader not yet reaped: it usually exits a moment later, so look again soon,
      // backing off to the usual step for a child that closed its pipes and goes on running.
      timeout = idle_ms;
      idle_ms = std::min(idle_ms * 2, CHILD_POLL_MS);
    }
    if (kill_at && !give_up_at) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(*kill_at - now).count();
      timeout = static_cast<int>(std::max<long long>(0, std::min<long long>(timeout, left)));
    }
    const int ready = ::poll(count == 0 ? nullptr : fds, count, timeout);
    if (ready < 0) {
      if (errno == EINTR) {
        continue;
      }
      lost("waiting for the child's output", errno);
      return result;
    }
    for (nfds_t i = 0; i < count; ++i) {
      if (fds[i].revents == 0) {
        continue;
      }
      const bool is_out = fds[i].fd == out_read.get();
      const auto n = ::read(fds[i].fd, buffer, sizeof(buffer));
      if (n < 0) {
        if (errno == EINTR || errno == EAGAIN) {
          continue;
        }
        lost("reading the child's output", errno);
        return result;
      }
      if (n == 0) {
        if (is_out) {
          out_read.reset();
          if (on_stdout_line && !out_line.empty()) {
            on_stdout_line(out_line);
          }
        } else {
          err_read.reset();
          if (!line.empty()) {
            deliver(line);
            line.clear();
          }
        }
        continue;
      }
      if (is_out && !on_stdout_line) {
        result.stdout_.append(buffer, static_cast<std::size_t>(n));
        continue;
      }
      for (ssize_t at = 0; is_out && at < n; ++at) {
        if (buffer[at] != '\n') {
          out_line.push_back(buffer[at]);
        } else {
          on_stdout_line(out_line);
          out_line.clear();
        }
        if (out_line.size() > STDOUT_LINE_BYTES) {
          result.kind_ = ChildResult::Kind::IO_FAILED;
          result.error_ = "a line of the child's output is longer than " + std::to_string(STDOUT_LINE_BYTES) + " bytes";
          return result;
        }
      }
      if (is_out) {
        continue;
      }
      for (ssize_t at = 0; at < n; ++at) {
        if (buffer[at] == '\n') {
          deliver(line);
          line.clear();
        } else {
          line.push_back(buffer[at]);
          if (line.size() >= STDERR_LINE_BYTES) {
            deliver(line);
            line.clear();
          }
        }
      }
    }
  }
  int status = 0;
  if (!group.finish(status)) {
    lost("reaping the child", ECHILD);
    return result;
  }
  if (terminated) {
    result.kind_ = ChildResult::Kind::INTERRUPTED;
    return result;
  }
  result.kind_ = ChildResult::Kind::FINISHED;
  result.signaled_ = WIFSIGNALED(status);
  result.code_ = result.signaled_ ? WTERMSIG(status) : WEXITSTATUS(status);
  return result;
}

} // namespace cmdatl
