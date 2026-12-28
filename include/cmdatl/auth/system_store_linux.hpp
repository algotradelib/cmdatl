#pragma once

#include "../system/process.hpp"
#include "./store.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>

namespace cmdatl {
namespace auth {
namespace secret_detail {

/** @brief GLib's `GError`. */
struct Error {
  std::uint32_t domain_;
  int code_;
  char* message_;
};

/** @brief GLib's `GList`. */
struct List {
  void* data_;
  List* next_;
  List* previous_;
};

/** @brief libsecret's `SecretSchema`. */
struct Schema {
  /** @brief One attribute, a string. */
  struct Attribute {
    const char* name_{nullptr};
    int type_{0};
  };
  const char* name_;
  int flags_;
  Attribute attributes_[32];
  int reserved_{0};
  void* reserved_pointers_[7]{};
};

/** @brief The attributes of cmdatl's items: its service, and the login's name. */
inline const Schema SCHEMA{"org.algotradelib.cmdatl", 0, {{"service"}, {"account"}}};

/** @brief The system's libsecret, left open: GLib cannot be unloaded. @return It, or null. */
inline void* library() {
  static void* const opened = ::dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
  return opened;
}

/**
 * @brief A function of libsecret or of the GLib it brings, null without the library.
 * @tparam F The function's type.
 */
template <typename F>
class Call {
public:
  /** @brief Finds the function. @param name Its name. */
  explicit Call(const char* name)
  : call_(library() != nullptr ? reinterpret_cast<F*>(::dlsym(library(), name)) : nullptr) {}
  /** @brief The function. @return It, or null. */
  operator F*() const noexcept {
    return call_;
  }

private:
  F* call_;
};

/** @brief The functions cmdatl calls. */
struct Calls {
  Call<void*(int, void*, Error**)> bus_{"g_bus_get_sync"};
  Call<std::uint32_t()> bus_errors_{"g_dbus_error_quark"};
  Call<void(void*)> unref_{"g_object_unref"};
  Call<void(Error*)> free_error_{"g_error_free"};
  Call<void(List*, void (*)(void*))> free_list_{"g_list_free_full"};
  Call<void*(void*, const void*)> look_up_{"g_hash_table_lookup"};
  Call<void(void*)> unref_table_{"g_hash_table_unref"};
  /** @brief From here the service's own calls: the password calls can use a file instead, as in a Snap's terminal. */
  Call<void*(const Schema*, ...)> attributes_{"secret_attributes_build"};
  Call<int(void*, const Schema*, void*, const char*, const char*, void*, void*, Error**)> store_{
    "secret_service_store_sync"
  };
  Call<List*(void*, const Schema*, void*, int, void*, Error**)> search_{"secret_service_search_sync"};
  Call<int(void*, const Schema*, void*, void*, Error**)> clear_{"secret_service_clear_sync"};
  Call<void*(int, void*, Error**)> service_{"secret_service_get_sync"};
  Call<List*(void*)> collections_{"secret_service_get_collections"};
  Call<int(void*)> collection_locked_{"secret_collection_get_locked"};
  Call<void*(void*, const char*, int, void*, Error**)> collection_named_{"secret_collection_for_alias_sync"};
  Call<int(void*)> item_locked_{"secret_item_get_locked"};
  Call<void*(void*)> item_attributes_{"secret_item_get_attributes"};
  Call<int(void*, void*, Error**)> load_secret_{"secret_item_load_secret_sync"};
  Call<void*(void*)> item_secret_{"secret_item_get_secret"};
  Call<void*(const char*, std::ptrdiff_t, const char*)> new_secret_{"secret_value_new"};
  Call<const char*(void*, std::size_t*)> secret_bytes_{"secret_value_get"};
  Call<void(void*)> unref_secret_{"secret_value_unref"};
};

/** @brief The functions. @return Them; none may be called where `library()` is null. */
inline const Calls& calls() {
  static const Calls found;
  return found;
}

/** @brief A reference, released when its owner goes. */
template <typename T = void>
using Owned = std::unique_ptr<T, void (*)(T*)>;

/** @brief Releases a list and the objects in it. @param list The list. */
inline void release_list(List* list) {
  calls().free_list_(list, calls().unref_);
}

/**
 * @brief The answer of a call that failed; the service's own message is never repeated.
 * @param raised The error, released here; null where a dialog was closed without an answer.
 * @return The answer.
 */
inline StoreAnswer failure(Error* raised) {
  constexpr int SERVICE_UNKNOWN = 2;
  if (raised == nullptr) {
    return {StoreStatus::LOCKED, {}, "it was not unlocked"};
  }
  const Owned<Error> error(raised, calls().free_error_);
  if (error->domain_ == calls().bus_errors_() && error->code_ == SERVICE_UNKNOWN) {
    return {StoreStatus::NONE, {}, {}};
  }
  return {StoreStatus::UNAVAILABLE, {}, "Secret Service error " + std::to_string(error->code_)};
}

} // namespace secret_detail

/**
 * @brief Whether the session can show a dialog: an X11 or Wayland display is named.
 * @return Whether it can.
 */
inline bool session_has_graphics() {
  const auto named = [](const char* variable) {
    const char* value = std::getenv(variable);
    return value != nullptr && *value != '\0';
  };
  return named("DISPLAY") || named("WAYLAND_DISPLAY");
}

/**
 * @brief Logins in the Secret Service (GNOME Keyring, KWallet), through the system's libsecret: one item per login in
 *   the default keyring. `NONE` without the library, a session bus or a service on it.
 */
class SystemStore : public CredentialStore {
public:
  /**
   * @brief A store that shows the keyring's dialogs only when `interaction` says someone can answer them.
   * @param interaction Whether someone can answer a dialog.
   */
  explicit SystemStore(bool interaction) : interaction_(interaction) {}

