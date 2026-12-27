#pragma once

// Reading and checking a broker folder or a spec on macOS and Linux, included by user_brokers.hpp.

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/acl.h>

namespace cmdatl {
namespace auth {

/**
 * @brief Whether an entry carries an access control list that allows anything: it can grant another user write access
 *   while the mode bits show none. Deny entries are harmless; any allow entry, or an ACL that cannot be read, counts.
 * @param path The entry, not followed through a link.
 * @return Whether it does.
 */
inline bool acl_allows(const std::filesystem::path& path) {
  errno = 0;
  acl_t acl = ::acl_get_link_np(path.c_str(), ACL_TYPE_EXTENDED);
  if (acl == nullptr) {
    return errno != ENOENT;
  }
  bool allows = false;
  acl_entry_t entry = nullptr;
  for (int id = ACL_FIRST_ENTRY; ::acl_get_entry(acl, id, &entry) == 0; id = ACL_NEXT_ENTRY) {
    acl_tag_t tag{};
    if (::acl_get_tag_type(entry, &tag) != 0 || tag != ACL_EXTENDED_DENY) {
      allows = true;
      break;
    }
  }
  ::acl_free(acl);
  return allows;
}

} // namespace auth
} // namespace cmdatl
#else
namespace cmdatl {
namespace auth {

/**
 * @brief Whether an entry's access control list allows more than its mode bits show: never, as a POSIX ACL's grants show
 *   in the group bits.
 * @param path The entry.
 * @return False.
 */
inline bool acl_allows(const std::filesystem::path& path) {
  (void)path;
  return false;
}

} // namespace auth
} // namespace cmdatl
#endif

