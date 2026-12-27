#pragma once

// What a run and a command on a built-in broker's account share: the logins checked against the operator's file, and
// the two sessions with the token store and the calendar cache. Included by the built-in driver and by the command path
// (`cli/builtin.hpp`), so nothing else compiles a broker's client.
//
// Where the traits say a demo account's market data comes from the real login (KIS: a demo host refuses reference data
// and the holiday calendar, `EGW02006`), it is read with the traits' `no_account()`, which cannot trade, as the
// library's `example-live-program` does. A command's clients are paced at one request a second, the rate a KIS demo key
// is refused above (`EGW00201`); a run's take the client's own pace where it has one (Alpaca, Upbit, Binance). Every
// client reads KRX's tape wherever its config chooses one (`krx::use_krx_tape`).
// A broker that lists its accounts (Alpaca, Kiwoom, Toss) has its number learned by `auth login` and stored in the
// login (`brokers::ACCOUNT_NUMBER_KEY`), as KIS's login carries its own; `BuiltinSessions::bind` checks it with the
// broker and binds the account's session to the account the broker lists, before the account is opened. A broker whose
// login names no account (Upbit, `brokers::names_account`) has the name the operator gave `auth login` there instead,
// so two of its logins keep two accounts' state; a login without one is the account named by the broker's word.

#include "../brokers/derive.hpp"
#include "../brokers/stores.hpp"
#include "../core/builtins.hpp"
#include "./account.hpp"
#include "./market.hpp"
#include "./operator.hpp"

#include <algotradelib/broker>
#include <algotradelib/krx>
#include <algotradelib/live>
#include <algotradelib/network>

#include <boost/asio/ssl/context.hpp>
#include <boost/json.hpp>

#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace cmdatl {

/**
 * @brief Whether a login is the operator file's account: its account id, and the environment.
 * @param number The operator file's `[account] number`, or empty when it names none (the login decides).
 * @param demo Whether the operator file's environment is demo.
 * @param account_id The login's account as the broker names it (`display_of`, KIS: `12345678-01`).
 * @param login_demo Whether the login is a demo login.
 * @return What differs, or nothing.
 */
inline std::optional<std::string> account_mismatch(
  const std::string& number, bool demo, const std::string& account_id, bool login_demo
) {
  if (login_demo != demo) {
    return std::string("the login is a ") + (login_demo ? "demo" : "real") +
      " login, and the operator file's account is " + (demo ? "demo" : "real");
  }
  if (!number.empty() && account_id != number) {
    return "the login's account is not the operator file's account.number " + number;
  }
  return std::nullopt;
}

/**
 * @brief Why an account's login was not read, naming the variable of a missing field that only trading needs.
 * @tparam Client The broker's blocking client.
 * @param document The login.
 * @param demo Whether it is the demo login.
 * @return The message; it quotes nothing of the login.
 */
template <typename Client>
std::string unread_login(const std::string& document, bool demo) {
  boost::system::error_code ec;
  const auto parsed = boost::json::parse(document, ec);
  for (const auto& variable : algotradelib::network::login_variables<Client>(demo)) {
    const auto& field = variable.field_;
    if (
      !ec && parsed.is_object() && field.trading_only_ && !field.optional_ && !parsed.as_object().contains(field.name_)
    ) {
      return "the login has no " + std::string(field.name_) +
        ", which an account that trades needs: the operator sets " + variable.name_ + " before cmdatl starts";
    }
  }
  return "the login could not be read: the operator logs in again, or corrects the variables it came from";
}

/**
 * @brief Reads a built-in account's logins and checks them against the operator's file; every config reads KRX's tape
 *   where it chooses one.
 *
 * Where the broker lists its accounts the number is the one `auth login` learned from the broker and stored in the
 * login; the operator file's, when written, must equal it (`BuiltinSessions::bind` checks it with the broker and binds
 * the session to the account the broker lists), and `account` is left as given. A login stored before cmdatl learned
 * the number is refused with what to run.
 * @tparam Client The broker's blocking client.
 * @param config The operator's file.
 * @param documents The account's login, then where the traits say so on demo the real login (read for market data only).
 * @param trading Set to the account's config.
 * @param account Set to the account.
 * @param market Set to the real login's config where that login is read.
 * @param effective Its number set to the login's account, which the operator file's number, when given, matched.
 * @return What is wrong (`auth.account_mismatch`), or nothing; the loaders' messages may quote what they read, so they
 *   are never repeated.
 */
