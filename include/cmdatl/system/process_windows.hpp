#pragma once

// Processes and signals on Windows, included by process.hpp.

#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <future>
#include <memory>
#include <mutex>
#include <system_error>

namespace cmdatl {

/** @brief What separates the directories of `PATH`. */
inline constexpr char PATH_SEPARATOR = ';';

/**
 * @brief The file names a program has.
 * @param name The program's name.
 * @return The names, the first being the one a build gives it.
 */
inline std::vector<std::string> program_files(const std::string& name) {
  return {name + ".exe", name};
}

/**
 * @brief Whether a regular file may be run: any may.
 * @param path The file.
 * @return Whether it may.
 */
inline bool can_run(const std::filesystem::path& path) {
  (void)path;
  return true;
}

/** @brief This process's environment, as `NAME=VALUE` entries ending with a null pointer. */
inline char** environment_entries() noexcept {
  return _environ;
}

/**
 * @brief Removes an environment variable.
 * @param name The variable.
 */
inline void unset_variable(const char* name) {
  ::_putenv_s(name, "");
}

/**
 * @brief A signal's name: Windows has none.
 * @param sig The signal.
 * @return Null.
 */
inline const char* signal_name(int sig) {
  (void)sig;
  return nullptr;
}

/**
 * @brief A word in the shell's quotes.
 * @param word The word.
 * @return The quoted word.
 */
inline std::string in_quotes(const std::string& word) {
  return "\"" + word + "\"";
}

/**
 * @brief Finds a program's DLLs in a folder too.
 * @param folder The folder.
 */
inline void add_library_folder(const std::filesystem::path& folder) {
  ::SetDllDirectoryA(folder.string().c_str());
}

/**
 * @brief The handler of Ctrl-C and Ctrl-Break: it only notes the signal; the loop waiting on a child reads the note.
 * @param sig The signal.
 */
inline void note_interruption(int sig) {
  interruption = 1;
  // Windows forgets a handler each time it calls it.
  std::signal(sig, note_interruption);
  if (sig == SIGBREAK) {
    // After a closed window, Windows ends the process when this returns.
    std::this_thread::sleep_for(std::chrono::seconds(5));
  }
}

/** @brief Nothing to block: Windows calls the handlers on a thread of their own. */
class StopSignalsBlocked {
public:
  /** @brief Blocks nothing. */
  StopSignalsBlocked() noexcept {}

  StopSignalsBlocked(const StopSignalsBlocked&) = delete;
  StopSignalsBlocked& operator=(const StopSignalsBlocked&) = delete;

