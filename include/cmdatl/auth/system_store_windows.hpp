#pragma once

#include "../system/process.hpp"
#include "./store.hpp"

#include <windows.h>

#include <wincred.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>

namespace cmdatl {
namespace auth {

/**
 * @brief Whether the session can show a dialog: Credential Manager has none for these logins.
 * @return False.
 */
inline bool session_has_graphics() {
  return false;
}

/**
 * @brief Logins in Windows' Credential Manager: one generic credential per login, named `cmdatl/` and the login's name,
 *   kept on this machine. `NONE` in a session without a credential set.
 */
class SystemStore : public CredentialStore {
public:
  /** @brief A store that shows no dialogs. */
  explicit SystemStore(bool) {}

  std::string kind() const override {
    return "credential manager";
  }

  StoreList list() override {
    StoreList result;
    DWORD count = 0;
    CREDENTIALW** entries = nullptr;
    if (!::CredEnumerateW(L"cmdatl/*", 0, &count, &entries)) {
      const auto answer = failure();
      result.status_ = answer.status_ == StoreStatus::NOT_FOUND ? StoreStatus::OK : answer.status_;
      result.detail_ = answer.detail_;
      return result;
    }
    const std::unique_ptr<void, decltype(&::CredFree)> owned(entries, &::CredFree);
    result.status_ = StoreStatus::OK;
    for (DWORD i = 0; i < count; ++i) {
      const std::wstring target(entries[i]->TargetName);
      std::string name;
      for (std::size_t at = target.find(L'/') + 1; at < target.size(); ++at) {
        // A login's name is ASCII.
        name += static_cast<char>(target[at]);
      }
      result.names_.push_back(std::move(name));
    }
    std::sort(result.names_.begin(), result.names_.end());
    return result;
  }

  StoreAnswer get(const std::string& name) override {
    CREDENTIALW* entry = nullptr;
    if (!::CredReadW(target_of(name).c_str(), CRED_TYPE_GENERIC, 0, &entry)) {
      return failure();
    }
    const std::unique_ptr<void, decltype(&::CredFree)> owned(entry, &::CredFree);
    return {
      StoreStatus::OK, std::string(reinterpret_cast<const char*>(entry->CredentialBlob), entry->CredentialBlobSize), {}
    };
  }

  StoreAnswer put(const std::string& name, const std::string& value) override {
    if (value.size() > LOGIN_LIMIT) {
      return {
        StoreStatus::UNAVAILABLE, {},
        "it keeps at most " + std::to_string(LOGIN_LIMIT) + " bytes, and this login has " + std::to_string(value.size())
      };
    }
    auto target = target_of(name);
    auto bytes = value;
    CREDENTIALW entry{};
    entry.Type = CRED_TYPE_GENERIC;
    entry.TargetName = target.data();
    entry.UserName = target.data();
    entry.CredentialBlobSize = static_cast<DWORD>(bytes.size());
    entry.CredentialBlob = reinterpret_cast<BYTE*>(bytes.data());
    entry.Persist = CRED_PERSIST_LOCAL_MACHINE;
    return ::CredWriteW(&entry, 0) ? StoreAnswer{StoreStatus::OK, {}, {}} : failure();
  }

  StoreAnswer remove(const std::string& name) override {
    return ::CredDeleteW(target_of(name).c_str(), CRED_TYPE_GENERIC, 0) ?
      StoreAnswer{StoreStatus::OK, {}, {}} :
      failure();
  }

private:
  // Windows' limit; some headers' CRED_MAX_CREDENTIAL_BLOB_SIZE holds an older one.
  static constexpr std::size_t LOGIN_LIMIT = 2560;

  static std::wstring target_of(const std::string& name) {
    return L"cmdatl/" + std::wstring(name.begin(), name.end());
  }

  // The answer of a call that just failed.
  static StoreAnswer failure() {
    const DWORD error = ::GetLastError();
    switch (error) {
      case ERROR_NOT_FOUND:
        return {StoreStatus::NOT_FOUND, {}, {}};
      case ERROR_NO_SUCH_LOGON_SESSION:
        return {StoreStatus::NONE, {}, {}};
      default:
        return {StoreStatus::UNAVAILABLE, {}, "Windows error " + std::to_string(error)};
    }
  }
};

} // namespace auth
} // namespace cmdatl
