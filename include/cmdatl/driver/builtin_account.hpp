#pragma once

// A built-in broker's part of an account run (`account_main.hpp`): the logins checked against the operator's file and
// the two sessions built (`account/builtin.hpp`, shared with the commands on the account), then `run_account`.
// Orders go where they always did. The driver compiles the one client its `broker.hpp` names.

#include "../account/builtin.hpp"
#include "../brokers/derive.hpp"
#include "../core/builtins.hpp"
#include "./account_main.hpp"
#include "./stream.hpp"

#include <functional>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace cmdatl {
namespace driver {

namespace atl = algotradelib;
namespace json = boost::json;

using cmdatl::account_mismatch;

struct BuiltinBrokerTest;

/**
 * @brief Gives a run the code of its built-in broker's one-token-a-minute refusal, so its start waits it out.
 * @tparam Client The broker's blocking client.
 * @param run The run.
 */
template <typename Client>
void set_token_minute(AccountRun& run) {
  run.token_minute_code_ = atl::BrokerSetup<atl::BrokerTraits<Client>>::token_minute_code;
}

/**
 * @brief A built-in broker's part of an account run (see `account_main.hpp`): the account's login and, where the traits
 *   say so on demo (KIS), the real one for market data.
 *
 * `BuiltinBrokerTest` is defined by the tests alone, to read the configs `identify` built.
 * @tparam Client The broker's blocking client.
 * @tparam AskedTrades Whether the run spec asked for the trade stream (`build.trade_stream`).
 * @tparam AskedDepth Whether the run spec asked for the depth stream (`build.depth_stream`).
 * @tparam Stream The broker's order stream (`MaskedStream`), or `NoOrderStream`.
 * @tparam ASKED Whether the run spec asked for the order stream (`build.order_stream`).
 */
template <typename Client, bool AskedTrades, bool AskedDepth, typename Stream = NoOrderStream, bool ASKED = false>
class BuiltinAccountBroker {
public:
  /** @brief Whether a second login, the real one, is read for market data on demo. */
  static constexpr bool REAL_MARKET_DATA = atl::BrokerSetup<atl::BrokerTraits<Client>>::demo_needs_real_market_data;
  /** @brief The client's capabilities: its served intervals bound the run spec's `bars.interval`. */
  using Caps = atl::BrokerCaps<Client>;
  /** @brief Whether the broker states buying power; without it no run starts unless limits.budget is written. */
  static constexpr bool STATES_BUYING_POWER = atl::BrokerCaps<Client>::has_buying_power;

  /**
   * @brief The broker the driver trades, as the operator file names it.
   * @return The user's word (`kis`).
   */
  std::string name() const {
    return std::string(brokers::facts_of<Client>().word_);
  }

  /**
   * @brief How many logins `cmdatl run` frames: the account's, then where the traits say so the real login for market
   *   data (empty on real).
   * @return 2 for KIS, else 1.
   */
  std::size_t logins() const {
    return REAL_MARKET_DATA ? 2 : 1;
  }

  /**
   * @brief The market of the account the driver trades: the row's.
   * @return `kr` or `us`.
   */
  std::string market() const {
    return std::string(brokers::facts_of<Client>().market_);
  }

  /**
   * @brief Reads the logins, checks them against the operator file, and names the account they drive.
   * @param base The reply's base.
   * @param config The operator file.
   * @param documents The logins.
   * @param effective Its number set to the login's account.
   * @param market_data Where market data comes from and its tape, for the start line.
   * @return The exit after a refusal, or nothing.
   */
  std::optional<int> identify(
    const json::object& base, const OperatorConfig& config, const std::vector<std::string>& documents,
    OperatorConfig& effective, std::string& market_data
  ) {
    if (const auto phases = calendarless_phases<Client>(config)) {
      return run_error(base, Exit::FAILED, "config.invalid", *phases, "the operator writes phases = [\"open\"]");
    }
    const bool demo = config.env_ == "demo";
    if (documents[0].empty() || (REAL_MARKET_DATA && demo && documents[1].empty())) {
      return run_error(
        base, Exit::FAILED, "run.failed", "the driver received no logins on descriptor 3; start the run with cmdatl run"
      );
    }
    if (
      const auto mismatch =
        read_builtin_logins<Client>(config, documents, trading_config_, account_, market_config_, effective)
    ) {
      return run_error(base, Exit::FAILED, "auth.account_mismatch", *mismatch, ACCOUNT_MISMATCH_NEXT);
    }
#if defined(CMDATL_FRACTIONAL)
    if constexpr (builtin::fractional_asked<atl::BrokerTraits<Client>>) {
      trading_config_.fractional_ = true;
    }
#endif
    // The feed the row names: KRX's tape wherever a config chooses one (`krx::use_krx_tape`).
    const auto& facts = brokers::facts_of<Client>();
    const auto feed = facts.feed_.empty() ? std::string() : ", " + std::string(facts.feed_);
    market_data = market_config_ ? std::string(facts.word_) + "-real (read only)" + feed : "own" + feed;
    return std::nullopt;
  }