template <typename Client>
std::optional<std::string> read_builtin_logins(
  const OperatorConfig& config, const std::vector<std::string>& documents,
  typename algotradelib::BrokerTraits<Client>::Config& trading,
  typename algotradelib::BrokerTraits<Client>::Account& account,
  std::optional<typename algotradelib::BrokerTraits<Client>::Config>& market, OperatorConfig& effective
) {
  using Traits = algotradelib::BrokerTraits<Client>;
  constexpr bool discovers = algotradelib::BrokerCaps<Client>::has_account_discovery;
  constexpr const auto& facts = brokers::facts_of<Client>();
  const bool demo = config.env_ == "demo";
  try {
    trading = algotradelib::krx::login_config<typename Traits::Config>(documents[0], "the login", true);
    if constexpr (!discovers) {
      account.from_json_text(documents[0], "the login");
    }
  } catch (const std::exception&) {
    return unread_login<Client>(documents[0], demo);
  }
  if constexpr (discovers || brokers::names_account<Client>()) {
    boost::system::error_code ec;
    const auto parsed = boost::json::parse(documents[0], ec);
    const auto* number =
      !ec && parsed.is_object() ? parsed.as_object().if_contains(brokers::ACCOUNT_NUMBER_KEY) : nullptr;
    const bool unnamed = brokers::names_account<Client>() && number == nullptr;
    const std::string account_id = unnamed ?
      std::string(facts.word_) :
      number != nullptr && number->is_string() ?
      std::string(number->get_string()) :
      "";
    const bool valid =
      brokers::names_account<Client>() ? account_name_text(account_id) : account_number_text(account_id);
    if (!valid) {
      const std::string login = "cmdatl auth login --broker " + std::string(facts.word_) + " --env " + config.env_;
      if constexpr (discovers) {
        return "the stored login has no account number (it was stored before cmdatl learned it): run " + login +
          " again";
      } else {
        return "the login's name for the account is not 1 to 64 lowercase letters, digits, _ or -: run " + login +
          " again, with --account-name NAME for an account other than " + std::string(facts.word_);
      }
    }
    if (
      const auto mismatch = account_mismatch(config.number_, demo, account_id, algotradelib::is_demo_login(trading))
    ) {
      return mismatch;
    }
    effective.number_ = account_id;
  } else {
    const std::string account_id = Traits::display_of(account);
    if (account_id.empty()) {
      return unread_login<Client>(documents[0], demo);
    }
    if (
      const auto mismatch = account_mismatch(config.number_, demo, account_id, algotradelib::is_demo_login(trading))
    ) {
      return mismatch;
    }
    effective.number_ = account_id;
  }
  if constexpr (algotradelib::BrokerSetup<Traits>::demo_needs_real_market_data) {
    if (!demo) {
      return std::nullopt;
    }
    typename Traits::Config real;
    try {
      real = algotradelib::krx::login_config<typename Traits::Config>(documents[1], "the real login", false);
    } catch (const std::exception&) {
      return "the real login could not be read: the operator logs in again, or corrects the variables it came from";
    }
    if (algotradelib::is_demo_login(real)) {
      return "the login stored as " + std::string(facts.word_) + "/real is a demo login";
    }
    market = std::move(real);
  }
  return std::nullopt;
}

/**
 * @brief Refuses an operator file that permits a phase outside the window's open on a broker that publishes no
 *   calendar: its day is proven only from the open (`TradedToday`), and it takes orders while the exchange is shut.
 * @tparam Client The broker's blocking client.
 * @param config The operator's file.
 * @return The refusal's message, or nothing.
 */
template <typename Client>
std::optional<std::string> calendarless_phases(const OperatorConfig& config) {
  if constexpr (!algotradelib::BrokerCaps<Client>::has_calendar) {
    for (const auto& phase : config.limits_.phases_) {
      if (phase != "open") {
        return std::string(brokers::facts_of<Client>().short_) + " publishes no trading calendar and takes orders " +
          "while the exchange is shut, so limits.phases may list only open on its account, not " + phase;
      }
    }
  } else {
    static_cast<void>(config);
  }
  return std::nullopt;
}

/** @brief What `BuiltinSessions::bind` found. */
struct AccountCheck {
  /** @brief The broker lists the operator file's account (or the broker lists none, and the login carries it). */
  bool confirmed_{true};
  /** @brief The broker refused the number (`auth.account_mismatch`), rather than failing to answer. */
  bool mismatch_{false};
  /** @brief What went wrong, in cmdatl's words: of a broker's error only a short printable code is shown. */
  std::string message_;
};

/**
 * @brief A built-in account's two sessions (the library's `live::BrokerSessions`) on cmdatl's stores, paced by
 *   `run_paced_client` for a run and at one request a second for a command. Constructing them sends nothing; the
 *   sessions exist only after `bind`.
 * @tparam Client The broker's blocking client.
 */
