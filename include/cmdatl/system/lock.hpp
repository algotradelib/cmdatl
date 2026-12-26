#pragma once

// The account's owner lock and its owner record.
//
// What the lock guarantees: two cmdatl processes never hold an account at once, provided nobody removes or replaces
// its `lock` file while it is held (cmdatl never removes it).
// A replacement while a process waits is caught at acquisition; a replacement after acquisition is caught at the
// holder's next check, made before every write to the account and before its reply.
// The window between a check and the write it guards is not closed: whoever can replace `lock` is the agent's own
// user, who can edit every state file anyway.

#include "./files.hpp"

#include <algotradelib/src/runner/file_lock.hpp>

#include <boost/json.hpp>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <functional>
#include <optional>
#include <string>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cmdatl {

/** @brief How long an account command waits for the account, at most. */
inline constexpr std::chrono::milliseconds LOCK_WAIT{10000};
/** @brief How often a waiting command tries the lock again. */
inline constexpr std::chrono::milliseconds LOCK_STEP{20};
/** @brief The largest owner record read, in bytes. */
inline constexpr std::size_t MAX_OWNER_BYTES = 4096;

#if !defined(_WIN32)
/** @brief The calls the account's lock makes: `open_lifted`, and `sys::fstat` for the fault test. */
struct LockCalls {
  /** @brief `open_lifted`. @param path The path. @param flags The flags. @param mode The mode. @return As `open`. */
  static int open(const char* path, int flags, mode_t mode) {
    return open_lifted(path, flags, mode);
  }
  /** @brief `sys::fstat`. @param fd The descriptor. @param info Where the status goes. @return As `fstat`. */
  static int fstat(int fd, struct stat* info) {
    return sys::fstat(fd, info);
  }
};

/** @brief The file a held lock is on (`runner::LockIdentity`). */
using LockIdentity = algotradelib::runner::LockIdentity;

/**
 * @brief Reads the owner record beside a lock, without the lock: opened without following a link or blocking, a
 *   regular file of at most 4 KiB, one JSON object.
 * @param dir The account's directory.
 * @return The record, or nothing when it is absent or not readable as one.
 */
