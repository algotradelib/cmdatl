#pragma once

#include "../system/files.hpp"

#include <algotradelib/network>

#include <string>

namespace cmdatl {

using algotradelib::network::paced_client;
using algotradelib::network::run_paced_client;

/**
 * @brief The stores a built-in client is constructed with: the library's shared ones; without a cache folder they
 *   refuse at their first use.
 * @return The token store and the calendar cache.
 */
inline algotradelib::network::ClientStores run_client_stores() {
  return algotradelib::network::file_stores();
}

} // namespace cmdatl
