#pragma once

// The rails shared by the order commands and the mock-run driver: the risk limits from the operator's file, the
// account's journal opened as its one writer, and the catalog's hints.

#include "../account/account.hpp"
#include "../core/builtins.hpp"
#include "../core/errors.hpp"

#include <algotradelib/runner>
#include <algotradelib/strategy>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace cmdatl {

/**
 * @brief The `next` the catalog gives a code.
 * @param code The code.
 * @return The text, or empty.
 */
inline std::string catalog_next(const std::string& code) {
  for (const auto& entry : error_catalog()) {
    if (entry.code_ == code) {
      return entry.next_;
    }
  }
  return {};
}

/**
 * @brief The `next` a code takes on a broker's account, whose time no command moves, where the catalog's would move the
 *   mock clock.
 * @param code The code.
 * @return The text, or empty for every other code.
 */
inline std::string broker_next(const std::string& code) {
  if (code == "refused.phase") {
    return "cmdatl env shows limits.phases; the market's time moves by itself: cmdatl status shows the phase now";
  }
  if (code == "refused.awaiting") {
    return "an order is owed or resting: cmdatl order list and cmdatl account show it; then cmdatl order reconcile again";
  }
  return {};
}

namespace orders_detail {

namespace atl = algotradelib;

/**
 * @brief The phase named in the operator's file, as the library's.
 * @param name The name.
 * @return The phase, or nothing.
 */
inline std::optional<atl::strategy::MarketPhase> phase_named(const std::string& name) {
  for (const auto phase : atl::strategy::all_market_phases) {
    if (atl::strategy::market_phase_name(phase) == name) {
      return phase;
    }
  }
  return std::nullopt;
}

} // namespace orders_detail

/** @brief The order commands' arithmetic on a broker that trades whole shares. */
struct WholeQuantity {
  using Number = long long;
  using Sum = double;
  static Number parse(const std::string& text) {
    return std::stoll(text);
  }
  static Number cap(std::int64_t limit) {
    return limit;
  }
  static bool above(Number a, Number b) {
    return a > b;
  }
  static Number change(Number wanted, Number held) {
    return std::llabs(wanted - held);
  }
  static algotradelib::Decimal64 decimal(Number quantity) {
    return algotradelib::Decimal64(quantity, 0);
  }
  static std::string text(Number quantity) {
    return std::to_string(quantity);
  }
};

/** @brief The same in exact decimals, for a broker that takes fractions. */
struct FractionalQuantity {
  using Number = algotradelib::Decimal64;
  using Sum = std::optional<Number>;
  static Number parse(const std::string& text) {
    return algotradelib::decimal_normalized(Number::parse(text));
  }
  static Number cap(std::int64_t limit) {
    return fraction(limit);
  }
  static bool above(const Number& a, const Number& b) {
    return algotradelib::decimal_less(b, a);
  }
  /** @brief The size of the change; the largest number, which no limit allows, for one that does not fit. */
  static Number change(const Number& wanted, const Number& held) {
    const auto size =
      above(wanted, held) ? algotradelib::decimal_subtract(wanted, held) : algotradelib::decimal_subtract(held, wanted);
    return size.value_or(Number(std::numeric_limits<std::int64_t>::max(), 0));
  }
  static Number decimal(const Number& quantity) {
    return quantity;
  }
  static std::string text(const Number& quantity) {
    return quantity.str();
  }
  /** @brief Adds what an open order has left to fill, a sell's below zero; a sum that does not fit is nothing. */
  static void add_open(Sum& sum, const algotradelib::OrderSnapshot& order) {
    const auto left = algotradelib::decimal_subtract(order.quantity_, order.execution_.filled_quantity_);
    if (sum && left) {
      sum = order.side_ == algotradelib::OrderSide::BUY ?
        algotradelib::decimal_add(*sum, *left) :
        algotradelib::decimal_subtract(*sum, *left);
    } else {
      sum = std::nullopt;
    }
  }
};

/** @brief The arithmetic of a broker's quantities. */
template <typename Caps>
using QuantityOf = std::conditional_t<builtin::fractional_quantity<Caps>, FractionalQuantity, WholeQuantity>;

/**
 * @brief The risk limits a call enforces, from the operator's file: the allowed universe, the smallest cap of the
 *   symbols (0 for none), the order value, the placements left today over 24 hours, sellable enforced, the permitted
 *   phases, and the run budget with its fees in the account's currency when the file writes one.
 *
 * Buying power is enforced unless the broker states none and a budget bounds buys instead: without either, the guard
 * refuses every buy.
 * @tparam FRACTIONAL Whether the broker takes fractions, so the file's caps are in parts of a share or coin.
 * @param config The operator's file.
 * @param symbols The symbols whose caps apply: one for an order command, a run's symbols, none for a call that never
 *   places.
 * @param orders_left Placements left today.
 * @param states_buying_power The broker's `BrokerCaps::has_buying_power`.
 * @return The limits.
 */
