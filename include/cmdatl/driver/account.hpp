#pragma once

// A run on a broker's account: the driver `cmdatl run` builds for a KIS account and then becomes, in the caller's
// foreground. It trades the program through the same live wiring as a mock run (`live.hpp`), behind the same placement
// boundary (`account/session.hpp`), on the wall clock (`WallClock`).
//
// The account is shared with everything else that trades it, so the run holds the account's lock for its life and uses
// the account's journal, kept across runs.
// What an earlier run left owed on the run's symbols, the library's recovery settles from the broker's lists before
// anything is placed there; owed on another symbol, the run refuses to start.
// It starts only with no order resting on the account but an earlier run's own (`inherited_orders`).
// The account's holdings of its symbols are its position from the start: every sellable share of them is its to sell.
// The daily allowance is what the journal leaves today; with none left, a run that inherits owed orders still starts,
// to settle them, and places nothing.
// A signal or a closed output withdraws the run's own orders (`order_claims`); removing the armed file quiesces.
//
// Generic over its sessions and clock, so the tests drive it with the library's mock client; `main.cpp` builds the
// broker's sessions from the logins `cmdatl run` hands over on descriptor 3 (`builtin_account.hpp`).

#include "../account/account.hpp"
#include "../account/capabilities.hpp"
#include "../account/market.hpp"
#include "../account/operator.hpp"
#include "../account/owned_orders.hpp"
#include "../account/session.hpp"
#include "../core/builtins.hpp"
#include "../core/errors.hpp"
#include "../core/reply.hpp"
#include "../core/time.hpp"
#include "../orders/rails.hpp"
#include "../replay/adapter_text.hpp"
#include "../replay/settings.hpp"
#include "../system/files.hpp"
#include "../system/lock.hpp"
#include "../system/process.hpp"
#include "./clock.hpp"
#include "./events.hpp"
#include "./live.hpp"
#include "./order_ends.hpp"
#include "./stream.hpp"

#include <algotradelib/broker>
#include <algotradelib/live>
#include <algotradelib/network>
#include <algotradelib/runner>
#include <algotradelib/strategy>