  std::string kind() const override {
    return "keyring";
  }

  StoreList list() override {
    using namespace secret_detail;
    const StopSignalsBlocked blocked;
    StoreList result;
    const auto found = search(nullptr);
    if (found.answer_.status_ != StoreStatus::OK && found.answer_.status_ != StoreStatus::NOT_FOUND) {
      result.status_ = found.answer_.status_;
      result.detail_ = found.answer_.detail_;
      return result;
    }
    result.status_ = StoreStatus::OK;
    for (const auto* at = found.items_.get(); at != nullptr; at = at->next_) {
      const Owned<> attributes(calls().item_attributes_(at->data_), calls().unref_table_);
      if (const void* name = calls().look_up_(attributes.get(), "account")) {
        result.names_.emplace_back(static_cast<const char*>(name));
      }
    }
    std::sort(result.names_.begin(), result.names_.end());
    result.names_.erase(std::unique(result.names_.begin(), result.names_.end()), result.names_.end());
    return result;
  }

  StoreAnswer get(const std::string& name) override {
    using namespace secret_detail;
    const StopSignalsBlocked blocked;
    auto found = search(&name);
    if (found.answer_.status_ != StoreStatus::OK) {
      return found.answer_;
    }
    Error* error = nullptr;
    if (!calls().load_secret_(found.items_->data_, nullptr, &error)) {
      return failure(error);
    }
    const Owned<> secret(calls().item_secret_(found.items_->data_), calls().unref_secret_);
    std::size_t size = 0;
    const char* bytes = calls().secret_bytes_(secret.get(), &size);
    found.answer_.value_.assign(bytes, size);
    return found.answer_;
  }

  StoreAnswer put(const std::string& name, const std::string& value) override {
    using namespace secret_detail;
    const StopSignalsBlocked blocked;
    const auto before = search(&name).answer_;
    if (before.status_ != StoreStatus::OK && before.status_ != StoreStatus::NOT_FOUND) {
      return before;
    }
    if (auto refused = refusal(true)) {
      return *refused;
    }
    Error* error = nullptr;
    const auto attributes = attributes_of(&name);
    const Owned<> secret(calls().new_secret_(value.c_str(), -1, "text/plain"), calls().unref_secret_);
    const bool stored = calls().store_(
      nullptr, &SCHEMA, attributes.get(), "default", ("cmdatl " + name).c_str(), secret.get(), nullptr, &error
    );
    if (!stored) {
      return failure(error);
    }
    return search(&name).answer_;
  }

