#pragma once

// The system calls the account's state files go through, and the points a test may kill the process at.
//
// In cmdatl these are the real calls, inline.
// Only the separate fault-test executable defines CMDATL_FAULT_HOOKS, in every one of its translation units, and gives
// its own definitions: so no translation unit sees both an inline definition and the test's, and no shipping binary
// carries a fault switch.

#include <filesystem>
#include <system_error>

namespace cmdatl {
namespace sys {

#if defined(CMDATL_FAULT_HOOKS)
/** @brief `std::filesystem::rename`, or the fault test's stand-in. @param from The old name. @param to The new name. */
std::error_code rename(const std::filesystem::path& from, const std::filesystem::path& to);
/** @brief `std::filesystem::symlink_status`, or the fault test's stand-in. @param path The path. @param ec The error. */
std::filesystem::file_status symlink_status(const std::filesystem::path& path, std::error_code& ec) noexcept;
/** @brief A point the fault test may kill the process at; nothing in cmdatl. @param name Such as `plans.written`. */
void kill_point(const char* name);
#else
/** @brief `std::filesystem::rename`. @param from The old name. @param to The new name. @return The error, if any. */
inline std::error_code rename(const std::filesystem::path& from, const std::filesystem::path& to) {
  std::error_code ec;
  std::filesystem::rename(from, to, ec);
  return ec;
}

/** @brief `std::filesystem::symlink_status`. @param path The path. @param ec The error, if any. @return The status. */
inline std::filesystem::file_status symlink_status(const std::filesystem::path& path, std::error_code& ec) noexcept {
  return std::filesystem::symlink_status(path, ec);
}

/** @brief A point the fault test may kill the process at; nothing here. */
inline void kill_point(const char*) noexcept {}
#endif

} // namespace sys
} // namespace cmdatl
