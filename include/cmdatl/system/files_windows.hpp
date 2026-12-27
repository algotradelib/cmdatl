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

/** @brief The calls the account's lock makes: the library's own. */
struct LockCalls {};

} // namespace cmdatl
