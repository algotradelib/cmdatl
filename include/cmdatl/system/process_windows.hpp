#pragma once

// `run_child` on Windows, included at the end of process.hpp.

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

inline ChildResult run_child_windows(
  const std::vector<std::string>& argv, const std::function<void(const std::string&)>& on_stderr_line,
  const std::vector<std::string>* environment, const std::function<void(const std::string&)>& on_stdout_line,
  ChildInput input
) {
  using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;
  using Handle = std::unique_ptr<void, decltype(&::CloseHandle)>;
  ChildResult result;
  if (argv.empty()) {
    result.error_ = "no program to run";
    return result;
  }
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

  int out[2];
  int err[2];
  if (::_pipe(out, 65536, _O_TEXT | _O_NOINHERIT) != 0 || ::_pipe(err, 65536, _O_TEXT | _O_NOINHERIT) != 0) {
    result.error_ = std::strerror(errno);
    return result;
  }
  const File out_read(::_fdopen(out[0], "rt"), &std::fclose);
  const File err_read(::_fdopen(err[0], "rt"), &std::fclose);
  const File nul(std::fopen("NUL", "rb"), &std::fclose);
  const auto inherited = [](int fd) {
    const auto handle = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
    ::SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    return handle;
  };
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = inherited(::_fileno(input == ChildInput::INHERITED ? stdin : nul.get()));
  startup.hStdOutput = inherited(out[1]);
  startup.hStdError = inherited(err[1]);

  // Ending the job, or closing its last handle, ends the program and all it started.
  const Handle job(::CreateJobObjectA(nullptr, nullptr), &::CloseHandle);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  ::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  PROCESS_INFORMATION child{};
  const bool started = ::CreateProcessA(
    argv.front().c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP,
    environment != nullptr ? variables.data() : nullptr, nullptr, &startup, &child
  );
  const auto error = static_cast<int>(::GetLastError());
  ::_close(out[1]);
  ::_close(err[1]);
  if (!started) {
    result.error_ = std::system_category().message(error);
    return result;
  }
  const Handle process(child.hProcess, &::CloseHandle);
  ::AssignProcessToJobObject(job.get(), process.get());
  ::ResumeThread(child.hThread);
  ::CloseHandle(child.hThread);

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