#include <boost/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace cmdatl {
namespace driver {

namespace atl = algotradelib;
namespace json = boost::json;

/** @brief What an account run does after an unknown ending: the broker's own lists decide. */
inline constexpr const char* ACCOUNT_UNKNOWN_NEXT =
  "read the account's order list and holdings in the broker's app before trading it again; the account's journal "
  "keeps what this run could not confirm";

/**
 * @brief The next step after a start read failed: the token store's when it refused, else `otherwise`.
 * @param error The read's error.
 * @param otherwise The next step for any other error.
 * @return The text.
 */
inline std::string read_failure_next(const atl::BrokerError& error, std::string otherwise) {
  if (error.broker_code_ != "token_store") {
    return otherwise;
  }
  return "nothing was sent; " + token_store_next(error.message_, "starts the run again");
}

/**
 * @brief What an account holds of each instrument: the net over every row of a holdings read, as the runner sizes a
 *   target against it (`Portfolio::net_quantity_of`).
 * @tparam Tag The broker's tag.
 * @param positions The holdings read's rows.
 * @param ids The instruments.
 * @return Each instrument's symbol mapped to its net quantity as a decimal string, `"0"` when no row names it; nothing
 *   when a sum does not fit a decimal.
 */
template <typename Tag>
std::optional<json::object> net_holdings(
  std::vector<atl::HoldingPosition> positions, const std::vector<atl::InstrumentId>& ids
) {
  atl::strategy::Portfolio<Tag> portfolio;
  portfolio.positions_ = std::move(positions);
  json::object held;
  for (const auto& id : ids) {
    const auto net = portfolio.net_quantity_of(id);
    if (!net) {
      return std::nullopt;
    }
    held[id.symbol_] = net->str();
  }
  return held;
}

/**
 * @brief Whether an order only reduces the position held: a sell of at most a long holding, or a buy of at most a short
 *   one.
 * @param order The order.
 * @param held The net position of its instrument; none when it is not known, which reduces nothing.
 * @return Whether it does.
 */
inline bool reduces_position(const atl::OrderRequest& order, const std::optional<atl::Decimal64>& held) {
  const atl::Decimal64 zero;
  if (!held || !atl::decimal_less(zero, order.quantity_)) {
    return false;
  }
  if (order.side_ == atl::OrderSide::SELL) {
    return atl::decimal_less(zero, *held) && !atl::decimal_less(*held, order.quantity_);
  }
  const auto short_held = atl::decimal_subtract(zero, *held);
  return atl::decimal_less(*held, zero) && short_held && !atl::decimal_less(*short_held, order.quantity_);
}

/**
 * @brief What a reducing order is judged on while the books are not ready, typed and per symbol: the run symbols' net
 *   positions and the account's working quantities as last read, each stamped on the steady clock when its read began;
 *   a failed read, or a symbol whose net or working quantities are not usable, leaves no evidence for it. Kept only by a
 *   run with the books' gate (`mono_` set): an ordinary run records none.
 */
struct ReduceEvidence {
  /** @brief The steady clock every stamp and age is taken on; empty when the run keeps no evidence. */
  std::function<std::chrono::steady_clock::time_point()> mono_;
  /** @brief When the holdings read that gave `held_` began; none after a failed read. */
  std::optional<std::chrono::steady_clock::time_point> held_at_;
  /** @brief The net position of each run symbol that read gave and could represent. */
  std::map<std::string, atl::Decimal64> held_;
  /** @brief When the working-orders read that gave `working_` began; none after a failed or unrepresentable read. */
  std::optional<std::chrono::steady_clock::time_point> orders_at_;
  /** @brief The quantity ordered of the account's working orders, by symbol: buys, then sells. */
  std::map<std::string, std::pair<atl::Decimal64, atl::Decimal64>> working_;
  /**
   * @brief The symbols with a working row in that read of no positive quantity, or whose filled or amendable quantity
   *   contradicts it: no evidence for them.
   */
  std::set<std::string> unusable_;
  /** @brief Set for good when a sent order could not be recorded: nothing reduces for the rest of the run. */
  bool lost_{false};
  /**
   * @brief The run's orders sent (accepted, or an error after the request was written), with when: one sent since either
   *   read began counts as committed (the working orders may not list it, or the holdings may not show its fill; one
   *   counted twice, or refused by the broker, only refuses more).
   */
  std::vector<std::pair<std::chrono::steady_clock::time_point, atl::OrderRequest>> placed_;
  /**
   * @brief The instant from which a placement counts: the working orders' read start, if both reads stand and the
   *   holdings read began no earlier (a fill between the two then counts twice, which refuses more; the other order would
   *   hide it).
   */
  std::optional<std::chrono::steady_clock::time_point> counted_from() const {
    if (!held_at_ || !orders_at_ || *held_at_ < *orders_at_) {
      return std::nullopt;
    }
    return *orders_at_;
  }
  /** @brief Forgets the placements both standing reads already show. */
  void prune() {
    if (const auto from = counted_from()) {
      placed_.erase(
        std::remove_if(
          placed_.begin(), placed_.end(),
          [&](const auto& entry) {
            return entry.first < *from;
          }
        ),
        placed_.end()
      );
    }
  }
};

/**
 * @brief Whether an order only reduces the position, on evidence no older than `max_age` at `now`: the net position
 *   less what is already committed on the order's side (the account's working orders as last read, and the run's
 *   placements since that read began) must still cover it. No evidence, old evidence, a holdings read older than the
 *   working orders' read, or a symbol's unusable working row reduces nothing.
 * @param order The order.
 * @param evidence The evidence.
 * @param now The instant of the check.
 * @param max_age How old each read may be.
 * @return Whether it does.
 */
inline bool reduces_on_evidence(
  const atl::OrderRequest& order, const ReduceEvidence& evidence, std::chrono::steady_clock::time_point now,
  std::chrono::nanoseconds max_age
) {
  const auto fresh = [&](const std::optional<std::chrono::steady_clock::time_point>& at) {
    return at && !(now < *at) && now - *at < max_age;
  };
  const auto& symbol = order.instrument_.symbol_;
  const auto held = evidence.held_.find(symbol);
  if (
    evidence.lost_ || !fresh(evidence.held_at_) || !fresh(evidence.orders_at_) || !evidence.counted_from() ||
    held == evidence.held_.end() || evidence.unusable_.count(symbol) != 0
  ) {
    return false;
  }
  const bool sell = order.side_ == atl::OrderSide::SELL;
  std::optional<atl::Decimal64> committed = atl::Decimal64();
  if (const auto working = evidence.working_.find(symbol); working != evidence.working_.end()) {
    committed = sell ? working->second.second : working->second.first;
  }
  const auto from = *evidence.counted_from();
  for (const auto& [at, placed] : evidence.placed_) {
    if (committed && !(at < from) && placed.instrument_.symbol_ == symbol && placed.side_ == order.side_) {
      committed = atl::decimal_less(atl::Decimal64(), placed.quantity_) ?
        atl::decimal_add(*committed, placed.quantity_) :
        std::nullopt;
    }
  }
  if (!committed) {
    return false;
  }
  // A long less the sells committed; a short (negative) plus the buys committed.
  const auto left = sell ? atl::decimal_subtract(held->second, *committed) : atl::decimal_add(held->second, *committed);
  return left && reduces_position(order, *left);
}

/** @brief The account's holdings at a run's end, as its reply shows them. */
struct EndHoldings {
  /** @brief The shares held of each run symbol, as a decimal string; null for each when the read failed. */
  json::object held_;
  /** @brief Why the read failed: the broker's code, else the error's category as a word; null when it was read. */
  json::value error_;
};

/**
 * @brief Reads the account's holdings of the run's symbols once more, for the reply.
 *
 * Read again after a refusal for the broker's request rate, as the start's reads are: right after a withdraw's
 * cancellation and its confirming reads, KIS can refuse it for its per-second rate. A signal does not cut the waits
 * short, since a signal is what usually ends a run, and KIS's token minute is not waited out at the end.
 * @tparam Session The session.
 * @tparam Clock The clock: `wait_for(duration)`.
 * @tparam Note A callable taking a line, for the operator.
 * @param session The session.
 * @param ids The run's instruments.
 * @param clock The clock waited on.
 * @param note Told before each wait.
 * @return The holdings, or why they are not known.
 */
template <typename Session, typename Clock, typename Note>
EndHoldings holdings_at_end(Session& session, const std::vector<atl::InstrumentId>& ids, Clock& clock, Note&& note) {
  EndHoldings out;
  for (const auto& id : ids) {
    out.held_[id.symbol_] = nullptr;
  }
  StartBudget budget;
  budget.token_waited_ = true;
  const auto read = read_at_start(
    [&session]() {
      return session.holdings();
    },
    clock, note, budget, false
  );
  const auto& held = read.answer_;
  if (!held) {
    const auto code = replay::shown_code(held.error().broker_code_);
    out.error_ = code.empty() ? json::value(replay::category_word(held.error().category_)) : json::value(code);
    return out;
  }
  auto net = net_holdings<typename Session::BrokerTag>(held.value().positions_, ids);
  if (!net) {
    out.error_ = "overflow";
    return out;
  }
  out.held_ = std::move(*net);
  return out;
}

/**
 * @brief The orders an account's journal still owes, as the start event lists them (in the shape of the reply's
 *   `owed_at_end`).
 * @param owed The owed placements.
 * @return One object each: symbol, side, quantity, journal id, the broker's number (empty while none named it) and the
 *   library's state.
 */
inline json::array owed_rows(const std::vector<Owed>& owed) {
  json::array rows;
  for (const auto& o : owed) {
    rows.push_back(
      json::object{
        {"symbol", o.symbol_}, {"side", o.side_}, {"quantity", o.quantity_}, {"journal_id", o.journal_id_},
        {"order_id", o.order_id_}, {"state", o.state_}
      }
    );
  }
  return rows;
}

/**
 * @brief A working order as the heartbeat and the reply's `left_resting` show it.
 * @tparam Tag The broker's tag.
 * @param row The order.
 * @return Its order id, symbol, side, quantity, currency and, when it has one, price.
 */
template <typename Tag>
json::object working_row(const atl::WorkingOrder<Tag>& row) {
  json::object order{
    {"order_id", row.order_.order_id_},
    {"symbol", row.order_.instrument_.symbol_},
    {"side", row.order_.side_ == atl::OrderSide::BUY ? "buy" : "sell"},
    {"quantity", row.order_.quantity_.str()},
    {"currency", row.order_.currency_.str()},
  };
  if (row.order_.price_) {
    order["price"] = row.order_.price_->str();
  }
  return order;
}

/** @brief How often the run writes a heartbeat with what it last read. */
inline constexpr std::chrono::seconds ACCOUNT_HEARTBEAT{60};

/**
 * @brief The oldest a holdings or working-orders read may be when a reducing order passes the books' gate: a heartbeat
 *   and one more of the loop's 10-second reads of the account.
 */
inline constexpr std::chrono::seconds REDUCE_EVIDENCE_WITHIN{ACCOUNT_HEARTBEAT + std::chrono::seconds(10)};

/** @brief How long after its start a run with trades waits for every lane's acknowledgement before it withdraws. */
inline constexpr std::chrono::seconds TRADES_ACKNOWLEDGED_WITHIN{60};

/** @brief What a run on an account is given: fixed by the driver, never by a run's arguments. */
struct AccountRun {
  /** @brief The reply's base: `env` and `run`. */
  json::object base_;
  /** @brief The run's id. */
  std::string id_;
  /** @brief The symbols traded. */
  std::vector<std::string> symbols_;
  /** @brief The instruments traded, in the same order. */
  std::vector<atl::InstrumentId> ids_;
  /** @brief The program's warm-up, in bars. */
  std::size_t warmup_{0};
  /** @brief The bars' interval, from the run spec's `bars.interval` (a day by default). */
  atl::BarInterval interval_{atl::BarInterval::ONE_DAY};
  /** @brief Where market data is read from, for the start line (`own`, or the real login on a KIS demo account). */
  std::string market_data_{"own"};
  /** @brief The account's directory: its lock and journal. */
  std::string account_dir_;
  /**
   * @brief Whether an exception's text is left out of the replies: a broker folder's adapter is not cmdatl's code, and
   *   its text could carry a credential (its errors' text is replaced before the run sees it, `user_account.hpp`).
   */
  bool opaque_errors_{false};
  /** @brief False through a client that cancels only the orders it placed (a spec's `BasicBroker`). */
  bool adopts_orders_{true};
  /** @brief How a budgeted run takes up the account's run: `new`, `wait` or `resume` (`run.opening`). */
  std::string opening_{"new"};
  /** @brief `build.order_stream`: empty when not asked, `starting` or `none`. */
  std::string order_stream_;
  /** @brief The start line's warning (`starting`) or reason (`none`). */
  std::string order_stream_text_;
  /** @brief The run's directory, which `cmdatl run` made (`run_dir`), for the books' record. */
  std::string run_dir_;
  /** @brief Whether a run with books writes them to `books.jsonl` in its directory (`record.depth`). */
  bool record_depth_{false};
  /** @brief The broker's code for a second access token asked within a minute; empty for a broker folder (no wait). */
  std::string_view token_minute_code_;
};

/** @brief What a reply says of an exception whose text is not shown. */
inline constexpr const char* OPAQUE_EXCEPTION =
  "the broker folder's adapter threw an exception; its text is not shown, since it could carry a credential";

/** @brief The last answers the boundary forwarded, for the heartbeat: the loop's own reads, never a call of its own. */
struct LastReads {
  /** @brief The run's symbols held, by symbol, and when that was read. */
  std::optional<std::pair<json::object, std::chrono::system_clock::time_point>> holdings_;
  /** @brief The working orders, and when they were read. */
  std::optional<std::pair<json::array, std::chrono::system_clock::time_point>> orders_;
  /** @brief The buying power in the account's currency, and when it was read. */
  std::optional<std::pair<std::string, std::chrono::system_clock::time_point>> cash_;
  /** @brief The account's currency, the one recorded. */
  atl::Currency currency_{atl::Currency::krw()};
  /** @brief The books' gate's evidence for a reducing order. */
  ReduceEvidence evidence_;
};

/**
 * @brief A session that records what the loop read through it, for the heartbeat, and forwards everything, calling
 *   `on_call` before and after each call.
 * @tparam Inner The session it wraps (the placement boundary, or the market-data session).
 */
template <typename Inner>
class RecordingSession {
public:
  /** @brief The broker's capabilities. */
  using Caps = typename Inner::Caps;
  /** @brief The broker's tag. */
  using BrokerTag = typename Inner::BrokerTag;
  /** @brief The broker's traits. */
  using Traits = typename Inner::Traits;
  /** @brief An order reference. */
  using Ref = typename Inner::Ref;

