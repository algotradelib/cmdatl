#pragma once

// Logins from cmdatl's variables (`Broker::env_vars_`, one per login field), in a build with `CMDATL_AUTH_ENV`:
// `src/main.cpp` registers them first (`environment_registration`), and `open_store` then returns this store.

#include "../system/process.hpp"
#include "./brokers.hpp"
#include "./store.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace cmdatl {
namespace auth {

/** @brief The variables taken at start, by name (empty values included). */
using EnvLogins = std::map<std::string, std::string>;

/**
 * @brief Copies cmdatl's variables, overwrites their values in place (`ps -E` and `/proc/<pid>/environ` read the
 *   original bytes) and removes them, so no child inherits them; called once, before any thread or child.
 * @return The values; for a name listed twice, the first, as `getenv` reads it.
 */
inline EnvLogins take_env_logins() {
  std::set<std::string, std::less<>> names;
  for (const auto& broker : brokers()) {
    names.insert(broker.env_vars_.begin(), broker.env_vars_.end());
    if (!broker.name_variable_.empty()) {
      names.insert(broker.name_variable_);
    }
  }
  EnvLogins taken;
#if defined(_WIN32)
  char** const first = _environ;
#else
  char** const first = environ;
#endif
  for (char** at = first; at != nullptr && *at != nullptr; ++at) {
    char* equals = std::strchr(*at, '=');
    if (equals == nullptr || names.count(std::string_view(*at, static_cast<std::size_t>(equals - *at))) == 0) {
      continue;
    }
    taken.emplace(std::string(*at, equals), std::string(equals + 1));
    // `NAME=` is kept, so unsetenv finds the entry.
    for (volatile char* byte = equals + 1; *byte != '\0'; ++byte) {
      *byte = '\0';
    }
  }
  for (const auto& name : names) {
    for (int i = 0; i < 64 && std::getenv(name.c_str()) != nullptr; ++i) {
#if defined(_WIN32)
      ::_putenv_s(name.c_str(), "");
#else
      ::unsetenv(name.c_str());
#endif
    }
  }
  return taken;
}

/**
 * @brief The logins the variables hold: a broker's keys answer either of its environments, the one the operator file's
 *   account names (`get("kis/real")`), checked as `auth login` checks a document. No `*_DEMO` is read. Keeps nothing.
 */
class EnvStore : public CredentialStore {
public:
  /** @param logins The variables (`take_env_logins`). */
  explicit EnvStore(EnvLogins logins) : logins_(std::move(logins)) {}

  std::string kind() const override {
    return "environment";
  }

  StoreList list() override {
    StoreList out;
    out.status_ = StoreStatus::OK;
    for (const auto& broker : brokers()) {
      for (const bool demo : {true, false}) {
        if ((demo ? broker.has_demo_ : true) && login_of(broker, demo)) {
          out.names_.push_back(broker.name_ + (demo ? "/demo" : "/real"));
        }
      }
    }
    std::sort(out.names_.begin(), out.names_.end());
    return out;
  }

  StoreAnswer get(const std::string& name) override {
    StoreAnswer answer;
    answer.status_ = StoreStatus::NOT_FOUND;
    const auto slash = name.find('/');
    const auto* broker = find_broker(name.substr(0, slash));
    const auto environment = slash == std::string::npos ? std::string() : name.substr(slash + 1);
    const bool demo = environment == "demo";
    if (broker != nullptr && (environment == "real" || (demo && broker->has_demo_))) {
      if (auto text = login_of(*broker, demo)) {
        answer.status_ = StoreStatus::OK;
        answer.value_ = std::move(*text);
      }
    }
    return answer;
  }

  StoreAnswer put(const std::string&, const std::string&) override {
    return {};
  }

  StoreAnswer remove(const std::string&) override {
    return {};
  }

  bool from_environment() const override {
    return true;
  }

  std::string missing_hint(const std::string& name) const override {
    const auto* broker = find_broker(name.substr(0, name.find('/')));
    std::string variables;
    for (const auto& variable : broker != nullptr ? broker->env_vars_ : std::vector<std::string>()) {
      variables += (variables.empty() ? "" : ", ") + variable;
    }
    if (broker != nullptr && !broker->name_variable_.empty()) {
      variables += ", " + broker->name_variable_ + " (the account's name)";
    }
    const std::string folder = "a broker folder needs a cmdatl built without CMDATL_AUTH_ENV";
    if (variables.empty()) {
      return folder;
    }
    return "the operator sets " + variables + " (each at most 1,024 bytes) before cmdatl starts; " + folder;
  }

  /**
   * @brief A broker's login from the variables, for one environment.
   * @return The canonical document, or none when a required variable is unset, any is over 1,024 bytes (never
   *   replaced by a default), or the loader refuses it.
   */
  std::optional<std::string> login_of(const Broker& broker, bool demo) const {
    json::object document;
    for (std::size_t i = 0; i < broker.env_vars_.size() && i < broker.fields_.size(); ++i) {
      const auto found = logins_.find(broker.env_vars_[i]);
      // An empty value counts as unset; the bound is a sanity bound (CREDENTIAL_PAYLOAD_MAX bounds the frame).
      if (found == logins_.end() || found->second.empty()) {
        continue;
      }
      if (found->second.size() > 1024) {
        return std::nullopt;
      }
      document[broker.fields_[i].json_] = found->second;
    }
    json::object canonical;
    if (canonical_document(broker, broker.has_demo_ && demo, document, canonical)) {
      return std::nullopt;
    }
    // A broker whose login names no account: its name, kept as its number (checked where it is read).
    if (
      const auto found = logins_.find(broker.name_variable_);
      broker.names_account_ && found != logins_.end() && !found->second.empty()
    ) {
      if (found->second.size() > 1024) {
        return std::nullopt;
      }
      canonical[std::string(brokers::ACCOUNT_NUMBER_KEY)] = found->second;
    }
    auto text = json::serialize(canonical);
    try {
      broker.read_(text, "the environment's login");
    } catch (const std::exception&) {
      return std::nullopt;
    }
    return text;
  }

  /** @brief The variables taken at start, for `auth status`. */
  const EnvLogins logins_;
};

/** @brief What `main` registers: the variables, and how a listing broker's account is read. */
struct EnvRegistration {
  EnvLogins logins_;
  /** @brief One read of the broker's account listing on the shared token store; throws with no reply text. */
  std::string (*discover_)(std::string_view word, const std::string& login){nullptr};
};

/** @brief The registration; none unless `main` made one, first thing, from `take_env_logins()`. */
inline std::optional<EnvRegistration>& environment_registration() {
  static std::optional<EnvRegistration> registration;
  return registration;
}

} // namespace auth
} // namespace cmdatl
