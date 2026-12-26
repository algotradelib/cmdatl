#pragma once

// The build cache's commands: where it is (`cache dir`), how large each of its folders is (`cache size`), and clearing
// the builds no process is using (`cache clean`).
//
// A clean touches only what looks like a shape `build_driver` makes under `drivers/`: a real directory named as
// `shape_name` names one, holding its `lock`. Under that lock, taken without waiting, it removes the shape's `src/`,
// `next/` and `build/`, which the next build of the shape makes again; the shape's folder and its lock stay, so a build
// waiting on the lock gets the same file when the clean lets go. A name and a lock show the layout, not who made it:
// `drivers/` is reserved for cmdatl's builds, as the docs say.

#include "../core/reply.hpp"
#include "../system/lock.hpp"
#include "../system/process.hpp"
#include "./build.hpp"
#include "./spec.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace cmdatl {
namespace cache {

/** @brief The folders of cmdatl's cache that `cache size` measures. */
inline constexpr const char* BUCKETS[] = {"drivers", "backtests", "calendars", "tokens"};

/** @brief The folders inside a shape that a clean removes: what the next build makes again. */
inline constexpr const char* CLEARED_FOLDERS[] = {"src", "next", "build"};

/** @brief What `cache.partial` tells its caller to do. */
inline constexpr const char* PARTIAL_NEXT = "read failed[].error; a permission error needs the operator";

/**
 * @brief cmdatl's cache folder, `<base>/cmdatl`, as the build cache's root names it.
 * @return The folder, or nothing when neither `XDG_CACHE_HOME` nor `HOME` is absolute.
 */
inline std::optional<std::string> cache_dir() {
  const auto root = build::cache_root();
  if (!root) {
    return std::nullopt;
  }
  return std::filesystem::path(*root).parent_path().string();
}

/**
 * @brief The refusal when the cache's folder cannot be named.
 * @return The reply.
 */
inline Reply unresolved_reply() {
#if defined(_WIN32)
  return error_reply(Exit::FAILED, "cache.unavailable", "neither XDG_CACHE_HOME nor LOCALAPPDATA is an absolute path");
#else
  return error_reply(Exit::FAILED, "cache.unavailable", "neither XDG_CACHE_HOME nor HOME names an absolute directory");
#endif
}

/**
 * @brief Whether a name is one `shape_name` makes: a program's struct, `-`, then 16 lowercase hex digits.
 * @param name The name.
 * @return Whether it is.
 */
inline bool shape_named(const std::string& name) {
  constexpr std::size_t DIGITS = 16;
  if (name.size() < DIGITS + 2 || name[name.size() - DIGITS - 1] != '-') {
    return false;
  }
  const auto digits = name.substr(name.size() - DIGITS);
  const bool hex = std::all_of(digits.begin(), digits.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
  return hex && spec::valid_struct(name.substr(0, name.size() - DIGITS - 1));
}

/**
 * @brief `cmdatl cache dir`: where cmdatl's cache is.
 * @return The reply: `path`.
 */
inline Reply dir_reply() {
  const auto dir = cache_dir();
  if (!dir) {
    return unresolved_reply();
  }
  Reply reply;
  reply.body_["path"] = *dir;
  return reply;
}

/**
 * @brief Whether a path is a real folder, not a link to one.
 * @param path The path.
 * @param why Set to the reason it is not; left empty when nothing is there.
 * @return Whether it is.
 */
inline bool real_folder(const std::filesystem::path& path, std::string& why) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (!std::filesystem::status_known(status)) {
    why = ec.message();
  } else if (std::filesystem::exists(status) && !std::filesystem::is_directory(status)) {
    why = "it is not a directory (or is a symbolic link)";
  }
  return std::filesystem::is_directory(status);
}

/** @brief A folder's size as `cache size` reports it. */
struct Measured {
  /** @brief The sum of its regular files' sizes, links never followed. */
  std::uint64_t bytes_{0};
  /** @brief Its entries, at the top level. */
  std::uint64_t entries_{0};
  /** @brief The first failure, with the path it happened at; empty when every part was read. */
  std::string error_;
};

/**
 * @brief Adds a directory's regular files' sizes to a measurement, links never followed.
 * @param dir The directory.
 * @param top Whether its entries are counted.
 * @param measured Where the sizes and the first failure go.
 */
inline void measure_tree(const std::filesystem::path& dir, bool top, Measured& measured) {
  const auto note = [&measured](const std::filesystem::path& at, const std::error_code& ec) {
    if (ec && measured.error_.empty()) {
      measured.error_ = at.string() + ": " + ec.message();
    }
  };
  std::error_code listing;
  std::filesystem::directory_iterator entry(dir, listing);
  for (; !listing && entry != std::filesystem::directory_iterator(); entry.increment(listing)) {
    measured.entries_ += top ? 1 : 0;
    std::error_code ec;
    const auto status = entry->symlink_status(ec);
    if (std::filesystem::is_directory(status)) {
      measure_tree(entry->path(), false, measured);
    } else if (std::filesystem::is_regular_file(status)) {
      const auto size = entry->file_size(ec);
      measured.bytes_ += ec ? 0 : size;
    }
    note(entry->path(), ec);
  }
  note(dir, listing);
}

/**
 * @brief `cmdatl cache size`: each folder's bytes and entries, links never followed; it reads only.
 * @return The reply: `path`, an object per folder, and `bytes` in total; `cache.unavailable` with the same fields when
 *   a part could not be read, so a partial count never reads as a success.
 */
inline Reply size_reply() {
  const auto dir = cache_dir();
  if (!dir) {
    return unresolved_reply();
  }
  Reply reply;
  reply.body_["path"] = *dir;
  std::uint64_t total = 0;
  std::string first_error;
  for (const std::string bucket : BUCKETS) {
    Measured measured;
    std::string at = *dir;
    std::string why;
    if (real_folder(at, why) && real_folder(at += "/" + bucket, why)) {
      measure_tree(at, true, measured);
    } else if (!why.empty()) {
      measured.error_ = at + ": " + why;
    }
    json::object out;
    out["bytes"] = measured.bytes_;
    out["entries"] = measured.entries_;
    if (!measured.error_.empty()) {
      out["error"] = measured.error_;
      if (first_error.empty()) {
        first_error = measured.error_;
      }
    }
    reply.body_[bucket] = std::move(out);
    total += measured.bytes_;
  }
  reply.body_["bytes"] = total;
  if (first_error.empty()) {
    return reply;
  }
  auto failed = error_reply(
    Exit::FAILED, "cache.unavailable", "the cache could not be read whole: " + first_error,
    "the operator makes that folder readable; the counts in this reply leave out what could not be read"
  );
  for (const auto& field : reply.body_) {
    failed.body_[field.key()] = field.value();
  }
  return failed;
}

/** @brief What one shape's clean came to. */
enum class ShapeClean {
  /** @brief Its contents were removed. */
  CLEARED,
  /** @brief It held nothing to remove. */
  EMPTY,
  /** @brief Another process holds its lock. */
  IN_USE,
  /** @brief It is not a shape cmdatl made: by its type, or a missing lock. */
  IGNORED,
  /** @brief Something could not be removed or read. */
  FAILED,
};

/**
 * @brief Clears one entry of `drivers/` if it is a shape: its `src/`, `next/` and `build/`, under its lock.
 * @param shape The entry.
 * @param error Set to the failure, for `FAILED`.
 * @return What happened.
 */
inline ShapeClean clean_shape(const std::filesystem::path& shape, std::string& error) {
  std::error_code ec;
  const auto folder = std::filesystem::symlink_status(shape, ec);
  if (
    !shape_named(shape.filename().string()) ||
    (std::filesystem::status_known(folder) && !std::filesystem::is_directory(folder))
  ) {
    return ShapeClean::IGNORED;
  }
  // The lock as build_driver makes it, never created here.
  const auto file = std::filesystem::symlink_status(shape / "lock", ec);
  if (!std::filesystem::status_known(file)) {
    error = "lock: " + ec.message();
    return ShapeClean::FAILED;
  }
  if (!std::filesystem::is_regular_file(file)) {
    return ShapeClean::IGNORED;
  }
  using Lock = algotradelib::runner::FileLock<LockCalls>;
  Lock lock((shape / "lock").string());
  const auto no = []() {
    return false;
  };
  const auto taken = lock.acquire(std::chrono::milliseconds(0), build::SHAPE_LOCK_STEP, no, no);
  if (taken == Lock::Outcome::BUSY) {
    return ShapeClean::IN_USE;
  }
  if (taken != Lock::Outcome::HELD) {
    error = "lock: " +
      std::string(
        taken == Lock::Outcome::NOT_SINGLE ?
          "it is not a regular file with one name" :
          std::strerror(lock.error_number())
      );
    return ShapeClean::FAILED;
  }
  bool removed = false;
  for (const std::string name : CLEARED_FOLDERS) {
    const auto status = std::filesystem::symlink_status(shape / name, ec);
    if (std::filesystem::is_directory(status)) {
      std::filesystem::remove_all(shape / name, ec);
      removed = removed || !ec;
    } else if (std::filesystem::status_known(status)) {
      continue;
    }
    if (ec && error.empty()) {
      error = name + ": " + ec.message();
    }
  }
  if (!error.empty()) {
    return ShapeClean::FAILED;
  }
  return removed ? ShapeClean::CLEARED : ShapeClean::EMPTY;
}

/**
 * @brief The reply's counts: what a clean came to.
 * @param reply The reply the fields go in.
 * @param cleared The shapes cleared.
 * @param in_use The shapes another process holds.
 * @param ignored The entries left alone.
 * @param failed The failures.
 */
inline void put_counts(
  Reply& reply, std::uint64_t cleared, std::uint64_t in_use, std::uint64_t ignored, json::array failed
) {
  reply.body_["cleared"] = cleared;
  reply.body_["in_use"] = in_use;
  reply.body_["ignored"] = ignored;
  reply.body_["failed"] = std::move(failed);
}

/**
 * @brief `cmdatl cache clean`: clears every build no process is using, under its lock; the shape's folder and lock
 *   stay, and nothing but `drivers/` is touched.
 * @return The reply: `cleared`, `in_use`, `ignored`, `failed`; `cache.partial` with the same fields when something
 *   could not be cleared.
 */
inline Reply clean_reply() {
  const auto dir = cache_dir();
  if (!dir) {
    return unresolved_reply();
  }
  Reply done;
  put_counts(done, 0, 0, 0, json::array{});
  const auto refuse = [](const std::string& path, const std::string& why) {
    return error_reply(
      Exit::FAILED, "cache.unavailable", path + " cannot be cleaned: " + why + "; nothing was cleared",
      "the operator checks " + path
    );
  };
  const std::string drivers = *dir + "/drivers";
  for (const auto& path : {*dir, drivers}) {
    std::string why;
    if (!real_folder(path, why)) {
      return why.empty() ? done : refuse(path, why);
    }
  }
  build::write_cache_tag(drivers);
  std::vector<std::filesystem::path> shapes;
  std::error_code ec;
  for (
    std::filesystem::directory_iterator entry(drivers, ec); !ec && entry != std::filesystem::directory_iterator();
    entry.increment(ec)
  ) {
    if (entry->path().filename() != build::CACHE_TAG_NAME) {
      shapes.push_back(entry->path());
    }
  }
  if (ec) {
    return refuse(drivers, ec.message());
  }
  std::sort(shapes.begin(), shapes.end());
  std::uint64_t cleared = 0;
  std::uint64_t in_use = 0;
  std::uint64_t ignored = 0;
  json::array failed;
  for (const auto& shape : shapes) {
    // Ctrl-C, SIGTERM or SIGHUP stops the clean between two shapes, never inside one.
    if (interrupted()) {
      auto reply = error_reply(
        Exit::INTERRUPTED, "interrupted", "interrupted by a signal: the clean stopped between two builds",
        "run the command again", true
      );
      put_counts(reply, cleared, in_use, ignored, std::move(failed));
      return reply;
    }
    std::string error;
    switch (clean_shape(shape, error)) {
      case ShapeClean::CLEARED:
        ++cleared;
        break;
      case ShapeClean::EMPTY:
        break;
      case ShapeClean::IN_USE:
        ++in_use;
        break;
      case ShapeClean::IGNORED:
        ++ignored;
        break;
      case ShapeClean::FAILED:
        failed.push_back(json::object{{"path", shape.string()}, {"error", error}});
        break;
    }
  }
  if (failed.empty()) {
    put_counts(done, cleared, in_use, ignored, std::move(failed));
    return done;
  }
  const auto count = failed.size();
  auto reply = error_reply(
    Exit::FAILED, "cache.partial",
    std::to_string(count) + (count == 1 ? " build" : " builds") + " could not be cleared", PARTIAL_NEXT
  );
  put_counts(reply, cleared, in_use, ignored, std::move(failed));
  return reply;
}

} // namespace cache
} // namespace cmdatl
