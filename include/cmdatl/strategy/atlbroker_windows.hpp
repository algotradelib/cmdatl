#pragma once

// Generating a spec's header on Windows, included by atlbroker.hpp: not done in this version.

namespace cmdatl {

inline std::optional<Reply> generate_spec(
  const std::string& atlbroker, const std::string& written, const std::string& bytes, auth::UserBroker& out
) {
  (void)atlbroker;
  (void)written;
  (void)bytes;
  (void)out;
  return error_reply(Exit::FAILED, "unavailable.platform", "specs are read on macOS and Linux only in this version");
}

} // namespace cmdatl