  /** @brief Restores nothing. */
  ~StopSignalsBlocked() {}
};

/** @brief cmdatl's signal handlers, set once at start: Ctrl-C and Ctrl-Break are noted, never fatal. */
inline void handle_signals() noexcept {
  std::signal(SIGINT, note_interruption);
  std::signal(SIGBREAK, note_interruption);
}

/**
 * @brief Writes a text whole.
 * @param text The text.
 * @param out Where.
 * @param written Set to 0: how much of a failed write went out is not known here.
 * @return Whether it was written whole.
 */
inline bool write_or_stop(const std::string& text, std::FILE* out, std::size_t& written) noexcept {
  written = 0;
  return std::fwrite(text.data(), 1, text.size(), out) == text.size() && std::fflush(out) == 0;
}

/** @brief A child's framed login, written to its stdin; empty for none. */
using ChildLogin = std::string;
/** @brief No login. */
inline const ChildLogin NO_LOGIN;

/**
 * @brief What a build's tools printed on stdout about a failure: MSBuild and Ninja print the compiler's errors there.
 * @param result The build's end.
 * @return The last lines of it.
 */
inline std::string printed_errors(const ChildResult& result) {
  const auto& printed = result.stdout_;
  return printed.size() > STDERR_TAIL_BYTES ?
    printed.substr(printed.find('\n', printed.size() - STDERR_TAIL_BYTES) + 1) :
    printed;
}

/** @brief An argument written so that the program's C library reads it back as it was. */
inline std::string quoted_argument(const std::string& argument) {
  if (!argument.empty() && argument.find_first_of(" \t\n\v\"") == std::string::npos) {
    return argument;
  }
  std::string out = "\"";
  std::size_t backslashes = 0;
  for (const char c : argument) {
    if (c == '"') {
      // Backslashes are doubled only before a quote.
      out.append(backslashes + 1, '\\');
    }
    backslashes = c == '\\' ? backslashes + 1 : 0;
    out += c;
  }
  return out.append(backslashes, '\\') + '"';
}

/** @brief A Windows handle, closed when its owner goes. */
using Handle = std::unique_ptr<void, decltype(&::CloseHandle)>;

/** @brief A job: ending it, or closing its last handle, ends the program in it and all it started. */
inline Handle new_job() {
  Handle job(::CreateJobObjectA(nullptr, nullptr), &::CloseHandle);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  ::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  return job;
}

/**
 * @brief Starts a program, which runs only once it is in the job and no stop has arrived.
 * @param argv The program (a path) and its arguments.
 * @param environment Its environment as `NAME=VALUE` entries, or nothing for cmdatl's own.
 * @param in Its stdin, a descriptor.
 * @param out Its stdout.
 * @param err Its stderr.
 * @param flags More of `CreateProcess`'s flags.
 * @param job The job.
 * @param child Set to the program's handles.
 * @return 0, or the system's error: `ERROR_CANCELLED` after a stop.
 */
inline DWORD start_in_job(
  const std::vector<std::string>& argv, const std::vector<std::string>* environment, int in, int out, int err,
  DWORD flags, HANDLE job, PROCESS_INFORMATION& child
) {
  std::string command;
  for (const auto& argument : argv) {
    command += quoted_argument(argument) + " ";
  }
  std::string variables;
  if (environment != nullptr) {
    for (const auto& entry : *environment) {
      variables += entry + '\0';
    }
  }

  const auto inherited = [](int fd) {
    const auto handle = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
    ::SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    return handle;
  };
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = inherited(in);
  startup.hStdOutput = inherited(out);
  startup.hStdError = inherited(err);
  const bool created = ::CreateProcessA(
    argv.front().c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | flags,
    environment != nullptr ? variables.data() : nullptr, nullptr, &startup, &child
  );
  if (!created) {
    return ::GetLastError();
  }
  const DWORD error = !::AssignProcessToJobObject(job, child.hProcess) ?
    ::GetLastError() :
    interrupted() ?
    ERROR_CANCELLED :
    0;
  if (error == 0) {
    ::ResumeThread(child.hThread);
  } else {
    ::TerminateProcess(child.hProcess, 1);
    ::CloseHandle(child.hProcess);
  }
  ::CloseHandle(child.hThread);
  return error;
}

/** @brief Writes a login to the pipe a started program reads as its stdin, and closes it. */
inline void hand_login(int pipe, const std::string& login) {
  ::_write(pipe, login.data(), static_cast<unsigned>(login.size()));
  ::_close(pipe);
}

/**
 * @brief Runs a program in cmdatl's place, as `execve` does: it has cmdatl's own stdin (or the login) and output, and
 *   cmdatl exits with its code.
 * @param argv The program (a path) and its arguments.
 * @param environment Its environment, as `NAME=VALUE` entries.
 * @param login The framed logins, or empty for none.
 * @return Why it did not start (`start_in_job`).
 */
inline DWORD run_in_place(
  const std::vector<std::string>& argv, const std::vector<std::string>& environment, const std::string& login
) {
  int in[2] = {::_fileno(stdin), -1};
  if (!login.empty() && ::_pipe(in, 65536, _O_BINARY | _O_NOINHERIT) != 0) {
    return ::GetLastError();
  }
  const Handle job = new_job();
  PROCESS_INFORMATION child{};
  const DWORD error =
    start_in_job(argv, &environment, in[0], ::_fileno(stdout), ::_fileno(stderr), 0, job.get(), child);
  if (!login.empty()) {
    ::_close(in[0]);
    hand_login(in[1], error == 0 ? login : std::string());
  }
  if (error != 0) {
    return error;
  }
  // The driver withdraws on Ctrl-C; a second one would end cmdatl, and the driver with it.
  ::SetConsoleCtrlHandler(nullptr, TRUE);
  ::WaitForSingleObject(child.hProcess, INFINITE);
  DWORD code = 1;
  ::GetExitCodeProcess(child.hProcess, &code);
  std::exit(static_cast<int>(code));
}

/** @brief `run_child` as on the other systems, where Ctrl-Break stands for SIGTERM and a job for the group. */
inline ChildResult run_child(
  const std::vector<std::string>& argv, const std::function<void(const std::string&)>& on_stderr_line,
  const std::vector<std::string>* environment = nullptr, const ChildLogin& login = NO_LOGIN,
  const std::function<void(const std::string&)>& on_stdout_line = {}, ChildInput input = ChildInput::NUL
) {
  using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;
  ChildResult result;
  if (argv.empty()) {
    result.error_ = "no program to run";
    return result;
  }
  int out[2];
  int err[2];
  int in[2];
  if (::_pipe(out, 65536, _O_TEXT | _O_NOINHERIT) != 0 || ::_pipe(err, 65536, _O_TEXT | _O_NOINHERIT) != 0) {
    result.error_ = std::strerror(errno);
    return result;
  }
  const File out_read(::_fdopen(out[0], "rt"), &std::fclose);
  const File err_read(::_fdopen(err[0], "rt"), &std::fclose);
  const File nul(std::fopen("NUL", "rb"), &std::fclose);
  if (!login.empty() && ::_pipe(in, 65536, _O_BINARY | _O_NOINHERIT) != 0) {
    result.error_ = std::strerror(errno);
    return result;
  }
  const Handle job = new_job();
  PROCESS_INFORMATION child{};
  const int own = ::_fileno(input == ChildInput::INHERITED ? stdin : nul.get());
  const DWORD error = start_in_job(
    argv, environment, login.empty() ? own : in[0], out[1], err[1], CREATE_NEW_PROCESS_GROUP, job.get(), child
  );
  ::_close(out[1]);
  ::_close(err[1]);
  if (!login.empty()) {
    ::_close(in[0]);
    hand_login(in[1], error == 0 ? login : std::string());
  }
  if (error != 0) {
    result.kind_ = error == ERROR_CANCELLED ? ChildResult::Kind::INTERRUPTED : ChildResult::Kind::NOT_STARTED;
    result.error_ = std::system_category().message(static_cast<int>(error));
    return result;
  }
  const Handle process(child.hProcess, &::CloseHandle);

  std::mutex one_at_a_time;
  const auto read_lines = [&](std::FILE* pipe, std::size_t longest, const auto& take) {
    try {
      std::vector<char> buffer(longest + 1);
      while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
        const std::string line(buffer.data());
        const std::lock_guard<std::mutex> lock(one_at_a_time);
        take(line);
      }
    } catch (...) {
      ::TerminateJobObject(job.get(), 1);
      throw;
    }
  };
  const auto without_break = [](const std::string& line) {
    return line.substr(0, line.find('\n'));
  };
  auto out_done =
    std::async(std::launch::async, read_lines, out_read.get(), STDOUT_LINE_BYTES + 1, [&](const std::string& line) {
      if (!on_stdout_line) {
        result.stdout_ += line;
        return;
      }
      const auto text = without_break(line);
      if (text.size() > STDOUT_LINE_BYTES) {
        result.error_ = "a line of the child's output is longer than " + std::to_string(STDOUT_LINE_BYTES) + " bytes";
        ::TerminateJobObject(job.get(), 1);
      }
      if (result.error_.empty()) {
        on_stdout_line(text);
      }
    });
  std::size_t tail_bytes = 0;
  auto err_done =
    std::async(std::launch::async, read_lines, err_read.get(), STDERR_LINE_BYTES, [&](const std::string& line) {
      result.stderr_tail_.push_back(without_break(line));
      tail_bytes += result.stderr_tail_.back().size();
      while (result.stderr_tail_.size() > STDERR_TAIL_LINES || tail_bytes > STDERR_TAIL_BYTES) {
        tail_bytes -= result.stderr_tail_.front().size();
        result.stderr_tail_.pop_front();
      }
      on_stderr_line(result.stderr_tail_.back());
    });

  using Clock = std::chrono::steady_clock;
  const std::chrono::milliseconds step(CHILD_POLL_MS);
  auto kill_at = Clock::time_point::max();
  bool stopped = false;
  while (true) {
    const bool ended = ::WaitForSingleObject(process.get(), CHILD_POLL_MS) == WAIT_OBJECT_0;
    if (
      ended && out_done.wait_for(step) == std::future_status::ready &&
      err_done.wait_for(step) == std::future_status::ready
    ) {
      break;
    }
    if (!stopped && interrupted()) {
      ::GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, child.dwProcessId);
      stopped = true;
    }
    const auto now = Clock::now();
    if (ended || stopped) {
      kill_at = std::min(kill_at, now + CHILD_GRACE);
    }
    if (now >= kill_at) {
      ::TerminateJobObject(job.get(), 1);
    }
  }
  out_done.get();
  err_done.get();
  DWORD code = 0;
  ::GetExitCodeProcess(process.get(), &code);
  result.code_ = static_cast<int>(code);
  result.kind_ = !result.error_.empty() ?
    ChildResult::Kind::IO_FAILED :
    stopped ?
    ChildResult::Kind::INTERRUPTED :
    ChildResult::Kind::FINISHED;
  return result;
}

} // namespace cmdatl
