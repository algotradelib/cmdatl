#pragma once

// Files on Windows, included by files.hpp.

#include <process.h>

namespace cmdatl {
namespace sys {

/** @brief This process's id. @return It. */
inline int process_id() noexcept {
  return ::_getpid();
}

} // namespace sys

/**
 * @brief Describes what a path names; its identity is not known here, so every file has the same one.
 * @param path The path.
 * @return The description, always: neither a single regular file nor a size when its status cannot be read.
 */
inline std::optional<PathFacts> path_facts(const std::filesystem::path& path) {
  PathFacts facts;
  std::error_code ec;
  facts.single_regular_ = single_regular(path, ec);
  const auto size = facts.single_regular_ ? std::filesystem::file_size(path, ec) : 0;
  facts.size_ = ec ? 0 : size;
  return facts;
}

/** @brief The calls the account's lock makes: the library's own. */
struct LockCalls {};

} // namespace cmdatl
