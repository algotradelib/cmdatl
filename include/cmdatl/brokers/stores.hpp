#pragma once

// What every built-in broker's clients share, across clients and processes: the access tokens and the trading calendar,
// in cmdatl's cache. A run, a command and a backtest's fetch on one key reuse one token instead of asking a new one.

#include "../system/files.hpp"

#include <algotradelib/network>

#include <string>

namespace cmdatl {

using algotradelib::network::paced_client;
using algotradelib::network::run_paced_client;

/**
 * @brief The stores a built-in client is constructed with: `network::file_stores` on `token_folder()` and
 *   `cache_folder("calendars")`; without a cache folder a store names none and refuses at its first use.
 * @return The token store and the calendar cache.
 */
inline algotradelib::network::ClientStores run_client_stores() {
#if defined(_WIN32)
  return {};
#else
  return algotradelib::network::file_stores(
    token_folder().value_or(std::string()), cache_folder("calendars").value_or(std::string())
  );
#endif
}

} // namespace cmdatl