  /**
   * @brief Builds the sessions and trades: every client at the run's pace (`run_paced_client`), its tokens shared
   *   through `run_client_stores()`; where the broker lists its accounts, the session is bound to the one it lists as the
   *   operator file's number with one listing first, before the account's directory and lock; then the order stream,
   *   when asked.
   * @tparam Program The program.
   * @param run The run.
   * @param effective The operator file, with the login's account.
   * @param strategy The program.
   * @return `run_account`'s exit.
   */
  template <typename Program>
  int start(AccountRun& run, const OperatorConfig& effective, Program&& strategy) {
    set_token_minute<Client>(run);
    BuiltinSessions<Client> sessions(
      std::move(trading_config_), std::move(account_), std::move(market_config_), effective, true
    );
    const auto check = sessions.bind(effective.number_);
    if (!check.confirmed_) {
      return check.mismatch_ ?
        run_error(run.base_, Exit::FAILED, "auth.account_mismatch", check.message_, ACCOUNT_MISMATCH_NEXT) :
        run_error(run.base_, Exit::FAILED, "run.account_unreadable", check.message_);
    }
    const auto make_clock = [](std::function<void()> after_slice) {
      return WallClock(std::move(after_slice));
    };
    if constexpr (ASKED) {
      const bool streams = !std::is_same<Stream, NoOrderStream>::value;
      run.order_stream_ = streams ? "starting" : "none";
      run.order_stream_text_ = streams ? std::string(brokers::facts_of<Client>().stream_exclusive_) : NO_BROKER_STREAM;
    }
    if constexpr (!std::is_same<Stream, NoOrderStream>::value) {
      // Destroyed after the reply and before `sessions`, whose client and TLS context it borrows.
      Stream stream(sessions.tls(), sessions.client(), sessions.trading().account());
      return run_account<AskedTrades, AskedDepth>(
        run, effective, std::forward<Program>(strategy), sessions.trading(), sessions.market(), make_clock, &stream
      );
    } else {
      return run_account<AskedTrades, AskedDepth>(
        run, effective, std::forward<Program>(strategy), sessions.trading(), sessions.market(), make_clock
      );
    }
  }

private:
  friend struct BuiltinBrokerTest;

  typename atl::BrokerTraits<Client>::Config trading_config_;
  typename atl::BrokerTraits<Client>::Account account_{};
  std::optional<typename atl::BrokerTraits<Client>::Config> market_config_;
};

/**
 * @brief Runs a program on a built-in broker's account; see the file comment.
 * @tparam Program The program.
 * @tparam Client The broker's blocking client.
 * @tparam AskedTrades Whether the run spec asked for the trade stream (`build.trade_stream`).
 * @tparam AskedDepth Whether the run spec asked for the depth stream (`build.depth_stream`).
 * @tparam Stream The broker's order stream (`MaskedStream`), or `NoOrderStream`.
 * @tparam ASKED Whether the run spec asked for the order stream (`build.order_stream`).
 * @tparam Symbols A callable from the run's arguments to its symbols.
 * @tparam Make A callable from the run's arguments and instruments to the program.
 * @param argc The count.
 * @param argv `run.id=ID`, then atlc's arguments.
 * @param symbols_of Gives the run's symbols.
 * @param make Builds the program.
 * @return The exit.
 */
template <
  typename Program, typename Client, bool AskedTrades, bool AskedDepth, typename Stream = NoOrderStream,
  bool ASKED = false, typename Symbols, typename Make
>
int builtin_account_main(int argc, char** argv, Symbols symbols_of, Make make) {
  BuiltinAccountBroker<Client, AskedTrades, AskedDepth, Stream, ASKED> broker;
  return account_main<Program>(argc, argv, std::move(symbols_of), std::move(make), broker);
}

} // namespace driver
} // namespace cmdatl