  /**
   * @brief Wraps a session.
   * @param inner The session; borrowed.
   * @param ids The run's instruments, the holdings recorded.
   * @param now The clock.
   * @param reads Where the answers are recorded; borrowed.
   * @param on_call Called before and after each broker call (the run takes a stop signal there); may be empty.
   */
  RecordingSession(
    Inner& inner, std::vector<atl::InstrumentId> ids, std::function<std::chrono::system_clock::time_point()> now,
    LastReads& reads, std::function<void()> on_call = {}
  )
  : inner_(&inner), ids_(std::move(ids)), now_(std::move(now)), reads_(&reads), on_call_(std::move(on_call)) {}

  /** @brief Forwarded. */
  void close() noexcept {
    inner_->close();
  }
  /** @brief Forwarded. @param order The order. @return The answer. */
  auto place(atl::OrderRequest order) {
    return noted([&]() {
      return inner_->place(std::move(order));
    });
  }
  /** @brief Forwarded. @param ref The order. @param instruction What to cancel. @return The answer. */
  auto cancel(const Ref& ref, const atl::AmendInstruction& instruction) {
    return noted([&]() {
      return inner_->cancel(ref, instruction);
    });
  }
  /** @brief Forwarded. @param query The query. @return The answer. */
  auto bars(atl::BarQuery query) {
    return noted([&]() {
      return inner_->bars(std::move(query));
    });
  }
  /** @brief Forwarded. @param instrument The instrument. @return The answer. */
  auto quote(atl::InstrumentId instrument) {
    return noted([&]() {
      return inner_->quote(std::move(instrument));
    });
  }
  /** @brief Forwarded. @param subject The instrument. @return The answer. */
  auto instrument(atl::InstrumentId subject) {
    return noted([&]() {
      return inner_->instrument(std::move(subject));
    });
  }
  /** @brief Forwarded. @param country The country. @param from The first date. @return The answer. */
  auto calendar(atl::Country country, std::optional<atl::Date> from = std::nullopt) {
    return noted([&]() {
      return inner_->calendar(country, std::move(from));
    });
  }
  /** @brief Forwarded, the run's symbols recorded. @return The answer. */
  auto holdings() {
    auto& evidence = reads_->evidence_;
    const auto began = evidence.mono_ ? evidence.mono_() : std::chrono::steady_clock::time_point();
    auto answer = noted([&]() {
      return inner_->holdings();
    });
    evidence.held_at_.reset();
    evidence.held_.clear();
    if (answer) {
      if (auto held = net_holdings<BrokerTag>(answer.value().positions_, ids_)) {
        reads_->holdings_ = std::make_pair(std::move(*held), now_());
      }
    }
    if (answer && evidence.mono_) {
      atl::strategy::Portfolio<BrokerTag> portfolio;
      portfolio.positions_ = answer.value().positions_;
      for (const auto& id : ids_) {
        if (const auto net = portfolio.net_quantity_of(id)) {
          evidence.held_[id.symbol_] = *net;
        }
      }
      evidence.held_at_ = began;
      evidence.prune();
    }
    return answer;
  }
  /** @brief Forwarded, the account's currency recorded. @param currency The currency. @return The answer. */
  auto buying_power(atl::Currency currency) {
    auto answer = noted([&]() {
      return inner_->buying_power(currency);
    });
    if (answer && currency == reads_->currency_) {
      reads_->cash_ = std::make_pair(answer.value().cash_.amount_.str(), now_());
    }
    return answer;
  }
  /** @brief Forwarded, recorded. @return The answer. */
  auto working_orders() {
    auto& evidence = reads_->evidence_;
    const auto began = evidence.mono_ ? evidence.mono_() : std::chrono::steady_clock::time_point();
    auto answer = noted([&]() {
      return inner_->working_orders();
    });
    evidence.orders_at_.reset();
    evidence.working_.clear();
    evidence.unusable_.clear();
    if (answer && evidence.mono_) {
      bool whole = true;
      for (const auto& row : answer.value().orders_) {
        const auto& symbol = row.order_.instrument_.symbol_;
        // A row of no positive quantity, a fill outside [0, ordered], or an amendable quantity below 0 or above what is
        // left is no commitment to sum: no evidence for its symbol. A valid row commits its full ordered quantity.
        const atl::Decimal64 zero;
        const auto& ordered = row.order_.quantity_;
        const auto& filled = row.order_.execution_.filled_quantity_;
        const auto left = atl::decimal_subtract(ordered, filled);
        const bool contradictory = atl::decimal_less(filled, zero) || atl::decimal_less(ordered, filled) || !left ||
          (row.amendable_quantity_ &&
            (atl::decimal_less(*row.amendable_quantity_, zero) || atl::decimal_less(*left, *row.amendable_quantity_)));
        if (!atl::decimal_less(zero, ordered) || contradictory) {
          evidence.unusable_.insert(symbol);
          continue;
        }
        auto& sides = evidence.working_[symbol];
        auto& side = row.order_.side_ == atl::OrderSide::SELL ? sides.second : sides.first;
        const auto sum = atl::decimal_add(side, row.order_.quantity_);
        whole = whole && sum.has_value();
        side = sum.value_or(side);
      }
      if (whole) {
        evidence.orders_at_ = began;
        evidence.prune();
      } else {
        evidence.working_.clear();
      }
    }
    if (answer) {
      json::array rows;
      for (const auto& row : answer.value().orders_) {
        rows.push_back(working_row(row));
      }
      reads_->orders_ = std::make_pair(std::move(rows), now_());
    }
    return answer;
  }
  /** @brief Forwarded. @param query The query. @return The answer. */
  auto order_history(const atl::OrderHistoryQuery& query) {
    return noted([&]() {
      return inner_->order_history(query);
    });
  }
  /** @brief Forwarded. @param instrument The instrument. @return The answer. */
  auto sellable_quantity(atl::InstrumentId instrument) {
    return noted([&]() {
      return inner_->sellable_quantity(std::move(instrument));
    });
  }
  /** @brief Forwarded. @param instrument The instrument. @return The answer. */
  auto price_limits(atl::InstrumentId instrument) {
    return noted([&]() {
      return inner_->price_limits(std::move(instrument));
    });
  }

private:
  template <typename Call>
  auto noted(Call&& call) {
    if (on_call_) {
      on_call_();
    }
    auto answer = call();
    if (on_call_) {
      on_call_();
    }
    return answer;
  }