template <bool FRACTIONAL>
algotradelib::strategy::RiskLimits risk_limits(
  const OperatorConfig& config, const std::vector<std::string>& symbols, std::int64_t orders_left,
  bool states_buying_power
) {
  namespace atl = algotradelib;
  atl::strategy::RiskLimits limits;
  std::vector<atl::InstrumentId> universe;
  const auto market = account_market(config);
  for (const auto& allowed : config.limits_.symbols_) {
    universe.push_back(instrument_of(market, allowed));
  }
  limits.permitted_universe_ = std::move(universe);
  // The library has one cap per runner, so several symbols get the smallest of theirs; a symbol without one caps at 0.
  std::int64_t cap = 0;
  for (std::size_t i = 0; i < symbols.size(); ++i) {
    const auto found = config.limits_.position_.find(symbols[i]);
    const std::int64_t own = found == config.limits_.position_.end() ? 0 : found->second;
    cap = i == 0 ? own : std::min(cap, own);
  }
  if constexpr (FRACTIONAL) {
    limits.max_position_quantity_ = fraction(cap);
  } else {
    limits.max_position_quantity_ = atl::Decimal64(cap, 0);
  }
  limits.max_order_notional_ = atl::Decimal64::parse(config.limits_.order_value_);
  limits.max_orders_per_window_ = static_cast<std::size_t>(std::max<std::int64_t>(orders_left, 0));
  limits.rate_window_ = std::chrono::hours(24);
  limits.enforce_buying_power_ = states_buying_power || config.limits_.budget_.empty();
  limits.enforce_sellable_quantity_ = true;
  const auto run = run_budget_limits(config);
  limits.run_budget_ = run.run_budget_;
  limits.run_fees_ = run.run_fees_;
  std::vector<atl::strategy::MarketPhase> phases;
  for (const auto& name : config.limits_.phases_) {
    if (const auto phase = orders_detail::phase_named(name)) {
      phases.push_back(*phase);
    }
  }
  limits.permitted_phases_ = std::move(phases);
  return limits;
}

/**
 * @brief How `cmdatl run --resume` takes up the account's run: it resumes it, with the operator file's transfers
 *   (each applied once by its id); the order commands resume with none.
 * @param config The operator's file.
 * @return The opening; unread without a budget.
 */
inline algotradelib::runner::RunOpening resumed_run(const OperatorConfig& config) {
  namespace atl = algotradelib;
  atl::runner::RunOpening opening;
  opening.resume_ = true;
  const auto currency = account_market(config).currency_;
  for (const auto& t : config.limits_.transfers_) {
    opening.transfers_.push_back(
      atl::runner::RunTransfer{t.id_, atl::Money{atl::Decimal64::parse(t.amount_), currency}, t.withdrawal_}
    );
  }
  return opening;
}

namespace orders_detail {

/** @brief The journal opened for one command, or the refusal. */
struct OpenedJournal {
  /** @brief The journal. */
  std::unique_ptr<algotradelib::runner::FileJournal> journal_;
  /** @brief The refusal. */
  std::optional<Reply> refusal_;
};

/**
 * @brief Opens the journal as the command's one writer: the lock still the account's, a broker's journal started when
 *   the account had none, the journal still the file the account opened or started (else nothing is constructed, since
 *   constructing it on a vanished path would start a fresh one), then the library's journal.
 * @tparam Desk The desk.
 * @param account The account.
 * @return The journal, or the refusal (exit 4).
 */
template <typename Desk>
OpenedJournal open_journal(BasicAccount<Desk>& account) {
  OpenedJournal opened;
  if (!account.lock().still_at_path()) {
    opened.refusal_ = lock_lost_reply();
    return opened;
  }
  if (account.journal_absent()) {
    if (auto refused = account.start_journal()) {
      opened.refusal_ = std::move(refused);
      return opened;
    }
  }
  if (!account.journal_unchanged()) {
    opened.refusal_ = journal_missing_reply("missing, empty or replaced");
    return opened;
  }
  opened.journal_ =
    std::make_unique<algotradelib::runner::FileJournal>(account.journal_path(), account.config().scope());
  if (!opened.journal_->open()) {
    opened.refusal_ = error_reply(
      Exit::UNKNOWN, "unknown.journal_damaged",
      "the account's journal refused to open: " + opened.journal_->rejection(), catalog_next("unknown.journal_damaged")
    );
    opened.journal_.reset();
  }
  return opened;
}

} // namespace orders_detail

} // namespace cmdatl
