#pragma once

#include "./store.hpp"

#include <optional>
#include <string>

namespace cmdatl {
namespace auth {

/**
 * @brief Whether the session can show a dialog; no store on this platform, so never.
 * @return False.
 */
inline bool session_has_graphics() {
  return false;
}

/** @brief The placeholder where the system has no store in this version: it keeps nothing and answers `NONE`. */
class SystemStore : public CredentialStore {
public:
  /** @brief A store that shows no dialogs. */
  explicit SystemStore(bool) {}

  std::string kind() const override {
    return "none";
  }

  StoreList list() override {
    return {StoreStatus::NONE, {}, {}};
  }

  StoreAnswer get(const std::string&) override {
    return {StoreStatus::NONE, {}, {}};
  }

  StoreAnswer put(const std::string&, const std::string&) override {
    return {StoreStatus::NONE, {}, {}};
  }

  StoreAnswer remove(const std::string&) override {
    return {StoreStatus::NONE, {}, {}};
  }

  std::optional<Reply> change_refusal() const override {
    return no_store_reply();
  }
};

} // namespace auth
} // namespace cmdatl
