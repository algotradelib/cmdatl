#pragma once

#include "../core/reply.hpp"

#include <optional>
#include <string>
#include <vector>

namespace cmdatl {
namespace auth {

/** @brief How a store answered. */
enum class StoreStatus {
  /** @brief Done, or found. */
  OK,
  /** @brief No such login. */
  NOT_FOUND,
  /** @brief The store needs someone to approve or unlock it, and nobody can be asked. */
  LOCKED,
  /** @brief The store cannot be used (none running, or it failed). */
  UNAVAILABLE,
  /** @brief The system has no store in this version. */
  NONE,
};

/** @brief A store's answer about one login. */
struct StoreAnswer {
  /** @brief How it answered. */
  StoreStatus status_{StoreStatus::UNAVAILABLE};
  /**
   * @brief The login as stored, for a `get` that found it; never shown: a built-in broker's document, or the envelope
   *   binding a broker folder's document to the folder (`folder_login_text`).
   */
  std::string value_;
  /** @brief Why it failed, for a person; never a secret (an OS status code, a service's error). */
  std::string detail_;
};

/** @brief A store's list of logins. */
struct StoreList {
  /** @brief How it answered. */
  StoreStatus status_{StoreStatus::UNAVAILABLE};
  /** @brief The logins' names (`kis/demo`), sorted. */
  std::vector<std::string> names_;
  /** @brief Why it failed, for a person. */
  std::string detail_;
};

/**
 * @brief The refusal where the system has no credential store.
 * @return The reply.
 */
inline Reply no_store_reply() {
  return error_reply(
    Exit::FAILED, "auth.no_store", "this cmdatl has no credential store, so no login can be kept; nothing changed",
    "logins are kept in the macOS keychain; other systems have no store in this version"
  );
}

/** @brief `auth login` and `auth logout` where the logins come from environment variables: `auth.no_store`. */
inline Reply environment_store_reply() {
  return error_reply(
    Exit::FAILED, "auth.no_store",
    "this cmdatl reads logins from environment variables (built with CMDATL_AUTH_ENV) and keeps none; nothing changed",
    "the operator sets the variables before cmdatl starts (docs/logins.md), or uses a cmdatl built without "
    "CMDATL_AUTH_ENV"
  );
}

/**
 * @brief Where logins are kept: one item per login, named `<broker>/<environment>`, holding its canonical document.
 *
 * A store never waits on its own approval or unlock dialog when interaction is not allowed: it answers `LOCKED`.
 */
class CredentialStore {
public:
  /** @brief Destroys the store. */
  virtual ~CredentialStore() = default;

  /**
   * @brief Names the store, for `auth status`.
   * @return `keychain`, or `environment`.
   */
  virtual std::string kind() const = 0;

  /**
   * @brief Lists the logins, without reading their documents.
   * @return The list.
   */
  virtual StoreList list() = 0;

  /**
   * @brief Reads a login's document.
   * @param name The login.
   * @return The answer.
   */
  virtual StoreAnswer get(const std::string& name) = 0;

  /**
   * @brief Stores a login's document, replacing an earlier one.
   * @param name The login.
   * @param value The document.
   * @return The answer.
   */
  virtual StoreAnswer put(const std::string& name, const std::string& value) = 0;

  /**
   * @brief Removes a login.
   * @param name The login.
   * @return The answer.
   */
  virtual StoreAnswer remove(const std::string& name) = 0;

  /** @brief Whether the logins come from environment variables (a build with `CMDATL_AUTH_ENV`). */
  virtual bool from_environment() const {
    return false;
  }

  /**
   * @brief Why this store takes no change, for `auth login` and `auth logout`, asked before anything else of it.
   * @return The refusal, or nothing where it takes one.
   */
  virtual std::optional<Reply> change_refusal() const {
    return std::nullopt;
  }

  /** @brief A refusal's `next` for a login `get` did not find; empty for the caller's own (`cmdatl auth login`). */
  virtual std::string missing_hint(const std::string&) const {
    return std::string();
  }
};

} // namespace auth
} // namespace cmdatl