namespace cmdatl {
namespace auth {

/** @brief A file of a broker folder. */
struct AdapterFile {
  /** @brief Its path relative to the folder. */
  std::string relative_;
  /** @brief Its size when it was checked. */
  std::uint64_t size_{0};
};

/**
 * @brief Why an entry of a broker folder cannot be trusted: not the user's, writable by group or others, an access
 *   control list allowing access, or not the kind expected (a link, a device, a FIFO).
 * @param path The entry, for the message.
 * @param info Its `lstat`.
 * @param directory Whether a directory is expected (else a regular file).
 * @return The reason, or none.
 */
inline std::optional<std::string> untrusted(
  const std::filesystem::path& path, const struct stat& info, bool directory
) {
  if (directory ? !S_ISDIR(info.st_mode) : !S_ISREG(info.st_mode)) {
    return path.string() + " is not a " + (directory ? "directory" : "regular file") + " (links are not followed)";
  }
  if (info.st_uid != ::geteuid()) {
    return path.string() + " is not owned by this user";
  }
  if ((info.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
    return path.string() + " is writable by its group or others";
  }
  if (acl_allows(path)) {
    return path.string() + " has an access control list allowing access (ls -le shows it; chmod -N removes it)";
  }
  return std::nullopt;
}

/**
 * @brief Checks every directory on the way to a broker folder, as the path is written (never simplified, so a link
 *   before a `..` is seen): each is owned by the user or root, and is not writable by its group or others unless its
 *   sticky bit is set, nor through an access control list; a link on the way is owned by the user or root, and the
 *   directories it leads to are checked when the canonical path is.
 * @param folder The folder, absolute; the folder itself is not checked here.
 * @return Why another user could replace the folder, or none.
 */
inline std::optional<std::string> unsafe_way(const std::filesystem::path& folder) {
  std::filesystem::path at;
  for (const auto& part : folder.parent_path()) {
    at /= part;
    struct stat info{};
    if (::lstat(at.c_str(), &info) != 0) {
      return at.string() + " cannot be read";
    }
    const bool owned = info.st_uid == ::geteuid() || info.st_uid == 0;
    if (!owned) {
      return at.string() + " belongs to another user, who could replace what is in it";
    }
    if (S_ISLNK(info.st_mode)) {
      continue;
    }
    if (!S_ISDIR(info.st_mode)) {
      return at.string() + " is not a directory";
    }
    const bool sticky = (info.st_mode & S_ISVTX) != 0;
    if ((info.st_mode & (S_IWGRP | S_IWOTH)) != 0 && !sticky) {
      return at.string() + " is writable by its group or others, who could replace what is in it";
    }
    if (acl_allows(at)) {
      return at.string() + " has an access control list allowing access (ls -le shows it; chmod -N removes it)";
    }
  }
  return std::nullopt;
}

/**
 * @brief Lists a broker folder's files, checking every directory and file on the way, within the bounds.
 * @param folder The folder.
 * @param files Set to its files, sorted by relative path.
 * @param problem Why it was refused.
 * @return `FOLDER`, `INVALID` (beyond a bound, unreadable) or `UNSAFE`.
 */
inline BrokerFound list_folder(
  const std::filesystem::path& folder, std::vector<AdapterFile>& files, std::string& problem
) {
  files.clear();
  std::size_t entries = 0;
  std::uint64_t bytes = 0;
  // Directories still to read: (absolute path, relative path, depth).
  struct Pending {
    std::filesystem::path path_;
    std::string relative_;
    int depth_;
  };
  std::vector<Pending> pending{{folder, "", 0}};
  while (!pending.empty()) {
    const auto at = pending.back();
    pending.pop_back();
    const int fd = open_lifted(at.path_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
      problem = at.path_.string() + " cannot be opened as a directory (links are not followed)";
      return BrokerFound::UNSAFE;
    }
    DIR* dir = ::fdopendir(fd);
    if (dir == nullptr) {
      ::close(fd);
      problem = at.path_.string() + " cannot be read";
      return BrokerFound::INVALID;
    }
    struct stat self{};
    if (::fstat(fd, &self) != 0) {
      ::closedir(dir);
      problem = at.path_.string() + " cannot be read";
      return BrokerFound::INVALID;
    }
    if (const auto reason = untrusted(at.path_, self, true)) {
      ::closedir(dir);
      problem = *reason;
      return BrokerFound::UNSAFE;
    }
    std::vector<std::string> names;
    while (const auto* entry = ::readdir(dir)) {
      const std::string name(entry->d_name);
      if (name != "." && name != "..") {
        names.push_back(name);
      }
    }
    for (const auto& name : names) {
      if (++entries > MAX_ADAPTER_ENTRIES) {
        ::closedir(dir);
        problem = folder.string() + " holds more than " + std::to_string(MAX_ADAPTER_ENTRIES) +
          " entries: keep only the adapter's own files in it";
        return BrokerFound::INVALID;
      }
      const auto path = at.path_ / name;
      const auto relative = at.relative_.empty() ? name : at.relative_ + "/" + name;
      struct stat info{};
      if (::fstatat(fd, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
        ::closedir(dir);
        problem = path.string() + " cannot be read";
        return BrokerFound::INVALID;
      }
      const bool directory = S_ISDIR(info.st_mode);
      if (const auto reason = untrusted(path, info, directory)) {
        ::closedir(dir);
        problem = *reason;
        return BrokerFound::UNSAFE;
      }
      if (directory) {
        if (at.depth_ + 1 > MAX_ADAPTER_DEPTH) {
          ::closedir(dir);
          problem = path.string() + " is nested deeper than " + std::to_string(MAX_ADAPTER_DEPTH) + " levels";
          return BrokerFound::INVALID;
        }
        pending.push_back({path, relative, at.depth_ + 1});
        continue;
      }
      bytes += static_cast<std::uint64_t>(info.st_size);
      if (bytes > MAX_ADAPTER_BYTES) {
        ::closedir(dir);
        problem = folder.string() + " holds more than " + std::to_string(MAX_ADAPTER_BYTES >> 20) +
          " MiB: keep only the adapter's own files in it";
        return BrokerFound::INVALID;
      }
      files.push_back({relative, static_cast<std::uint64_t>(info.st_size)});
    }
    ::closedir(dir);
  }
  std::sort(files.begin(), files.end(), [](const AdapterFile& a, const AdapterFile& b) {
    return a.relative_ < b.relative_;
  });
  return BrokerFound::FOLDER;
}

/**
 * @brief Reads a broker folder's files, each checked again through the descriptor it is read from, within the bounds.
 * @param folder The folder, canonical.
 * @param out The files read.
 * @param problem Why not.
 * @return `FOLDER`, `INVALID` or `UNSAFE`.
 */
inline BrokerFound read_folder(const std::filesystem::path& folder, AdapterSnapshot& out, std::string& problem) {
  std::vector<AdapterFile> files;
  const auto listed = list_folder(folder, files, problem);
  if (listed != BrokerFound::FOLDER) {
    return listed;
  }
  out.folder_ = folder.string();
  out.files_.clear();
  std::uint64_t total = 0;
  for (const auto& file : files) {
    const auto path = folder / file.relative_;
    ScopedFd fd(open_lifted(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    struct stat info{};
    if (fd.get() < 0 || ::fstat(fd.get(), &info) != 0) {
      problem = path.string() + " cannot be opened";
      return BrokerFound::INVALID;
    }
    if (const auto reason = untrusted(path, info, false)) {
      problem = *reason;
      return BrokerFound::UNSAFE;
    }
    std::string bytes;
    const auto read = read_whole(fd.get(), static_cast<std::size_t>(MAX_ADAPTER_BYTES - total), bytes);
    if (read.status_ != FileRead::Status::OK) {
      problem = path.string() + " was not read: " + read.text(static_cast<std::size_t>(MAX_ADAPTER_BYTES - total));
      return BrokerFound::INVALID;
    }
    total += bytes.size();
    out.files_.emplace_back(file.relative_, std::move(bytes));
  }
  return BrokerFound::FOLDER;
}

/** @brief Reads an atlbroker spec, checked as a folder's files are; the login is bound to its canonical path. */
inline BrokerLookup lookup_spec(
  const std::string& name, const std::filesystem::path& given, const SpecReader& read_spec
) {
  BrokerLookup found;
  struct stat info{};
  if (::lstat(given.c_str(), &info) != 0) {
    found.problem_ = "no spec " + given.string();
    return found;
  }
  found.found_ = BrokerFound::INVALID;
  std::error_code ec;
  const auto file = std::filesystem::canonical(given, ec);
  if (ec) {
    found.problem_ = given.string() + " cannot be resolved";
    return found;
  }
  for (const auto& path : {given, file}) {
    if (auto reason = unsafe_way(path)) {
      found.found_ = BrokerFound::UNSAFE;
      found.problem_ = std::move(*reason);
      return found;
    }
  }
  ScopedFd fd(open_lifted(given.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
  if (fd.get() < 0 || ::fstat(fd.get(), &info) != 0) {
    found.problem_ = given.string() + " cannot be opened as a file (links are not followed)";
    return found;
  }
  if (auto reason = untrusted(given, info, false)) {
    found.found_ = BrokerFound::UNSAFE;
    found.problem_ = std::move(*reason);
    return found;
  }
  std::string bytes;
  const auto read = read_whole(fd.get(), MAX_BROKER_TOML_BYTES, bytes);
  if (read.status_ != FileRead::Status::OK) {
    found.problem_ = given.string() + " was not read: " + read.text(MAX_BROKER_TOML_BYTES);
    return found;
  }
  if (!read_spec) {
    found.problem_ = given.string() + " is an atlbroker spec, which this command does not read";
    return found;
  }
  UserBroker broker;
  broker.entry_.name_ = name;
  if (auto refused = read_spec(given.string(), bytes, broker)) {
    found.problem_ = std::string(refused->body_["error"].as_object()["message"].as_string());
    found.refusal_ = std::move(refused);
    return found;
  }
  broker.folder_ = file;
  broker.snapshot_.name_ = name;
  broker.snapshot_.folder_ = file.string();
  broker.snapshot_.spec_ = true;
  broker.snapshot_.files_.emplace_back("spec.toml", std::move(bytes));
  std::sort(broker.snapshot_.files_.begin(), broker.snapshot_.files_.end());
  found.found_ = BrokerFound::FOLDER;
  found.folder_ = std::move(broker);
  return found;
}

/**
 * @brief Finds the broker folder or the spec at a path, checked and read once (`lookup_broker`).
 * @param name The broker's name.
 * @param adapter The path, absolute and as written.
 * @param read_spec Reads a spec.
 * @return What was found.
 */
inline BrokerLookup lookup_folder(const std::string& name, const std::string& adapter, const SpecReader& read_spec) {
  BrokerLookup found;
  std::string written = adapter;
  while (written.size() > 1 && written.back() == '/') {
    written.pop_back();
  }
  const std::filesystem::path given(written);
  struct stat info{};
  const bool listed = ::lstat(given.c_str(), &info) == 0;
  if (given.extension() == ".toml" && !(listed && S_ISDIR(info.st_mode))) {
    return lookup_spec(name, given, read_spec);
  }
  if (!listed) {
    found.problem_ = "no broker folder " + given.string();
    return found;
  }
  if (auto reason = untrusted(given, info, true)) {
    found.found_ = BrokerFound::UNSAFE;
    found.problem_ = std::move(*reason);
    return found;
  }
  std::error_code ec;
  const auto folder = std::filesystem::canonical(given, ec);
  if (ec) {
    found.found_ = BrokerFound::INVALID;
    found.problem_ = given.string() + " cannot be resolved";
    return found;
  }
  // The path as written, then where it leads: a link on the way is followed only into directories that are checked.
  for (const auto& path : {given, folder}) {
    if (auto reason = unsafe_way(path)) {
      found.found_ = BrokerFound::UNSAFE;
      found.problem_ = std::move(*reason);
      return found;
    }
  }
  UserBroker broker;
  const auto read = read_folder(folder, broker.snapshot_, found.problem_);
  if (read != BrokerFound::FOLDER) {
    found.found_ = read;
    return found;
  }
  const auto& files = broker.snapshot_.files_;
  const auto file = [&files](const std::string& relative) -> const std::string* {
    for (const auto& entry : files) {
      if (entry.first == relative) {
        return &entry.second;
      }
    }
    return nullptr;
  };
  const auto* toml = file("broker.toml");
  if (toml == nullptr || file("adapter.hpp") == nullptr) {
    found.found_ = BrokerFound::INVALID;
    found.problem_ = folder.string() + " needs broker.toml and adapter.hpp";
    return found;
  }
  const auto path = folder / "broker.toml";
  if (toml->size() > MAX_BROKER_TOML_BYTES) {
    found.found_ = BrokerFound::INVALID;
    found.problem_ = path.string() + " holds more than " + std::to_string(MAX_BROKER_TOML_BYTES >> 10) + " KiB";
    return found;
  }
  auto snapshot = std::move(broker.snapshot_);
  if (const auto problem = read_broker_toml(name, *toml, broker)) {
    found.found_ = BrokerFound::INVALID;
    found.problem_ = path.string() + ":" + *problem;
    return found;
  }
  snapshot.name_ = name;
  broker.folder_ = folder;
  broker.snapshot_ = std::move(snapshot);
  found.found_ = BrokerFound::FOLDER;
  found.folder_ = std::move(broker);
  return found;
}

} // namespace auth
} // namespace cmdatl