  StoreAnswer remove(const std::string& name) override {
    using namespace secret_detail;
    const StopSignalsBlocked blocked;
    const auto before = search(&name).answer_;
    if (before.status_ != StoreStatus::OK) {
      return before;
    }
    if (auto refused = refusal(false)) {
      return *refused;
    }
    Error* error = nullptr;
    if (!calls().clear_(nullptr, &SCHEMA, attributes_of(&name).get(), nullptr, &error)) {
      return failure(error);
    }
    auto after = search(&name).answer_;
    if (after.status_ == StoreStatus::OK) {
      return {StoreStatus::UNAVAILABLE, {}, "it still holds the login"};
    }
    if (after.status_ == StoreStatus::NOT_FOUND) {
      after.status_ = StoreStatus::OK;
    }
    return after;
  }

private:
  static constexpr const char* SERVICE = "cmdatl";
  static constexpr const char* END = nullptr;
  bool interaction_;

  /** @brief What a search found: `OK` with its items, or why there are none. */
  struct Found {
    StoreAnswer answer_;
    secret_detail::Owned<secret_detail::List> items_{nullptr, &secret_detail::release_list};
  };

  /** @brief The attributes of every login's item, or of one login's when `name` is given. */
  static secret_detail::Owned<> attributes_of(const std::string* name) {
    using namespace secret_detail;
    return Owned<>(
      name != nullptr ?
        calls().attributes_(&SCHEMA, "service", SERVICE, "account", name->c_str(), END) :
        calls().attributes_(&SCHEMA, "service", SERVICE, END),
      calls().unref_table_
    );
  }

  /** @brief Finds every login's item, or one login's when `name` is given; reads no secret. */
  Found search(const std::string* name) const {
    using namespace secret_detail;
    constexpr int SESSION_BUS = 2;
    constexpr int ALL = 1 << 1;
    constexpr int UNLOCK = 1 << 2;
    Found found;
    const Owned<> bus(library() != nullptr ? calls().bus_(SESSION_BUS, nullptr, nullptr) : nullptr, calls().unref_);
    if (bus == nullptr) {
      found.answer_ = {StoreStatus::NONE, {}, {}};
      return found;
    }
    const int flags = interaction_ ? ALL | UNLOCK : ALL;
    Error* error = nullptr;
    found.items_.reset(calls().search_(nullptr, &SCHEMA, attributes_of(name).get(), flags, nullptr, &error));
    if (error != nullptr) {
      found.answer_ = failure(error);
      return found;
    }
    if (found.items_ == nullptr) {
      const auto refused = refusal(false);
      found.answer_ = refused ? *refused : StoreAnswer{StoreStatus::NOT_FOUND, {}, {}};
      return found;
    }
    found.answer_.status_ = StoreStatus::OK;
    for (const auto* at = found.items_.get(); at != nullptr; at = at->next_) {
      if (calls().item_locked_(at->data_)) {
        found.answer_ = {StoreStatus::LOCKED, {}, "a login's keyring is locked"};
        return found;
      }
    }
    if (name != nullptr && found.items_->next_ != nullptr) {
      found.answer_ = {
        StoreStatus::UNAVAILABLE, {}, "it holds " + *name + " twice: remove one with the keyring's program"
      };
    }
    return found;
  }

  /** @brief Without dialogs, why a locked keyring, or no default one when `storing`, stops cmdatl; else nothing. */
  std::optional<StoreAnswer> refusal(bool storing) const {
    using namespace secret_detail;
    constexpr int LOAD_COLLECTIONS = 1 << 2;
    if (interaction_) {
      return std::nullopt;
    }
    Error* error = nullptr;
    const Owned<> service(calls().service_(LOAD_COLLECTIONS, nullptr, &error), calls().unref_);
    if (service == nullptr) {
      return failure(error);
    }
    const Owned<List> collections(calls().collections_(service.get()), &release_list);
    for (const auto* at = collections.get(); at != nullptr; at = at->next_) {
      if (calls().collection_locked_(at->data_)) {
        return StoreAnswer{StoreStatus::LOCKED, {}, "a keyring is locked"};
      }
    }
    if (storing) {
      const Owned<> target(calls().collection_named_(service.get(), "default", 0, nullptr, &error), calls().unref_);
      if (target == nullptr) {
        return error != nullptr ? failure(error) : StoreAnswer{StoreStatus::LOCKED, {}, "there is no default keyring"};
      }
    }
    return std::nullopt;
  }
};

} // namespace auth
} // namespace cmdatl