template <typename Client>
class BuiltinSessions {
public:
  /** @brief The library's pair. */
  using Sessions = algotradelib::live::BrokerSessions<Client>;
  /** @brief The broker's session. */
  using Session = typename Sessions::Session;
  /** @brief The session market data is read from. */
  using MarketSession = typename Sessions::MarketSession;
  /** @brief The broker's config. */
  using Config = typename algotradelib::BrokerTraits<Client>::Config;
  /** @brief The broker's account. */
  using Account = typename algotradelib::BrokerTraits<Client>::Account;

  /**
   * @brief Builds the clients.
   * @param trading The account's config.
   * @param account The login's account; unused where the broker lists its accounts.
   * @param market The real login's config on demo, or nothing (the account's session reads the market data).
   * @param config The operator's file: the account's market and symbols.
   * @param run Whether the sessions serve a run.
   */
  BuiltinSessions(Config trading, Account account, std::optional<Config> market, const OperatorConfig& config, bool run)
  : tls_(algotradelib::network::verified_tls()),
    stores_(run_client_stores()),
    sessions_(paced(std::move(trading), run), market ? paced(std::move(*market), run) : nullptr),
    account_(std::move(account)) {
    for (const auto& symbol : config.limits_.symbols_) {
      instruments_.push_back(instrument_of(account_market(config), symbol));
    }
  }

  /** @brief The TLS context the clients borrow. */
  boost::asio::ssl::context& tls() noexcept {
    return *tls_;
  }

  /** @brief The account's paced client. */
  const std::shared_ptr<Client>& client() const noexcept {
    return sessions_.client();
  }

  /**
   * @brief Binds the account's session: where the broker lists its accounts, to the one it lists as the operator file's
   *   number (one listing request, which changes nothing at the broker); else to the login's account, sending nothing.
   * @param number The operator file's account number, as the broker writes it.
   * @return Confirmed, a mismatch, or an unanswered listing; the session is bound only when confirmed.
   */
  AccountCheck bind(const std::string& number) {
    if constexpr (algotradelib::BrokerCaps<Client>::has_account_discovery) {
      return listed_account(number);
    } else {
      static_cast<void>(number);
      sessions_.bind(account_, instruments_);
      return {};
    }
  }

  /**
   * @brief The account's session.
   * @throws std::logic_error before a successful `bind`.
   */
  Session& trading() {
    return sessions_.trading();
  }

  /**
   * @brief The session market data is read from.
   * @throws std::logic_error before a successful `bind`.
   */
  MarketSession& market() {
    return sessions_.market();
  }

private:
  /**
   * @brief Binds the account's session to the account the broker lists as `number`, in the broker's own spelling.
   * @param number The operator file's account number.
   * @return What `bind` returns.
   */
  AccountCheck listed_account(const std::string& number) {
    namespace atl = algotradelib;
    AccountCheck check;
    auto resolved = atl::resolve_account(*client(), std::nullopt, number);
    // The library matches without separators; the number names the account's directory and journal, so only the
    // broker's own spelling is one account.
    if (resolved && resolved.value().display_number_ == number) {
      sessions_.bind(std::move(resolved.value().selector_), instruments_);
      return check;
    }
    check.confirmed_ = false;
    if (resolved) {
      check.mismatch_ = true;
      check.message_ = "the account number " + number + " is not written exactly as the broker shows the keys' account";
      return check;
    }
    const auto& error = resolved.error();
    const auto& code = error.broker_code_;
    check.mismatch_ = error.category_ == atl::ErrorCategory::INVALID_ARGUMENT &&
      (code == "account_not_found" || code == "no_accounts" || code == "several_accounts" ||
        code == "account_without_number");
    if (check.mismatch_) {
      check.message_ = "the broker does not list the account " + number + " for these keys";
    } else {
      // The broker's message may quote its reply body: a short printable code at most, as a read's failure shows.
      check.message_ = "the broker did not answer the account list";
      if (
        !code.empty() && code.size() <= 32 &&
        code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.") == std::string::npos
      ) {
        check.message_ += " (code " + code + ")";
      }
    }
    return check;
  }

  /**
   * @brief Builds a client at a run's pace or a command's.
   * @param config The login's config.
   * @param run Whether it serves a run.
   * @return The client.
   */
  std::shared_ptr<Client> paced(Config config, bool run) {
    return run ?
      run_paced_client<Client>(*tls_, std::move(config), stores_) :
      paced_client<Client>(*tls_, std::move(config), stores_);
  }

  // First, so the clients that borrow it are destroyed before it.
  std::unique_ptr<boost::asio::ssl::context> tls_;
  algotradelib::network::ClientStores stores_;
  Sessions sessions_;
  Account account_;
  std::vector<algotradelib::InstrumentId> instruments_;
};

} // namespace cmdatl
