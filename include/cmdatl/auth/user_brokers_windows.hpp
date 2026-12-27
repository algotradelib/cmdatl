#pragma once

// Broker folders on Windows, included by user_brokers.hpp: not read in this version.

namespace cmdatl {
namespace auth {

/** @brief Why no broker folder is read. */
inline constexpr const char* FOLDERS_UNREAD = "broker folders are read on macOS and Linux only in this version";

/**
 * @brief Reads no broker folder.
 * @param folder The folder.
 * @param out Left empty.
 * @param problem Why not.
 * @return `INVALID`.
 */
inline BrokerFound read_folder(const std::filesystem::path& folder, AdapterSnapshot& out, std::string& problem) {
  (void)folder;
  (void)out;
  problem = FOLDERS_UNREAD;
  return BrokerFound::INVALID;
}

/**
 * @brief Finds no broker folder and no spec.
 * @param name The broker's name.
 * @param adapter The path.
 * @param read_spec Reads a spec.
 * @return `NOT_FOUND`.
 */
inline BrokerLookup lookup_folder(const std::string& name, const std::string& adapter, const SpecReader& read_spec) {
  (void)name;
  (void)adapter;
  (void)read_spec;
  BrokerLookup found;
  found.problem_ = FOLDERS_UNREAD;
  return found;
}

} // namespace auth
} // namespace cmdatl
