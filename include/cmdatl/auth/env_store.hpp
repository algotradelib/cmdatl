#pragma once

// The logins of the brokers' environment variables: `src/main.cpp` takes the built-in ones at start (`env_logins`), a
// command that reads a broker folder takes the folder's, and `open_store` puts them behind the system's store.

#include "../system/process.hpp"
#include "./brokers.hpp"
#include "./store.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace cmdatl {
namespace auth {

/** @brief What the variables held when taken. */
struct EnvLogins {
  /** @brief The logins' documents, by name (`kis/demo`). */
  std::map<std::string, std::string> logins_;
  /** @brief The variables that were set, those of incomplete logins too. */
  std::set<std::string, std::less<>> names_;
  /** @brief One read of the broker's account listing on the shared token store; throws with no reply text. */
  std::string (*discover_)(std::string_view word, const std::string& login){nullptr};
};

/** @brief The logins taken; none before `main` takes them. */
inline EnvLogins& env_logins() {
  static EnvLogins taken;
  return taken;
}

/**
 * @brief Reads a broker's demo and real logins from its variables, overwrites the variables' values in place (`ps -E`
 *   and `/proc/<pid>/environ` read the original bytes) and removes them, so no later child inherits them.
 * @param broker The broker.
 * @param taken Where the logins and the names set go.
 * @throws std::runtime_error when a variable is still set.
 */
inline void take_logins(const Broker& broker, EnvLogins& taken) {
  std::set<std::string, std::less<>> names;
  for (const bool demo : {true, false}) {
    const auto variables = login_variables(broker, demo);
    for (const auto& variable : variables) {
      names.insert(variable.name_);
    }
    auto login = broker.login_from_variables_ != nullptr ?
      broker.login_from_variables_(demo) :
      algotradelib::network::login_from_variables(variables);
    if (login) {
      taken.logins_[broker.name_ + (demo ? "/demo" : "/real")] = std::move(*login);
    }
  }
  for (const auto& name : names) {
    if (std::getenv(name.c_str()) != nullptr) {
      taken.names_.insert(name);
    }
  }
  for (char** at = environment_entries(); at != nullptr && *at != nullptr; ++at) {
    char* equals = std::strchr(*at, '=');
    if (equals == nullptr || names.count(std::string_view(*at, static_cast<std::size_t>(equals - *at))) == 0) {
      continue;
    }
    // `NAME=` is kept, so unsetenv finds the entry.
    for (volatile char* byte = equals + 1; *byte != '\0'; ++byte) {
      *byte = '\0';
    }
  }
  for (const auto& name : names) {
    for (int i = 0; i < 64 && std::getenv(name.c_str()) != nullptr; ++i) {
      unset_variable(name.c_str());
    }
    if (std::getenv(name.c_str()) != nullptr) {
      throw std::runtime_error("the login variable " + name + " could not be removed from the environment");
    }
  }
}

/** @brief Takes the built-in brokers' logins (`take_logins`); called once, before any thread or child. */
inline EnvLogins take_env_logins() {
  EnvLogins taken;
  for (const auto& broker : brokers()) {
    take_logins(broker, taken);
  }
  return taken;
}

/** @brief A store with the variables' logins behind it: they answer only where it has no such login, or is none. */
class LoginStore : public CredentialStore {
public:
  /**
   * @param store The store asked first.
   * @param variables The variables' logins.
   */
  LoginStore(std::unique_ptr<CredentialStore> store, const EnvLogins& variables)
  : store_(std::move(store)), variables_(variables.logins_) {}

  std::string kind() const override {
    return store_->kind();
  }

  StoreList list() override {
    auto out = store_->list();
    if (out.status_ == StoreStatus::OK || out.status_ == StoreStatus::NONE) {
      for (const auto& login : variables_) {
        if (std::find(out.names_.begin(), out.names_.end(), login.first) == out.names_.end()) {
          out.from_variables_.push_back(login.first);
        }
      }
    }
    return out;
  }

  StoreAnswer get(const std::string& name) override {
    auto answer = store_->get(name);
    const auto found = variables_.find(name);
    const bool absent = answer.status_ == StoreStatus::NOT_FOUND || answer.status_ == StoreStatus::NONE;
    if (absent && found != variables_.end()) {
      return {StoreStatus::OK, found->second, {}, true};
    }
    return answer;
  }

  StoreAnswer put(const std::string& name, const std::string& value) override {
    return store_->put(name, value);
  }

  StoreAnswer remove(const std::string& name) override {
    return store_->remove(name);
  }

private:
  std::unique_ptr<CredentialStore> store_;
  std::map<std::string, std::string> variables_;
};

} // namespace auth
} // namespace cmdatl