inline std::optional<boost::json::object> read_owner_record(const std::string& dir) {
  ScopedFd fd(open_lifted((dir + "/owner.json").c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
  if (fd.get() < 0) {
    return std::nullopt;
  }
  std::string text;
  if (read_whole(fd.get(), MAX_OWNER_BYTES, text).status_ != FileRead::Status::OK) {
    return std::nullopt;
  }
  boost::system::error_code error;
  auto value = boost::json::parse(text, error);
  if (error || !value.is_object()) {
    return std::nullopt;
  }
  return std::move(value.as_object());
}

/**
 * @brief Who holds or last held the account, for a person: `status (pid 123)`.
 * @param dir The account's directory.
 * @return The text, or `another process` when the record says nothing.
 */
inline std::string holder_text(const std::string& dir) {
  const auto record = read_owner_record(dir);
  if (!record) {
    return "another process";
  }
  std::string text;
  if (const auto* what = record->if_contains("what"); what != nullptr && what->is_string()) {
    text = std::string(what->as_string());
  }
  if (const auto* pid = record->if_contains("pid"); pid != nullptr && pid->is_int64()) {
    text += (text.empty() ? "" : " ") + std::string("(pid ") + std::to_string(pid->as_int64()) + ")";
  }
  return text.empty() ? "another process" : text;
}

/** @brief The exclusive lock on an account's `lock` file, held for a command's whole duration. */
class OwnerLock {
public:
  /** @brief How an acquisition ended. */
  enum class Outcome {
    HELD,
    BUSY,
    INTERRUPTED,
    FAILED,
  };

  /**
   * @brief Names the lock of an account's directory; nothing is opened yet.
   * @param dir The account's directory.
   */
  explicit OwnerLock(std::string dir) : dir_(std::move(dir)), lock_(dir_ + "/lock") {}

  OwnerLock(const OwnerLock&) = delete;
  OwnerLock& operator=(const OwnerLock&) = delete;
  OwnerLock(OwnerLock&&) = delete;
  OwnerLock& operator=(OwnerLock&&) = delete;

  /** @brief Releases the lock (closing the descriptor drops the `flock`). */
  ~OwnerLock() = default;

  /**
   * @brief Takes the lock (`runner::FileLock::acquire`), tried every 20 ms.
   * @param timeout How long to wait for another holder; none when the owner record names a run.
   * @param interrupted Whether SIGINT or SIGTERM arrived; checked on every pass.
   * @param on_wait Called once, after the first refused try, with who holds it.
   * @return How it ended; `error()` says why for `FAILED`.
   */
  Outcome acquire(
    std::chrono::milliseconds timeout, const std::function<bool()>& interrupted,
    const std::function<void(const std::string&)>& on_wait
  ) {
    using Taken = algotradelib::runner::FileLock<LockCalls>::Outcome;
    bool run_holds = false;
    const auto taken = lock_.acquire(timeout, LOCK_STEP, interrupted, [&]() {
      const auto holder = holder_text(dir_);
      // A run holds its account for its life: busy at once when the record names one (it only describes; a
      // missing or stale record waits as for a command).
      if (holder.rfind("run ", 0) == 0) {
        error_ = holder;
        run_holds = true;
        return false;
      }
      on_wait(holder);
      return true;
    });
    const std::string lock = "the account's lock " + path();
    switch (taken) {
      case Taken::HELD:
        return Outcome::HELD;
      case Taken::BUSY:
        if (!run_holds) {
          error_ = holder_text(dir_);
        }
        return Outcome::BUSY;
      case Taken::INTERRUPTED:
        return Outcome::INTERRUPTED;
      case Taken::OPEN_FAILED:
        error_ = lock + " cannot be opened: " + std::strerror(lock_.error_number());
        break;
      case Taken::CHECK_FAILED:
        error_ = lock + " cannot be checked: " + std::strerror(lock_.error_number());
        break;
      case Taken::NOT_SINGLE:
        error_ = lock + " is not a regular file with one name";
        break;
      case Taken::LOCK_FAILED:
        error_ = lock + " cannot be taken: " + std::strerror(lock_.error_number());
        break;
    }
    return Outcome::FAILED;
  }

  /**
   * @brief Whether this process holds it.
   * @return Whether it does.
   */
  bool held() const noexcept {
    return lock_.held();
  }

  /**
   * @brief The account's directory.
   * @return The directory.
   */
  const std::string& dir() const noexcept {
    return dir_;
  }

  /**
   * @brief The lock file.
   * @return The path.
   */
  const std::string& path() const noexcept {
    return lock_.path();
  }

  /**
   * @brief The locked file's identity, for a check without the descriptor.
   * @return The identity; empty when not held.
   */
  const LockIdentity& identity() const noexcept {
    return lock_.identity();
  }

  /**
   * @brief Whether the held descriptor is still the file at the lock's path.
   * @return Whether it is; false when not held.
   */
  bool still_at_path() const {
    return lock_.still_at_path();
  }

  /**
   * @brief Why it was not taken: the failure, or who holds it.
   * @return The text.
   */
  const std::string& error() const noexcept {
    return error_;
  }

private:
  std::string dir_;
  algotradelib::runner::FileLock<LockCalls> lock_;
  std::string error_;
};

/**
 * @brief Writes the owner record after an account opened: to `owner.<pid>.tmp`, created exclusively (never an
 *   existing file, never truncated), then renamed onto `owner.json`; the lock checked before each.
 *
 * The record describes; the lock decides: every other failure is ignored, and a temporary this call created is
 * removed.
 * @param lock The account's lock, held.
 * @param what The command, at most 200 bytes.
 * @return False when the lock was no longer this process's, so nothing more may be written; true otherwise.
 */
inline bool write_owner_record(const OwnerLock& lock, const std::string& what) noexcept {
  try {
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};
    gmtime_r(&now, &utc);
    char since[32];
    std::strftime(since, sizeof(since), "%Y-%m-%dT%H:%M:%SZ", &utc);
    const boost::json::object body{
      {"role", "agent"},
      {"pid", static_cast<std::int64_t>(::getpid())},
      {"what", what.substr(0, 200)},
      {"since", since},
    };
    const auto text = boost::json::serialize(body) + "\n";
    const auto temporary = lock.dir() + "/owner." + std::to_string(::getpid()) + ".tmp";
    const auto record = lock.dir() + "/owner.json";
    if (!lock.still_at_path()) {
      return false;
    }
    ScopedFd fd(open_lifted(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (fd.get() < 0) {
      return true;
    }
    std::size_t written = 0;
    const bool ok = write_whole(fd.get(), text.data(), text.size(), written) == 0;
    fd.reset();
    if (!ok) {
      ::unlink(temporary.c_str());
      return true;
    }
    if (!lock.still_at_path()) {
      ::unlink(temporary.c_str());
      return false;
    }
    if (sys::rename(temporary.c_str(), record.c_str()) != 0) {
      ::unlink(temporary.c_str());
    }
  } catch (...) {
    // A description only: an allocation failing here leaves the last holder's record.
  }
  return true;
}
#else
/** @brief An account's lock, never held: the account commands refuse on Windows. */
class OwnerLock {
public:
  explicit OwnerLock(std::string dir) : dir_(std::move(dir)) {}

  bool held() const noexcept {
    return false;
  }

  bool still_at_path() const noexcept {
    return false;
  }

  const std::string& dir() const noexcept {
    return dir_;
  }

private:
  std::string dir_;
};
#endif

} // namespace cmdatl