  Inner* inner_;
  std::vector<atl::InstrumentId> ids_;
  std::function<std::chrono::system_clock::time_point()> now_;
  LastReads* reads_;
  std::function<void()> on_call_;
};

/**
 * @brief The heartbeat: what the loop last read, each with its time, and the phase; no broker call of its own beyond the
 *   calendar the boundary reads (cached by the client).
 * @param at Now.
 * @param reads The last reads.
 * @param phase The phase now.
 * @return The event.
 */
inline json::object account_heartbeat(
  std::chrono::system_clock::time_point at, const LastReads& reads, atl::strategy::MarketPhase phase
) {
  json::object event{{"event", "heartbeat"}, {"at", at_text(at)}, {"phase", atl::strategy::market_phase_name(phase)}};
  const auto stamped = [](const auto& read, const char* key, json::object& out) {
    if (read) {
      out[key] = json::object{{"value", read->first}, {"read_at", at_text(read->second)}};
    } else {
      out[key] = nullptr;
    }
  };
  stamped(reads.holdings_, "holdings", event);
  stamped(reads.cash_, "cash", event);
  stamped(reads.orders_, "orders", event);
  return event;
}

/**
 * @brief Runs a program on a broker's account; see the file comment. Writes the events and the reply, and returns the
 *   exit.
 *
 * **This places orders** on the account, through the placement boundary.
 * @tparam Program The program.
 * @tparam Inner The trading session.
 * @tparam Market The market-data session (the trading session itself, or one that cannot trade).
 * @tparam MakeClock A callable taking the per-slice callback and returning the clock (`WallClock`).
 * @tparam Stream The broker's order stream (`MaskedStream`), or `NoOrderStream`.
 * @param run The run's fixed inputs.
 * @param config The operator's file.
 * @param strategy The program, built.
 * @param inner The trading session.
 * @param market The market-data session.
 * @param make_clock Builds the clock.
 * @param stream The order stream, stopped by the caller after the reply; null without one.
 * @return The exit.
 */
template <typename Program, typename Inner, typename Market, typename MakeClock, typename Stream = NoOrderStream>
int run_account(
  const AccountRun& run, const OperatorConfig& config, Program strategy, Inner& inner, Market& market,
  MakeClock make_clock, Stream* stream = nullptr
) {
  const auto& base = run.base_;
  // One clock for everything: the journal's lines, today's allowance, the boundary and the heartbeat.
  std::function<void()> on_slice;
  auto clock = make_clock([&on_slice]() {
    if (on_slice) {
      on_slice();
    }
  });
  const auto now = [&clock] {
    return clock.now();
  };
  // The account's lock, held for the run's life: the agent commands and another run answer busy. A command's hold is
  // waited out for at most 10 s, as a command waits; another run's is busy at once.
  std::error_code ec;
  if (make_private_folders(run.account_dir_) != 0 || !std::filesystem::is_directory(run.account_dir_, ec)) {
    return run_error(
      base, Exit::FAILED, "state.unavailable", "the account's directory cannot be made: " + run.account_dir_
    );
  }
  OwnerLock lock(run.account_dir_);
  const auto taken = lock.acquire(
    LOCK_WAIT,
    [] {
      return interrupted();
    },
    [](const std::string& holder) {
      (void)write_line("waiting for the account: " + holder + " holds it\n", STDERR_FILENO);
    }
  );
  if (taken == OwnerLock::Outcome::BUSY) {
    return run_error(
      base, Exit::FAILED, "busy.locked", "another command or run holds the account", "run it again when it is free"
    );
  }
  if (taken == OwnerLock::Outcome::INTERRUPTED) {
    return run_error(base, Exit::INTERRUPTED, "interrupted", "a signal arrived while waiting for the account");
  }
  if (taken != OwnerLock::Outcome::HELD) {
    return run_error(base, Exit::FAILED, "file.unwritable", "the account's lock could not be taken: " + lock.error());
  }
  bool trading = false;
  try {
    if (!write_owner_record(lock, "run " + run.id_ + " pid " + std::to_string(static_cast<long long>(::getpid())))) {
      return relay(base, lock_lost_reply());
    }
    if (!std::filesystem::exists(config.armed_path(), ec)) {
      return run_error(base, Exit::REFUSED, "refused.not_armed", "the operator's armed file does not exist");
    }
    // The account's journal, kept across runs: what an earlier run left owed is this run's to account for first.
    // Read once and kept: the start's checks read it, and append nothing.
    const auto journal_path = run.account_dir_ + "/journal.jsonl";
    const auto scope = config.scope();
    const auto trading_market = account_market(config);
    // One instant dates the journal's day and the history read for the start's ownership check.
    const auto started = now();
    const auto today = market_day(trading_market, started);
    const auto replay = atl::runner::read_journal_file(journal_path);
    JournalView at_start;
    std::int64_t left = config.limits_.daily_orders_;
    if (std::filesystem::exists(journal_path, ec)) {
      at_start = journal_view(inner, replay, scope, trading_market, today);
      const auto allowance = orders_left(config, at_start);
      if (!at_start.owned_ || !allowance) {
        return run_error(
          base, Exit::UNKNOWN, "unknown.journal_damaged",
          at_start.detail_.empty() ? "the account's journal is not intact" : at_start.detail_, ACCOUNT_UNKNOWN_NEXT
        );
      }
      left = *allowance;
    }
    const auto accepted = read_accepted<typename Inner::BrokerTag>(run.account_dir_ + "/accepted.jsonl", scope);
    if (!accepted.ok_) {
      return run_error(
        base, Exit::UNKNOWN, "unknown.journal_damaged", "the account's record of acknowledged orders is not intact",
        ACCOUNT_UNKNOWN_NEXT
      );
    }
    // An order owed on a run symbol is the library's to settle from the broker's lists before anything is placed
    // there; one on another symbol is not this run's to read or withdraw.
    std::set<std::string> elsewhere;
    for (const auto& owed : at_start.owed_) {
      if (std::find(run.symbols_.begin(), run.symbols_.end(), owed.symbol_) == run.symbols_.end()) {
        elsewhere.insert(owed.symbol_);
      }
    }
    if (!elsewhere.empty()) {
      std::string named;
      for (const auto& symbol : elsewhere) {
        named += (named.empty() ? "" : ", ") + symbol;
      }
      return run_error(
        base, Exit::UNKNOWN, "unknown.owed_at_start",
        "the account's journal waits on order(s) an earlier run sent on " + named + ", which this run does not trade",
        "ask the operator, who starts a run on " + named +
          " to settle it from the broker's lists (a run settles what an earlier run left owed on its own symbols), or "
          "reads the account's order list in the broker's app"
      );
    }
    // With today's allowance spent, a run that inherits owed orders still settles them, and places nothing.
    if (left <= 0 && at_start.owed_.empty()) {
      return run_error(
        base, Exit::REFUSED, "refused.daily_order_limit",
        "the operator allows " + std::to_string(config.limits_.daily_orders_) +
          " order(s) a day, and the account's journal shows them placed today"
      );
    }
    left = std::max<std::int64_t>(left, 0);
    // The reads before the start are read again after a rate or token refusal, each wait noted on stderr at once.
    // One token wait per session; on a real account the market-data session is the trading one.
    StartBudget trading_budget;
    StartBudget market_budget;
    const auto* built_in = builtin::from_word(config.broker_);
    for (auto* budget : {&trading_budget, &market_budget}) {
      budget->token_minute_code_ = run.token_minute_code_;
      budget->short_ = built_in != nullptr ? built_in->short_ : std::string_view();
    }
    auto& market_waits =
      static_cast<const void*>(&market) == static_cast<const void*>(&inner) ? trading_budget : market_budget;
    const auto start_note = [](const std::string& line) {
      (void)write_line(line + "\n", STDERR_FILENO);
    };
    // No order resting but an earlier run's own.
    // The holdings of the run's symbols are its position: every sellable share of them is the run's to sell.
    json::object holdings_at_start;
    {
      const auto read_orders = read_at_start(
        [&inner]() {
          return inner.working_orders();
        },
        clock, start_note, trading_budget
      );
      if (read_orders.refused_ == StartRead::INTERRUPTED) {
        return run_error(base, Exit::INTERRUPTED, "interrupted", "a signal arrived before the run started");
      }
      const auto& orders = read_orders.answer_;
      if (!orders) {
        return run_error(
          base, Exit::FAILED, "run.account_unreadable",
          "the account's working orders could not be read: " + orders.error().message_,
          start_read_next(read_orders.refused_, read_failure_next(orders.error(), ""))
        );
      }
      const auto owners = inherited_orders<typename Inner::BrokerTag>(
        replay, at_start.owed_, run.ids_, trading_market, today, orders.value().orders_, accepted.orders_,
        dated_orders(inner, orders.value().orders_, trading_market.window_.local_date(started))
      );
      const auto unowned = run.adopts_orders_ ?
        static_cast<std::size_t>(std::count(owners.begin(), owners.end(), std::string())) :
        owners.size();
      if (unowned > 0) {
        return run_error(
          base, Exit::REFUSED, "refused.orders_resting",
          std::to_string(unowned) +
            " order(s) rest on the account that the account's journal does not show an earlier run placing today on "
            "this run's symbols; a run would count them against its cap and target, and its stop leaves them"
        );
      }
      auto read_held = read_at_start(
        [&inner]() {
          return inner.holdings();
        },
        clock, start_note, trading_budget
      );
      if (read_held.refused_ == StartRead::INTERRUPTED) {
        return run_error(base, Exit::INTERRUPTED, "interrupted", "a signal arrived before the run started");
      }
      auto& held = read_held.answer_;
      if (!held) {
        return run_error(
          base, Exit::FAILED, "run.account_unreadable",
          "the account's holdings could not be read: " + held.error().message_,
          start_read_next(read_held.refused_, read_failure_next(held.error(), ""))
        );
      }
      auto net = net_holdings<typename Inner::BrokerTag>(std::move(held.value().positions_), run.ids_);
      if (!net) {
        return run_error(
          base, Exit::FAILED, "run.account_unreadable", "the account's holdings of a run symbol do not add up"
        );
      }
      holdings_at_start = std::move(*net);
    }
    // The trading calendar, read before anything starts: the loop decides the phase from it, and a first read failing
    // after the start would cost the first decision until its next read, hours later. The client keeps what it read.
    {
      const auto read_calendar = read_at_start(
        [&market, &trading_market]() {
          return market.calendar(trading_market.country_, std::nullopt);
        },
        clock, start_note, market_waits
      );
      if (read_calendar.refused_ == StartRead::INTERRUPTED) {
        return run_error(base, Exit::INTERRUPTED, "interrupted", "a signal arrived before the run started");
      }
      const auto& calendar = read_calendar.answer_;
      if (!calendar) {
        return run_error(
          base, Exit::FAILED, "run.reference_unreadable",
          "the trading calendar could not be read: " + calendar.error().message_,
          start_read_next(
            read_calendar.refused_, read_failure_next(calendar.error(), "nothing was sent; start the run again")
          )
        );
      }
      // A session that proves today from the day's trades (`TradedToday`) does not cover it before the first one.
      const auto local = trading_market.window_.local_date(now());
      if (!atl::live::ProvesTradingDay<Market>::value && !calendar.value().is_trading_day(local)) {
        return run_error(
          base, Exit::FAILED, "run.reference_unreadable", "the trading calendar does not cover today",
          "nothing was sent; start the run again"
        );
      }
    }
    atl::runner::FileJournal journal(journal_path, scope);
    if (!journal.open()) {
      return run_error(
        base, Exit::FAILED, "file.unwritable", "the account's journal could not be opened: " + journal.rejection()
      );
    }
    // How the run's orders ended, from the closing lines the runner appends (`order_ends.hpp`).
    NotifyingJournal ends(journal);
    EventLog events;
    atl::runner::StopSource stop;
    Guard guard;
    guard.armed_ = config.armed_path();
    guard.lock_ = &lock;
    guard.stop_ = &stop;
    guard.events_ = &events;
    guard.end_ = std::chrono::system_clock::time_point::max();
    std::size_t session_refused = 0;
    std::size_t signal_refused = 0;
    std::size_t placed = 0;
    // What the loop last read through the boundary: the heartbeat's figures, and the books' gate's evidence.
    LastReads reads;
    reads.currency_ = trading_market.currency_;
    GuardedSession<Inner, Market> guarded(
      inner, market, placement_policy(config, lock), now,
      [&guard, &session_refused, &signal_refused, &placed, &reads](const PlacementEvent& event) {
        json::object line{
          {"event", event.kind_},
          {"at", at_text(event.at_)},
          {"symbol", event.order_.instrument_.symbol_},
          {"side", event.order_.side_ == atl::OrderSide::BUY ? "buy" : "sell"},
          {"quantity", event.order_.quantity_.str()},
        };
        if (event.order_.price_) {
          line["price"] = event.order_.price_->str();
        }
        if (event.kind_ == "placed") {
          line["order_id"] = event.order_id_;
          ++placed;
        } else {
          // Refused because the run is stopping: the stop's doing, not a refused order.
          ++(event.reason_ == "signal" || event.reason_ == "stopping" ? signal_refused : session_refused);
          line["reason"] = event.reason_;
        }
        // With the books' gate, whatever was sent counts against a reducing order until the reads show it, an outcome
        // not known included; it cannot throw between the send and the order's record line: an order it cannot keep
        // stops reductions for the rest of the run.
        auto& evidence = reads.evidence_;
        if (event.sent_ && evidence.mono_ && !evidence.lost_) {
          try {
            evidence.placed_.emplace_back(evidence.mono_(), event.order_);
          } catch (...) {
            evidence.lost_ = true;
          }
        }
        guard.emit(std::move(line));
      }
    );
    guarded.set_stopping([&stop]() {
      return stop.intent().has_value();
    });
    // Trades: nothing is placed until every lane is acknowledged; a give-up for good withdraws, as a stop does.
    [[maybe_unused]] std::optional<std::chrono::steady_clock::time_point> trades_from;
    // Books, for a program that reads them: while they are not ready now only an order that reduces the position goes;
    // a give-up withdraws every working order of the run, a resting exit included. The
    // counts are copied by value while the source lives (`Wiring::book_sync_`), and the first bar without a top is said
    // once, before any placement after it.
    [[maybe_unused]] constexpr bool gates_trades =
#if defined(CMDATL_TRADE_STREAM)
      atl::is_trade_stream<Stream>;
#else
      false;
#endif
    [[maybe_unused]] constexpr bool gates_books =
#if defined(CMDATL_DEPTH_STREAM)
      atl::is_depth_stream<Stream> && cmdatl::replay::reads_books<Program>::value;
#else
      false;
#endif
    // A reducing order's evidence may be no older, at the gate, than a heartbeat and one more read of the account
    // (`REDUCE_EVIDENCE_WITHIN`), nor than the operator lets a decision's portfolio be.
    [[maybe_unused]] const auto evidence_age = std::chrono::nanoseconds(
      std::min<std::chrono::seconds>(REDUCE_EVIDENCE_WITHIN, std::chrono::seconds(config.limits_.portfolio_age_))
    );
    // Only a run with the books' gate keeps the evidence, on the steady clock.
    if constexpr (gates_books) {
      reads.evidence_.mono_ = [&clock]() {
        return clock.monotonic_now();
      };
    }
    BookCounts book_counts;
    std::function<void()> book_sync;
    bool book_missing_said = false;
    const auto sync_books = [&book_sync]() {
      if (book_sync) {
        book_sync();
      }
    };
    const auto say_book_missing = [&]() {
      if (!gates_books || book_missing_said || !book_counts.first_missing_) {
        return;
      }
      book_missing_said = true;
      guard.emit(
        json::object{
          {"event", "book_missing"},
          {"at", at_text(now())},
          {"symbol", book_counts.first_missing_->first},
          {"bar", at_text(book_counts.first_missing_->second)},
        }
      );
    };
    if constexpr (gates_trades || gates_books) {
      guarded.set_gate([&, stream](const atl::OrderRequest& order) -> std::optional<std::string> {
#if defined(CMDATL_TRADE_STREAM)
        if constexpr (atl::is_trade_stream<Stream>) {
          if (stream->flow().given_up()) {
            guard.latch("trade_stream_gave_up", atl::runner::StopIntent::WITHDRAW, now());
            return std::string("stopping");
          }
          if (!stream->flow().all_acknowledged()) {
            return std::string("trade_stream_not_ready");
          }
        }
#endif
#if defined(CMDATL_DEPTH_STREAM)
        if constexpr (gates_books) {
          // The bar without a top is said before the placement; a failed write has latched the stop.
          sync_books();
          say_book_missing();
          if (stop.intent()) {
            return std::string("stopping");
          }
          using Readiness = typename std::decay_t<decltype(stream->books())>::Readiness;
          switch (stream->books().readiness()) {
            case Readiness::GIVEN_UP:
              guard.latch("depth_stream_gave_up", atl::runner::StopIntent::WITHDRAW, now());
              return std::string("stopping");
            case Readiness::WAITING:
              // No new exposure without books; an order that only reduces the position held still goes, through every
              // other check, so a lost book never traps the shares a run holds. Evidence failed, unrepresentable or
              // older than limits.portfolio_age at this instant reduces nothing.
              if (!reduces_on_evidence(order, reads.evidence_, clock.monotonic_now(), evidence_age)) {
                return std::string("depth_stream_not_ready");
              }
              break;
            case Readiness::READY:
              break;
          }
        }
#endif
        static_cast<void>(stream);
        static_cast<void>(order);
        return std::nullopt;
      });
    }
#if !defined(CMDATL_TRADE_STREAM) && !defined(CMDATL_DEPTH_STREAM)
    // Fail closed: a stream carrying trades never runs without the gate above.
    static_assert(!atl::is_trade_stream<Stream>, "a trade stream needs CMDATL_TRADE_STREAM or CMDATL_DEPTH_STREAM");
#endif
#if !defined(CMDATL_DEPTH_STREAM)
    // Fail closed: a stream carrying books never runs without the gate above.
    static_assert(!atl::is_depth_stream<Stream>, "a depth stream needs CMDATL_DEPTH_STREAM");
#endif
    guarded.set_ownership([&](const std::vector<atl::WorkingOrder<typename Inner::BrokerTag>>& rows) {
      return order_claims<typename Inner::BrokerTag>(inner, journal_path, scope, trading_market, now(), run.ids_, rows);
    });
    // A stop signal is taken at the edge of the broker call it arrived during, not at the loop's next sleep: an
    // iteration's reads can take many seconds at a broker's pace, and the loop takes a stop latched during an iteration
    // straight after it. Before each call too, so no placement leaves after the signal.
    const auto take_signal = [&guard, &now]() {
      if (interrupted()) {
        guard.latch("signal", atl::runner::StopIntent::WITHDRAW, now());
      }
    };
    RecordingSession<GuardedSession<Inner, Market>> session(guarded, run.ids_, now, reads, take_signal);
    // The market-data reads (bars, quotes) go through their own session, which is asked for no account read.
    LastReads market_reads;
    RecordingSession<Market> market_session(market, {}, now, market_reads, take_signal);
    std::optional<std::chrono::steady_clock::time_point> heartbeat;
    // A budgeted run's figures, readable while the runner exists (filled by trade_on_rails after recovery).
    RunView run_view;
    // The stream's inbox, never its text.
    StreamReport stream_report(run.order_stream_);
    // The trades' acknowledgements and give-up, never their text.
    bool trades = false;
#if defined(CMDATL_TRADE_STREAM)
    trades = atl::is_trade_stream<Stream>;
#endif
    StreamReport trade_report(trades ? "starting" : "", "trade_stream", trade_stream_reason);
    // The books' acknowledgements and give-up, and their record.
    bool books = false;
#if defined(CMDATL_DEPTH_STREAM)
    books = atl::is_depth_stream<Stream>;
    BookRecorder recorder(books && run.record_depth_, run.run_dir_, run.symbols_);
#endif
    StreamReport depth_report(books ? "starting" : "", "depth_stream", depth_stream_reason);
    const auto sample_stream = [&]() {
      if constexpr (!std::is_same<Stream, NoOrderStream>::value) {
        stream_report.sample(stream->inbox(), now(), [&guard](json::object line) {
          guard.emit(std::move(line));
        });
      }
#if defined(CMDATL_TRADE_STREAM)
      if constexpr (atl::is_trade_stream<Stream>) {
        auto& flow = stream->flow();
        trade_report.observe(
          flow.given_up(),
          [&flow]() {
            const char* reason = flow.reason();
            return std::string(reason != nullptr ? reason : "");
          },
          flow.all_acknowledged(), now(),
          [&guard](json::object line) {
            guard.emit(std::move(line));
          }
        );
      }
#endif
#if defined(CMDATL_DEPTH_STREAM)
      if constexpr (atl::is_depth_stream<Stream>) {
        auto& slots = stream->books();
        depth_report.observe(
          slots.given_up(),
          [&slots]() {
            const char* reason = slots.reason();
            return std::string(reason != nullptr ? reason : "");
          },
          slots.all_acknowledged(), now(),
          [&guard](json::object line) {
            guard.emit(std::move(line));
          }
        );
      }
#endif
    };
    // The heartbeat's and the end's trade fields: the state, and with a trade stream its minutes so far.
    const auto trade_fields = [&](json::object& line) {
      if (trade_report.state().empty()) {
        return;
      }
      line["trade_stream"] = trade_report.state();
#if defined(CMDATL_TRADE_STREAM)
      if constexpr (atl::is_trade_stream<Stream>) {
        line["flow_minutes"] = flow_minutes(stream->flow());
      }
#endif
    };
    // The heartbeat's and the end's book fields: the state, and for a program that reads books its bars so far.
    const auto depth_fields = [&](json::object& line) {
      if (depth_report.state().empty()) {
        return;
      }
      line["depth_stream"] = depth_report.state();
      if (gates_books) {
        line["book_bars"] = book_counts.fields();
      }
    };
    on_slice = [&]() {
      sample_stream();
      sync_books();
      say_book_missing();
#if defined(CMDATL_DEPTH_STREAM)
      if constexpr (atl::is_depth_stream<Stream>) {
        // A program that reads books withdraws on a give-up; a run that only records goes on.
        if (gates_books && stream->books().given_up()) {
          guard.latch("depth_stream_gave_up", atl::runner::StopIntent::WITHDRAW, now());
        }
        recorder.sample(stream->books(), now(), [&guard](json::object line) {
          guard.emit(std::move(line));
        });
      }
#endif
      const auto wall = clock.monotonic_now();
#if defined(CMDATL_TRADE_STREAM)
      if constexpr (atl::is_trade_stream<Stream>) {
        if (stream->flow().given_up()) {
          guard.latch("trade_stream_gave_up", atl::runner::StopIntent::WITHDRAW, now());
        } else if (
          trades_from && wall - *trades_from >= TRADES_ACKNOWLEDGED_WITHIN && !stream->flow().all_acknowledged()
        ) {
          guard.latch("trade_stream_not_ready", atl::runner::StopIntent::WITHDRAW, now());
        }
      }
#endif
      if (trading && (!heartbeat || wall - *heartbeat >= ACCOUNT_HEARTBEAT)) {
        heartbeat = wall;
        auto beat = account_heartbeat(now(), reads, guarded.phase_now());
        run_fields(run_view, run.symbols_, run.ids_, beat);
        if (!stream_report.state().empty()) {
          beat["order_stream"] = stream_report.state();
        }
        trade_fields(beat);
        depth_fields(beat);
        guard.emit(std::move(beat));
      }
      ends.drain([&guard](json::object event) {
        guard.emit(std::move(event));
      });
      guard.check(now());
    };
    Wiring wiring;
    wiring.run_view_ = &run_view;
    wiring.universe_ = run.ids_;
    wiring.limits_ = risk_limits(config, run.symbols_, left, Inner::Caps::has_buying_power);
    if (wiring.limits_.run_budget_) {
      if (run.opening_ == "resume") {
        wiring.opening_ = resumed_run(config);
      } else {
        atl::runner::RunOpening opening;
        opening.wait_for_open_orders_ = run.opening_ == "wait";
        wiring.opening_ = opening;
      }
    }
    wiring.schedule_.tick_ = std::chrono::seconds(10);
    // A day proven from its trades is read every minute until it is (no request after); a broker's calendar, six-hourly.
    wiring.schedule_.calendar_ = atl::live::ProvesTradingDay<Market>::value ?
      std::chrono::nanoseconds(std::chrono::seconds(60)) :
      std::chrono::nanoseconds(std::chrono::hours(6));
    // Intraday bars every iteration, so a bar is fed within about a cadence of its end; daily bars once a minute.
    wiring.schedule_.bars_ =
      atl::bar_interval_length(run.interval_) ? std::chrono::seconds(10) : std::chrono::seconds(60);
    wiring.schedule_.holdings_ = std::chrono::seconds(10);
    wiring.schedule_.working_orders_ = std::chrono::seconds(10);
    wiring.schedule_.buying_power_ = std::chrono::seconds(10);
    wiring.schedule_.data_ = std::chrono::seconds(60);
    wiring.session_to_boundary_ =
      [&guarded](
        std::function<std::optional<atl::strategy::MarketSession>()> decided,
        std::function<std::optional<atl::strategy::MarketSession>()> now
      ) {
        guarded.set_session(std::move(decided), std::move(now));
      };
    // The newest rows a broker returns include the unfinished bar, which the source withholds: one more than the
    // warm-up, so the first decision has every bar it needs.
    wiring.interval_ = run.interval_;
    wiring.bar_count_ = static_cast<int>(std::max<std::size_t>(run.warmup_, 1) + 1);
    wiring.maximum_portfolio_age_ = std::chrono::seconds(config.limits_.portfolio_age_);
    wiring.window_ = trading_market.window_;
    wiring.default_route_ = brokers::order_route_of<typename Inner::Traits>();
    wiring.country_ = trading_market.country_;
    wiring.currency_ = trading_market.currency_;
    wiring.closing_wait_ = std::chrono::seconds(30);
    wiring.final_rounds_ = 20;
    wiring.final_step_ = std::chrono::seconds(3);
    wiring.start_note_ = start_note;
    wiring.start_budget_ = &market_waits;
    wiring.withheld_ = [&guarded](const std::string& order_id, const std::string& secondary) {
      return guarded.withheld(order_id, secondary);
    };
    wiring.book_sync_ = &book_sync;
    wiring.book_counts_ = &book_counts;
    const auto on_ready = [&]() {
      guard.check(now());
      json::object start{
        {"event", "start"},
        {"v", EVENT_FORMAT},
        {"at", at_text(now())},
        {"env", base.at("env")},
        {"run", run.id_},
        {"account", config.account_name()},
        {"market_data", run.market_data_},
        {"cap", wiring.limits_.max_position_quantity_ ? wiring.limits_.max_position_quantity_->str() : "0"},
        {"holdings_at_start", holdings_at_start},
        {"orders_left_today", left},
        {"owed_at_start", owed_rows(at_start.owed_)},
        {"warmup_bars", run.warmup_},
        {"assumed", account_assumptions<Inner>()},
        {"interval", std::string(atl::bar_interval_name(run.interval_))},
        {"pid", static_cast<std::int64_t>(::getpid())},
      };
      json::array listed;
      for (const auto& symbol : run.symbols_) {
        listed.push_back(json::value(symbol));
      }
      start["symbols"] = listed;
      run_fields(run_view, run.symbols_, run.ids_, start);
      stream_start_fields(run.order_stream_, run.order_stream_text_, start);
      trade_start_fields(trades, start);
      std::string record;
#if defined(CMDATL_DEPTH_STREAM)
      // Opened before the start line: a failed open is said right after it.
      recorder.open(now(), [&guard](json::object line) {
        guard.emit(std::move(line));
      });
      record = recorder.path();
#endif
      depth_start_fields(books, record, start);
      if (!events.write(start)) {
        return false;
      }
      trading = true;
      trades_from = clock.monotonic_now();
      guard.release_held();
      return true;
    };
    std::ostringstream diagnostics;
    Traded traded;
    std::string thrown;
    json::value left_resting = nullptr;
    std::vector<std::string> unsettled;
    const auto none_of_its_own_rests = [&]() {
      left_resting = nullptr;
      const auto orders = inner.working_orders();
      if (!orders) {
        return false;
      }
      const auto& rows = orders.value().orders_;
      const auto claims =
        order_claims<typename Inner::BrokerTag>(inner, journal_path, scope, trading_market, now(), run.ids_, rows);
      if (!claims.verified_) {
        return false;
      }
      json::array others;
      bool clear = true;
      for (std::size_t i = 0; i < rows.size(); ++i) {
        if (claims.rows_[i] == Claim::NOT_OURS) {
          others.push_back(working_row(rows[i]));
        } else {
          clear = false;
        }
      }
      left_resting = std::move(others);
      unsettled = claims.unresolved_;
      return clear && unsettled.empty();
    };
    try {
      traded = trade_on_rails(
        session, market_session, ends, std::move(strategy), wiring, stop, clock, on_ready, none_of_its_own_rests, [] {},
        diagnostics, stream
      );
    } catch (const std::exception& error) {
      thrown = run.opaque_errors_ ? OPAQUE_EXCEPTION : error.what();
    }
    // Settlements written after the last slice, in finalization.
    ends.drain([&guard](json::object event) {
      guard.emit(std::move(event));
    });
    (void)write_line(diagnostics.str(), STDERR_FILENO);
    if (!thrown.empty() && !trading) {
      return run_error(base, Exit::FAILED, "internal.error", thrown);
    }
    switch (traded.outcome_) {
      case Outcome::ON_FILL_UNSUPPORTED:
        if (thrown.empty()) {
          return run_error(
            base, Exit::PROGRAM, "program.live_unsupported", traded.detail_, "a run takes programs without on_fill",
            {{"unsupported", "on_fill"}}
          );
        }
        break;
      case Outcome::RUN_REFUSED:
        if (thrown.empty()) {
          return traded.run_refusal_ == atl::runner::RunRefusal::NO_RUN ?
            run_error(
              base, Exit::REFUSED, "refused.no_run", "no run to resume on this account",
              "start the run without --resume to open a new run"
            ) :
            run_error(
              base, Exit::FAILED, "config.invalid",
              "the account's run cannot take the operator file's settings (" + traded.detail_ + "); nothing was sent",
              "the operator corrects limits.budget or limits.transfer, or opens a new run with cmdatl run"
            );
        }
        break;
      case Outcome::RECOVERY_HALTED:
        if (thrown.empty()) {
          return run_error(base, Exit::UNKNOWN, "unknown.recovery_halted", traded.detail_, ACCOUNT_UNKNOWN_NEXT);
        }
        break;
      case Outcome::REFERENCE_UNREADABLE:
        if (thrown.empty()) {
          return run_error(
            base, Exit::FAILED, "run.reference_unreadable", traded.detail_,
            start_read_next(traded.start_read_, "nothing was sent; start the run again")
          );
        }
        break;
      case Outcome::INTERRUPTED:
        if (thrown.empty()) {
          return run_error(base, Exit::INTERRUPTED, "interrupted", traded.detail_);
        }
        break;
      case Outcome::NOT_STARTED:
        if (thrown.empty()) {
          return run_error(
            base, Exit::FAILED, "file.unwritable", "the run's start line could not be written; nothing was sent"
          );
        }
        break;
      default:
        break;
    }
    json::object body = base;
    Exit exit = Exit::OK;
    std::string code;
    std::string message = traded.detail_;
    if (!thrown.empty()) {
      exit = Exit::UNKNOWN;
      code = "unknown.internal";
      message = thrown;
    } else if (traded.outcome_ != Outcome::CLEAN) {
      exit = Exit::UNKNOWN;
      code = std::string("unknown.") + outcome_name(traded.outcome_);
    }
    body["outcome"] = thrown.empty() ? outcome_name(traded.outcome_) : "stopped_by_error";
    const std::size_t guard_refused = traded.report_ ? traded.report_->orders_guard_refused_ : 0;
    body["refused"] = json::object{
      {"boundary", session_refused},
      {"guard", guard_refused},
      {"pricing", traded.pricing_refused_},
      {"signal", signal_refused},
      {"not_owned", guarded.not_owned()},
    };
    if (
      thrown.empty() && traded.outcome_ == Outcome::CLEAN &&
      session_refused + guard_refused + traded.pricing_refused_ > 0
    ) {
      body["outcome"] = "refused_orders";
    }
    body["placed"] = placed;
    const auto view = journal_view(
      inner, atl::runner::read_journal_file(journal_path), scope, trading_market, market_day(trading_market, now())
    );
    if (exit == Exit::OK && (guard.lock_lost_ || !lock.still_at_path())) {
      exit = Exit::UNKNOWN;
      code = "unknown.lock_lost";
      message = "the account's lock file was replaced during the run";
    }
    if (exit == Exit::OK && (!view.owned_ || !view.intact_)) {
      exit = Exit::UNKNOWN;
      code = "unknown.journal_damaged";
      message = view.detail_.empty() ? "the account's journal is not intact after the run" : view.detail_;
    }
    if (exit == Exit::OK && !view.owed_.empty()) {
      exit = Exit::UNKNOWN;
      code = "unknown.owed_at_end";
      message = "the account's journal still waits on an order after the run";
    }
    if (exit == Exit::OK && guarded.accepted_write_failed()) {
      exit = Exit::UNKNOWN;
      code = "unknown.journal_damaged";
      message = "an acknowledged order could not be added to the account's record of acknowledged orders";
    }
    if (code == "unknown.owed_at_end" && !unsettled.empty()) {
      std::string ids;
      for (const auto& id : unsettled) {
        ids += (ids.empty() ? "" : ", ") + id;
      }
      message += "; placement(s) " + ids +
        " lack verified settlement (a reply with no broker number, an acknowledgement with no record line, or a "
        "placement across a market day), so an order may rest unseen: the operator checks the broker's app and settles "
        "them with cmdatl order release";
    }
    // Another ending first (a withdrawal whose cancellations the boundary refused): the replaced lock is still named.
    if (exit != Exit::OK && code != "unknown.lock_lost" && (guard.lock_lost_ || !lock.still_at_path())) {
      message += std::string(message.empty() ? "" : "; ") + "the account's lock file was replaced during the run";
    }
    body["stopped"] = guard.stopped_.empty() ? json::value(nullptr) : json::value(guard.stopped_);
    body["ended_at"] = at_text(now());
    // The broker's own figures for the run's symbols, read once more.
    auto holdings = holdings_at_end(inner, run.ids_, clock, start_note);
    body["holdings_at_end"] = std::move(holdings.held_);
    body["holdings_at_end_error"] = std::move(holdings.error_);
    json::array owed;
    for (const auto& o : view.owed_) {
      owed.push_back(
        json::object{
          {"symbol", o.symbol_}, {"side", o.side_}, {"quantity", o.quantity_}, {"journal_id", o.journal_id_},
          {"order_id", o.order_id_}, {"state", o.state_}
        }
      );
    }
    body["owed_at_end"] = owed;
    body["left_resting"] = left_resting;
    if (exit != Exit::OK) {
      body["error"] = json::object{{"code", code}, {"message", message}, {"next", ACCOUNT_UNKNOWN_NEXT}};
    }
    body["result"] = exit == Exit::OK ? "ended" : "unknown";
    // A give-up after the last slice is still said, and the first bar without a top.
    sample_stream();
    say_book_missing();
    json::object end{
      {"event", "end"}, {"at", at_text(now())}, {"exit", static_cast<int>(exit)}, {"result", body["result"]},
      {"left_resting", left_resting}
    };
    trade_fields(end);
    depth_fields(end);
    (void)events.write(end);
    return write_run_reply(body, exit);
  } catch (const std::exception& error) {
    const char* text = run.opaque_errors_ ? OPAQUE_EXCEPTION : error.what();
    if (trading) {
      return run_error(base, Exit::UNKNOWN, "unknown.internal", text, ACCOUNT_UNKNOWN_NEXT);
    }
    return run_error(base, Exit::FAILED, "internal.error", text);
  }
}

} // namespace driver
} // namespace cmdatl
