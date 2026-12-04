// The account path on a built-in broker, handed to `cmdatl::run` by `main`: the user's word mapped to the library's
// client at compile time (`with_broker`). Code is compiled only for the brokers cmdatl permits as accounts
// (`builtin::Facts::account_`); every other broker, and a listed client without a row of the facts, compiles to a
// refusal, which nothing reaches: the operator's file refuses such a broker first, and `cli.hpp` calls this only for a
// word with `account_`.

#include <algotradelib/builtin_brokers>
#include <cmdatl/brokers/connect.hpp>
#include <cmdatl/cli/builtin.hpp>

#include <chrono>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace cmdatl {

/**
 * @brief An account command on a built-in broker's account, with the system's credential store.
 * @param command The command.
 * @param invocation Its arguments.
 * @param snapshot The operator's file, read and `OK`, naming a built-in broker's account.
 * @param output The output.
 * @return The reply.
 */
Reply builtin_account_command(
  const Command& command, const Invocation& invocation, const ConfigSnapshot& snapshot, Output& output
) {
  const auto* facts = builtin::from_word(snapshot.config_->broker_);
  auto reply = algotradelib::with_broker<algotradelib::builtin_brokers>(
    facts != nullptr ? facts->name_ : std::string_view(), [&](auto tag) -> Reply {
      using Client = typename decltype(tag)::type;
      if constexpr (!brokers::has_facts<Client>) {
        return error_reply(Exit::FAILED, "unsupported.broker", "the broker is not supported in this version");
      } else if constexpr (brokers::facts_of<Client>().account_) {
        return builtin_command<Client>(command, invocation, snapshot, output);
      } else {
        return error_reply(Exit::FAILED, "unsupported.broker", "the broker is not supported in this version");
      }
    }
  );
  return std::move(reply.value());
}

namespace {

/** @brief One read of a built-in's account listing (`brokers::discover_account`) on the given stores. */
std::string discover(
  std::string_view word, const std::string& login, const algotradelib::network::ClientStores& stores
) {
  const auto* facts = builtin::from_word(word);
  auto number = algotradelib::with_broker<algotradelib::builtin_brokers>(
    facts != nullptr ? facts->name_ : std::string_view(), [&](auto tag) -> std::string {
      using Client = typename decltype(tag)::type;
      if constexpr (brokers::has_facts<Client>) {
        if constexpr (algotradelib::BrokerCaps<Client>::has_account_discovery && brokers::facts_of<Client>().account_) {
          return brokers::discover_account<Client>(login, stores);
        }
      }
      throw std::runtime_error("the broker's login carries its account");
    }
  );
  if (!number) {
    throw std::runtime_error("the broker is not built in");
  }
  return std::move(*number);
}

} // namespace

/**
 * @brief Which account a login's keys trade, for `auth login` (no token store); registered by `main` as
 *   `auth::account_discoverer`.
 * @throws std::runtime_error for any other broker, or a failed read (its message shows nothing of the reply).
 */
std::string builtin_discover_account(std::string_view word, const std::string& login) {
  return discover(word, login, algotradelib::network::ClientStores{});
}

/**
 * @brief The same for a login from the environment, on the shared token store, then a 1.5 s pause (cut short by a
 *   signal): the session lists the accounts again at once, and Toss allows one account request a second.
 * @throws std::runtime_error as `builtin_discover_account`.
 */
std::string builtin_discover_env_account(std::string_view word, const std::string& login) {
  auto number = discover(word, login, run_client_stores());
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
  while (!interrupted() && std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return number;
}

} // namespace cmdatl
