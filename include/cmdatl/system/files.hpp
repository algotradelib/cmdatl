#pragma once

#include "./syscalls.hpp"

#include <algotradelib/src/core/path_text.hpp>
#include <algotradelib/src/network/folders.hpp>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace cmdatl {

/** @brief cmdatl's folder in the user's cache. */
inline constexpr const char* CACHE_FOLDER = "cmdatl";
static_assert(CACHE_FOLDER != algotradelib::network::SHARED_CACHE, "cmdatl needs a cache folder of its own");

/**
 * @brief A folder of cmdatl's cache: `cmdatl/<name>` in the user's cache (`network::cache_folder`).
 * @param name The folder's name, such as `drivers`.
 * @return The folder, or nothing.
 */
inline std::optional<std::string> cache_folder(const char* name) {
  const auto folder = algotradelib::network::cache_folder(std::filesystem::path(CACHE_FOLDER) / name);
  return folder ? std::optional<std::string>(folder->string()) : std::nullopt;
}

using algotradelib::network::make_private_folders;
using algotradelib::network::token_folder;

/**
 * @brief What the operator does after the token store refused: `chmod` only when the reason is that the folder or a
 *   file in it is not private.
 * @param reason The store's reason (the library's fixed text).
 * @param then What follows, such as `starts the run again`.
 * @return The text.
 */
inline std::string token_store_next(const std::string& reason, const std::string& then) {
  const auto named = token_folder();
  const auto folder = named ? algotradelib::path_text(*named) : std::string("the token folder");
  if (reason.find("not private") != std::string::npos) {
    return "the operator makes " + folder + " private (chmod 700 on it, chmod 600 on each file in it), then " + then;
  }
  return "the operator checks " + folder + ", then " + then;
}

/** @brief How reading a whole file ended. */
struct FileRead {
  /** @brief What happened. */
  enum class Status {
    OK,
    NOT_REGULAR,
    TOO_LARGE,
    FAILED,
    SHORT,
    CHANGED,
  };
  /** @brief What happened. */
  Status status_{Status::OK};
  /** @brief The error number, for `FAILED`. */
  int error_{0};

  /**
   * @brief The outcome for a person.
   * @param limit The size limit that applied.
   * @return The text, such as `it is not a regular file`.
   */
  std::string text(std::size_t limit) const {
    switch (status_) {
      case Status::OK:
        return "read";
      case Status::NOT_REGULAR:
        return "it is not a regular file";
      case Status::TOO_LARGE:
        return "it is larger than " + std::to_string(limit) + " bytes";
      case Status::FAILED:
        return std::string("it could not be read: ") + std::strerror(error_);
      case Status::SHORT:
        return "it ended before its size was read";
      case Status::CHANGED:
        return "its size changed while it was read";
    }
    return "unknown";
  }
};

/**
 * @brief Whether a path, no link followed, is a regular file with one name.
 * @param path The path.
 * @param ec Set when its status cannot be read, also when nothing is there.
 * @return Whether it is.
 */
inline bool single_regular(const std::filesystem::path& path, std::error_code& ec) noexcept {
  return std::filesystem::is_regular_file(sys::symlink_status(path, ec)) &&
    std::filesystem::hard_link_count(path, ec) == 1;
}

/** @brief What a path names, no link followed (`path_facts`). */
struct PathFacts {
  /** @brief Whether it is a regular file with one name. */
  bool single_regular_{false};
  /** @brief Its size in bytes. */
  std::uintmax_t size_{0};
  /** @brief Which file it is: its device and inode. */
  std::pair<std::uint64_t, std::uint64_t> identity_{0, 0};
};

} // namespace cmdatl

#if defined(_WIN32)
#include "./files_windows.hpp"
#else
#include "./files_posix.hpp"
#endif

namespace cmdatl {

/**
 * @brief Reads a regular file whole, following a link: its size first, then one read, which must end at that size.
 * @param path The file.
 * @param limit The largest size accepted.
 * @param out Where the bytes go.
 * @return How it ended.
 */
inline FileRead read_whole(const std::filesystem::path& path, std::size_t limit, std::string& out) {
  std::error_code ec;
  const auto status = std::filesystem::status(path, ec);
  if (std::filesystem::exists(status) && !std::filesystem::is_regular_file(status)) {
    return {FileRead::Status::NOT_REGULAR};
  }
  const auto size = std::filesystem::file_size(path, ec);
  if (ec) {
    return {FileRead::Status::FAILED, ec.default_error_condition().value()};
  }
  if (size > limit) {
    return {FileRead::Status::TOO_LARGE};
  }
  errno = 0;
  std::ifstream in(path, std::ios::binary);
  // One byte more than the size, so a file that grew does not match.
  out.resize(static_cast<std::size_t>(size) + 1);
  in.read(out.data(), static_cast<std::streamsize>(out.size()));
  if (!in.is_open() || in.bad()) {
    return {FileRead::Status::FAILED, errno != 0 ? errno : EIO};
  }
  const auto got = static_cast<std::uintmax_t>(in.gcount());
  out.resize(static_cast<std::size_t>(size));
  if (got != size) {
    return {got < size ? FileRead::Status::SHORT : FileRead::Status::CHANGED};
  }
  return {};
}

/**
 * @brief `read_whole` for a file of the account's folder: a link or a file with a second name is `NOT_REGULAR`.
 * @param path The file.
 * @param limit The largest size accepted.
 * @param out Where the bytes go.
 * @return How it ended; `FAILED` with `ENOENT` when there is none.
 */
inline FileRead read_state_file(const std::filesystem::path& path, std::size_t limit, std::string& out) {
  std::error_code ec;
  if (!single_regular(path, ec)) {
    return {ec ? FileRead::Status::FAILED : FileRead::Status::NOT_REGULAR, ec.default_error_condition().value()};
  }
  return read_whole(path, limit, out);
}

} // namespace cmdatl
