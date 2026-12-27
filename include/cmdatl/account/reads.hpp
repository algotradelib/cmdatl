#pragma once

// The account commands: `status`, `account`, `quote`, `order list`, `clock` and `clock advance`, as reply builders on
// an open account.
// Every read goes through the account's desk (`account.hpp`): its sessions, and what the desk itself answers.
// A holdings, buying-power or order-list read the broker does not answer throws `Unreadable`.
// Money and quantities are strings; every instant is KST with its offset.

#include "../core/table.hpp"
#include "./account.hpp"
#include "./capabilities.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cmdatl {

/**
 * @brief What an owed row says to do, by what the market shows and the library's state.
 * @param symbol The symbol.
 * @param state The library's state: `named`, `unnamed` or `operator`.
 * @param status What the market shows for its order (`pending`, `filled`, `canceled`), or nothing; a broker's account
 *   shows `pending` or nothing, its list holding open orders only.
 * @param simulated Whether the account is the mock's; on a broker's account the state alone cannot tell an order this
 *   account placed and the broker acknowledged from one a recovery sweep named, so the hint says when a cancel works.
 * @return The hint.
 */
inline std::string owed_next(
  const std::string& symbol, const std::string& state, const std::optional<std::string>& status, bool simulated = true
) {
  if (state == "operator") {
    return "report to the operator, who settles it with cmdatl order release " + symbol + " and the approval file";
  }
  if (!simulated && status) {
    return "still working at the broker: cmdatl order cancel " + symbol +
      " withdraws it only when this account placed it and the broker acknowledged it; refused.unjournaled_order hands "
      "it to the operator, who cancels it in the broker's app; then cmdatl order reconcile " +
      symbol;
  }
  if (!simulated && state == "named") {
    return "not in the broker's order list now: it may have filled, been canceled or not be listed yet; cmdatl " +
      std::string("order reconcile ") + symbol + " records it from holdings or the order history; sends nothing";
  }
  if (status && *status == "pending") {
    return "still working: cmdatl order cancel " + symbol +
      " withdraws it, or wait (cmdatl clock advance on the mock account); "
      "then cmdatl order reconcile " +
      symbol;
  }
  if (status) {
    return "cmdatl order reconcile " + symbol + " records it from holdings; sends nothing";
  }
  return "the broker never named it: cmdatl order reconcile " + symbol +
    "; if it stays owed, report to the operator, who reads the order list and holdings and runs cmdatl order "
    "release " +
    symbol;
}

/** @brief A holdings, buying-power or order-list read the broker did not answer: `account.unreadable`. */
struct Unreadable : std::runtime_error {
  using std::runtime_error::runtime_error;
};

/**
 * @brief Throws `Unreadable` for a read: a simulated broker's message is the library's own; of a broker's error only
 *   a short printable code is shown, since its message may quote what the broker answered.
 * @tparam Desk The desk type.
 * @param what What was read.
 * @param error The error.
 */
template <typename Desk>
[[noreturn]] void unreadable(const std::string& what, const algotradelib::BrokerError& error) {
  auto message = "the " + std::string(Desk::broker_name) + " broker did not answer " + what;
  const auto& code = error.broker_code_;
  if (Desk::simulated) {
    message += ": " + error.message_;
  } else if (
    !code.empty() && code.size() <= 32 &&
    code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.") == std::string::npos
  ) {
    message += " (code " + code + ")";
  }
  throw Unreadable(message);
}

/**
 * @brief Before a broker read: on a broker's desk, throws `Stopped` once a stop was asked for, so no further read is
 *   made (a read in flight is not cut short).
 * @tparam Desk The desk type.
 * @param desk The desk.
 */
template <typename Desk>
void before_read(Desk& desk) {
  if constexpr (!Desk::simulated) {
    desk.stop_check();
  }
}

/**
 * @brief A whole amount as the reply's text.
 * @param value The amount.
 * @return The text.
 */
inline std::string money(std::int64_t value) {
  return std::to_string(value);
}

/**
 * @brief A reply carrying a read's body that cannot be affirmed: exit 4 `unknown.journal_damaged` when the journal is
 *   not intact, the body kept beside the error; the body alone otherwise.
 * @tparam Desk The desk type.
 * @param account The account.
 * @param body The read's body.
 * @return The reply.
 */
template <typename Desk>
Reply read_reply(const BasicAccount<Desk>& account, json::object body) {
  if (account.journal_intact()) {
    Reply reply;
    reply.body_ = std::move(body);
    return reply;
  }
  auto reply = account.journal_damaged_reply();
  for (auto& entry : body) {
    reply.body_[entry.key()] = std::move(entry.value());
  }
  return reply;
}

/**
 * @brief The gates every placement shares, as `not_accepted` words in their fixed order.
 * @param readiness The gates.
 * @return The failing ones among `not_armed`, `orders_left_unknown`, `daily_orders_used`, `phase`.
 */
inline std::vector<std::string> account_gates(const Readiness& readiness) {
  std::vector<std::string> failing;
  if (!readiness.armed_) {
    failing.emplace_back("not_armed");
  }
  if (!readiness.orders_left_) {
    failing.emplace_back("orders_left_unknown");
  } else if (*readiness.orders_left_ <= 0) {
    failing.emplace_back("daily_orders_used");
  }
  if (!readiness.phase_permitted_) {
    failing.emplace_back("phase");
  }
  return failing;
}

/**
 * @brief Words as a JSON array.
 * @param words The words.
 * @return The array.
 */
inline json::array words_json(const std::vector<std::string>& words) {
  json::array out;
  for (const auto& word : words) {
    out.push_back(json::value(word));
  }
  return out;
}

/**
 * @brief The orders left today as JSON.
 * @param readiness The gates.
 * @return The count, or null when unknown.
 */
inline json::value orders_left_json(const Readiness& readiness) {
  return readiness.orders_left_ ? json::value(*readiness.orders_left_) : json::value(nullptr);
}

/**
 * @brief One quote row: the last price, the band, and whether an order on it passes the preliminary gates now.
 * @tparam Desk The desk type.
 * @param account The account.
 * @param desk The desk.
 * @param symbol The symbol, in the bars.
 * @return The row.
 */
template <typename Desk>
json::object quote_row(BasicAccount<Desk>& account, Desk& desk, const std::string& symbol) {
  const auto& readiness = account.readiness();
  const auto& market = account.market();
  json::object row;
  row["symbol"] = symbol;
  before_read(desk);
  const auto quote = desk.market_session().quote(instrument_of(market, symbol));
  row["last_price"] = quote ? json::value(quote.value().last_price_.str()) : json::value(nullptr);
  row["currency"] = quote ? json::value(quote.value().currency_.str()) : json::value(nullptr);
  std::optional<algotradelib::PriceLimits> band;
  if constexpr (Desk::MarketSession::Caps::has_price_limits) {
    before_read(desk);
    auto read = desk.market_session().price_limits(instrument_of(market, symbol));
    if (read) {
      band = std::move(read.value());
    }
  }
  const bool banded = band && band->upper_ && band->lower_;
  row["upper_limit"] = banded ? json::value(band->upper_->str()) : json::value(nullptr);
  row["lower_limit"] = banded ? json::value(band->lower_->str()) : json::value(nullptr);
  const bool allowed = account.config().allows(symbol);
  row["symbol_allowed"] = allowed;
  auto failing = account_gates(readiness);
  if (!desk.accepts_orders_at(symbol, desk.now())) {
    failing.emplace_back("market_closed");
  }
  if (!allowed) {
    failing.emplace_back("symbol_not_allowed");
  }
  // A price in another currency than the account's is no price, as at the placement boundary.
  if (!quote || !(quote.value().currency_ == market.currency_)) {
    failing.emplace_back("no_price");
  }
  row["orders_accepted_now"] = failing.empty();
  row["not_accepted"] = words_json(failing);
  return row;
}

/**
 * @brief The holdings rows, optionally of one symbol.
 * @tparam Desk The desk type.
 * @param desk The desk.
 * @param only The symbol, or nothing for all.
 * @return The rows.
 */
template <typename Desk>
json::array positions_json(Desk& desk, const std::optional<std::string>& only) {
  before_read(desk);
  const auto holdings = desk.session().holdings();
  if (!holdings) {
    unreadable<Desk>("holdings", holdings.error());
  }
  json::array rows;
  for (const auto& p : holdings.value().positions_) {
    if (only && p.instrument_.symbol_ != *only) {
      continue;
    }
    json::object row;
    row["symbol"] = p.instrument_.symbol_;
    row["quantity"] = p.quantity_.str();
    row["sellable"] = p.sellable_quantity_ ? json::value(p.sellable_quantity_->str()) : json::value(nullptr);
    row["average_price"] = p.average_purchase_price_.str();
    row["last_price"] = p.last_price_.str();
    row["market_value"] = p.market_value_.amount_.str();
    row["currency"] = p.market_value_.currency_.str();
    rows.push_back(std::move(row));
  }
  return rows;
}

/**
 * @brief The word for why a run did not open, as replies name it.
 * @param kind The library's kind.
 * @return `no_run`, `damaged`, `ledger`, `currency`, `transfer`, `write`, or `none`.
 */
inline const char* run_refusal_word(algotradelib::runner::RunRefusal kind) {
  using Kind = algotradelib::runner::RunRefusal;
  switch (kind) {
    case Kind::NO_RUN:
      return "no_run";
    case Kind::DAMAGED:
      return "damaged";
    case Kind::LEDGER:
      return "ledger";
    case Kind::CURRENCY:
      return "currency";
    case Kind::TRANSFER:
      return "transfer";
    case Kind::WRITE:
      return "write";
    case Kind::NONE:
      break;
  }
  return "none";
}

/**
 * @brief A run budget's figures for a reply, from the journal's view: `run_budget` (the run's id, whether it is open,
 *   closing the old run's orders), `run_cash` and `run_holding` by symbol; null without a budget, a field null where
 *   unknown.
 * @tparam Desk The desk type.
 * @param account The account.
 * @param body Where the fields go.
 */
template <typename Desk>
void run_json(BasicAccount<Desk>& account, json::object& body) {
  const auto& view = account.journal();
  if (account.config().limits_.budget_.empty()) {
    body["run_budget"] = nullptr;
    body["run_cash"] = nullptr;
    body["run_holding"] = nullptr;
    return;
  }
  // A command reads the run as a resume: it is open, there is none (a journal no command started yet included), or
  // the library names why it cannot be taken up (a damaged one makes the whole read unknown before this).
  const auto& run = view.run_;
  json::object out{{"id", run ? json::value(run->id_) : json::value(nullptr)}, {"opened", run && run->opened_}};
  if (!run || !run->opened_) {
    const auto kind = run ? run->refusal_ : algotradelib::runner::RunRefusal::NO_RUN;
    out["refused"] = run_refusal_word(kind);
    out["detail"] = run ? json::value(run->refused_) : json::value(nullptr);
    out["next"] = kind == algotradelib::runner::RunRefusal::CURRENCY ?
      "the operator writes limits.budget for the account's currency, or opens a new run with cmdatl run" :
      NO_RUN_NEXT;
  }
  body["run_budget"] = std::move(out);
  body["run_cash"] = view.run_cash_ ? json::value(view.run_cash_->amount_.str()) : json::value(nullptr);
  json::object holding;
  for (const auto& symbol : account.config().limits_.symbols_) {
    const auto found = view.run_holding_.find(symbol);
    holding[symbol] = found == view.run_holding_.end() ? json::value(nullptr) : json::value(found->second);
  }
  body["run_holding"] = std::move(holding);
}

/**
 * @brief The buying power in the account's currency.
 * @tparam Desk The desk type.
 * @param account The account.
 * @param desk The desk.
 * @return The amount as text, or null where the broker states no buying power.
 */
template <typename Desk>
json::value buying_power_json(BasicAccount<Desk>& account, Desk& desk) {
  if constexpr (Desk::Session::Caps::has_buying_power) {
    before_read(desk);
    const auto power = desk.session().buying_power(account.market().currency_);
    if (!power) {
      unreadable<Desk>("buying power", power.error());
    }
    return json::value(power.value().cash_.amount_.str());
  } else {
    (void)account;
    (void)desk;
    return json::value(nullptr);
  }
}

/**
 * @brief The working orders, read once.
 * @tparam Desk The desk type.
 * @param desk The desk.
 * @return The listing.
 */
template <typename Desk>
auto working_orders(Desk& desk) {
  before_read(desk);
  auto working = desk.session().working_orders();
  if (!working) {
    unreadable<Desk>("the order list", working.error());
  }
  return std::move(working.value());
}

/**
 * @brief The owed rows, optionally of one symbol: the library's state, and what the market shows.
 * @tparam Desk The desk type.
 * @tparam Working The working-order listing.
 * @param account The account.
 * @param desk The desk.
 * @param only The symbol, or nothing for all.
 * @param working The working orders, read once (empty when no row names an order).
 * @return The rows.
 */
template <typename Desk, typename Working>
json::array owed_json(
  const BasicAccount<Desk>& account, Desk& desk, const std::optional<std::string>& only, const Working& working
) {
  json::array rows;
  for (const auto& owed : account.journal().owed_) {
    if (only && owed.symbol_ != *only) {
      continue;
    }
    json::object row;
    row["symbol"] = owed.symbol_;
    row["side"] = owed.side_;
    row["quantity"] = owed.quantity_;
    row["journal_id"] = owed.journal_id_;
    row["state"] = owed.state_;
    row["order_id"] = owed.order_id_.empty() ? json::value(nullptr) : json::value(owed.order_id_);
    const auto status = owed.order_id_.empty() ? std::nullopt : desk.order_status(owed.order_id_, working);
    row["broker_status"] = status ? json::value(*status) : json::value(nullptr);
    row["next"] = owed_next(owed.symbol_, owed.state_, status, Desk::simulated);
    rows.push_back(std::move(row));
  }
  return rows;
}

/**
 * @brief The owed rows, optionally of one symbol, reading the order list only when a row names an order.
 * @tparam Desk The desk type.
 * @param account The account.
 * @param desk The desk.
 * @param only The symbol, or nothing for all.
 * @return The rows.
 */
template <typename Desk>
json::array owed_rows(const BasicAccount<Desk>& account, Desk& desk, const std::optional<std::string>& only) {
  const auto& owed = account.journal().owed_;
  const bool named = std::any_of(owed.begin(), owed.end(), [&only](const Owed& row) {
    return !row.order_id_.empty() && (!only || row.symbol_ == *only);
  });
  return owed_json(account, desk, only, named ? working_orders(desk) : decltype(working_orders(desk)){});
}

/**
 * @brief The working-order rows.
 * @tparam Working The working-order listing.
 * @param working The working orders, read once.
 * @return The rows.
 */
template <typename Working>
json::array orders_json(const Working& working) {
  json::array rows;
  for (const auto& w : working.orders_) {
    const auto& o = w.order_;
    json::object row;
    row["order_id"] = o.order_id_;
    row["symbol"] = o.instrument_.symbol_;
    row["side"] = o.side_ == algotradelib::OrderSide::BUY ? "buy" : "sell";
    row["quantity"] = o.quantity_.str();
    row["filled"] = o.execution_.filled_quantity_.str();
    row["price"] = o.price_ ? json::value(o.price_->str()) : json::value(nullptr);
    row["status"] = o.status_ == algotradelib::OrderStatus::PARTIAL_FILLED ? "partial" : "pending";
    row["currency"] = o.currency_.str();
    rows.push_back(std::move(row));
  }
  return rows;
}

/**
 * @brief The cash a simulated broker keeps; null on a broker's account, whose holdings carry no cash figure.
 * @tparam Desk The desk type.
 * @param desk The desk.
 * @return The amount, or null.
 */
template <typename Desk>
json::value cash_json(Desk& desk) {
  if constexpr (Desk::simulated) {
    return json::value(desk.paper_cash());
  } else {
    return json::value(nullptr);
  }
}

/**
 * @brief Where the data ends: the last session's close.
 * @tparam Desk The desk type.
 * @param desk The desk.
 * @return The instant, KST with its offset.
 */
template <typename Desk>
std::string data_end_text(Desk& desk) {
  return kst_iso(open_of(desk.data_end()) + SESSION_LENGTH);
}

/**
 * @brief `cmdatl status`: the whole picture in one read under one lock.
 * @tparam Desk The desk type.
 * @param invocation The arguments.
 * @param account The account.
 * @param desk The desk.
 * @param output The output.
 * @return The reply.
 */
template <typename Desk>
Reply status_reply(const Invocation& invocation, BasicAccount<Desk>& account, Desk& desk, Output& output) {
  (void)invocation;
  (void)output;
  const auto& readiness = account.readiness();
  json::object body;
  body["now"] = kst_iso(desk.now());
  body["phase"] = readiness.phase_;
  body["armed"] = readiness.armed_;
  auto failing = account_gates(readiness);
  const auto& symbols = account.config().limits_.symbols_;
  const bool any_open = std::any_of(symbols.begin(), symbols.end(), [&](const std::string& symbol) {
    return desk.accepts_orders_at(symbol, desk.now());
  });
  if (!any_open) {
    failing.emplace_back("market_closed");
  }
  body["orders_accepted_now"] = failing.empty();
  body["not_accepted"] = words_json(failing);
  body["orders_left_today"] = orders_left_json(readiness);
  body["positions"] = positions_json(desk, std::nullopt);
  body["cash"] = cash_json(desk);
  body["buying_power"] = buying_power_json(account, desk);
  run_json(account, body);
  const auto working = working_orders(desk);
  body["owed"] = owed_json(account, desk, std::nullopt, working);
  body["orders"] = orders_json(working);
  json::array quotes;
  for (const auto& symbol : symbols) {
    quotes.push_back(quote_row(account, desk, symbol));
  }
  body["quotes"] = std::move(quotes);
  if constexpr (Desk::simulated) {
    body["data_end"] = data_end_text(desk);
  } else {
    body["data_end"] = nullptr;
  }
  body["capabilities"] = account_capabilities<typename Desk::Session::Caps>(Desk::simulated);
  body["assumed"] = account_assumptions<typename Desk::Session>();
  body["state_dir"] = account.dir();
  return read_reply(account, std::move(body));
}

/**
 * @brief `cmdatl account [--symbol SYMBOL]`: positions, cash, buying power, owed orders, orders left today.
 * @tparam Desk The desk type.
 * @param invocation The arguments.
 * @param account The account.
 * @param desk The desk.
 * @param output The output.
 * @return The reply.
 */
template <typename Desk>
Reply account_reply(const Invocation& invocation, BasicAccount<Desk>& account, Desk& desk, Output& output) {
  (void)output;
  const auto only = invocation.has("symbol") ? std::optional<std::string>(invocation.get("symbol")) : std::nullopt;
  json::object body;
  body["now"] = kst_iso(desk.now());
  body["positions"] = positions_json(desk, only);
  body["cash"] = cash_json(desk);
  body["buying_power"] = buying_power_json(account, desk);
  run_json(account, body);
  body["owed"] = owed_rows(account, desk, only);
  body["orders_left_today"] = orders_left_json(account.readiness());
  return read_reply(account, std::move(body));
}

/**
 * @brief `cmdatl quote SYMBOL...`: one row per symbol; a symbol with no rows in the bars answers `quote.no_data`,
 *   or `unknown.journal_damaged` naming it when the journal is not intact.
 * @tparam Desk The desk type.
 * @param invocation The arguments.
 * @param account The account.
 * @param desk The desk.
 * @param output The output.
 * @return The reply.
 */
template <typename Desk>
Reply quote_reply(const Invocation& invocation, BasicAccount<Desk>& account, Desk& desk, Output& output) {
  (void)output;
  const auto found = invocation.values_.find("SYMBOL");
  const auto symbols = found == invocation.values_.end() ? std::vector<std::string>{} : found->second;
  std::vector<std::string> missing;
  for (const auto& symbol : symbols) {
    if (!desk.has_symbol(symbol) && std::find(missing.begin(), missing.end(), symbol) == missing.end()) {
      missing.push_back(symbol);
    }
  }
  if (!missing.empty()) {
    std::string names;
    for (const auto& symbol : missing) {
      names += (names.empty() ? "" : ", ") + symbol;
    }
    if (!account.journal_intact()) {
      // The journal's unknown state comes first; the missing symbols stay in its message, and no quote is given.
      auto reply = account.journal_damaged_reply();
      auto& error = reply.body_["error"].as_object();
      error["message"] =
        std::string(error["message"].as_string()) + "; the mock market's bars have no rows for " + names;
      return reply;
    }
    return error_reply(
      Exit::FAILED, "quote.no_data", "the mock market's bars have no rows for " + names,
      "cmdatl env shows the bars file"
    );
  }
  json::object body;
  body["now"] = kst_iso(desk.now());
  body["phase"] = account.readiness().phase_;
  json::array quotes;
  for (const auto& symbol : symbols) {
    quotes.push_back(quote_row(account, desk, symbol));
  }
  body["quotes"] = std::move(quotes);
  return read_reply(account, std::move(body));
}

/**
 * @brief `cmdatl order list`: the working orders.
 * @tparam Desk The desk type.
 * @param invocation The arguments.
 * @param account The account.
 * @param desk The desk.
 * @param output The output.
 * @return The reply.
 */
template <typename Desk>
Reply order_list_reply(const Invocation& invocation, BasicAccount<Desk>& account, Desk& desk, Output& output) {
  (void)invocation;
  (void)output;
  json::object body;
  body["now"] = kst_iso(desk.now());
  body["orders"] = orders_json(working_orders(desk));
  return read_reply(account, std::move(body));
}

/**
 * @brief `cmdatl clock`: the account's time, the phase and where the data ends.
 * @tparam Desk The desk type.
 * @param invocation The arguments.
 * @param account The account.
 * @param desk The desk.
 * @param output The output.
 * @return The reply.
 */
template <typename Desk>
Reply clock_reply(const Invocation& invocation, BasicAccount<Desk>& account, Desk& desk, Output& output) {
  (void)invocation;
  (void)output;
  json::object body;
  body["now"] = kst_iso(desk.now());
  body["phase"] = account.readiness().phase_;
  body["data_end"] = data_end_text(desk);
  return read_reply(account, std::move(body));
}

/**
 * @brief Reads a whole number written in digits only, within a range.
 * @param text The text.
 * @param low The lowest value.
 * @param high The highest value.
 * @return The number, or nothing.
 */
inline std::optional<std::int64_t> whole_in(const std::string& text, std::int64_t low, std::int64_t high) {
  if (text.empty() || text.size() > 6 || text.find_first_not_of("0123456789") != std::string::npos) {
    return std::nullopt;
  }
  const auto value = std::stoll(text);
  if (value < low || value > high) {
    return std::nullopt;
  }
  return value;
}

/**
 * @brief Checks `clock advance`'s arguments before the account is opened: exactly one of `--minutes N` (1-20160),
 *   `--hours N` (1-336), `--to TIME`, `--next-open`.
 * @param invocation The arguments.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> check_advance(const Invocation& invocation, bool = false) {
  int given = 0;
  for (const char* name : {"minutes", "hours", "to", "next-open"}) {
    given += invocation.has(name) ? 1 : 0;
  }
  if (given != 1) {
    return error_reply(
      Exit::USAGE, "usage.bad_option", "clock advance takes exactly one of --minutes, --hours, --to and --next-open",
      "cmdatl clock advance --help"
    );
  }
  if (invocation.has("minutes") && !whole_in(invocation.get("minutes"), 1, 20160)) {
    return error_reply(Exit::USAGE, "usage.bad_value", "--minutes is a whole number from 1 to 20160", "");
  }
  if (invocation.has("hours") && !whole_in(invocation.get("hours"), 1, 336)) {
    return error_reply(Exit::USAGE, "usage.bad_value", "--hours is a whole number from 1 to 336", "");
  }
  if (invocation.has("to") && !parse_kst(invocation.get("to"))) {
    return error_reply(
      Exit::USAGE, "usage.bad_value", "--to is a KST time written YYYY-MM-DDTHH:MM, from 1990-01-01 to 2100-12-31", ""
    );
  }
  return std::nullopt;
}

/**
 * @brief Checks that every `SYMBOL` and `--symbol` is a symbol, before the account is opened.
 * @param invocation The arguments.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> check_symbols(const Invocation& invocation, bool = false) {
  for (const char* name : {"SYMBOL", "symbol"}) {
    const auto found = invocation.values_.find(name);
    if (found == invocation.values_.end()) {
      continue;
    }
    for (const auto& symbol : found->second) {
      if (!valid_symbol(symbol)) {
        return error_reply(
          Exit::USAGE, "usage.bad_value",
          "'" + symbol + "' is not a symbol: 1 to 32 of letters, digits, '.', '_' or '-'", ""
        );
      }
    }
  }
  return std::nullopt;
}

/**
 * @brief What the market did since the last drain, as reply rows.
 * @tparam Desk The desk type.
 * @param desk The desk.
 * @return The rows: at, kind, order_id, symbol, side, quantity, and for a fill its price, commission and tax.
 */
template <typename Desk>
json::array events_json(Desk& desk) {
  json::array events;
  for (const auto& event : desk.drain_events()) {
    json::object row;
    row["at"] = kst_iso(event.at_);
    row["kind"] = event.kind_;
    row["order_id"] = event.order_id_;
    row["symbol"] = event.symbol_;
    row["side"] = event.side_;
    row["quantity"] = event.quantity_;
    if (event.price_) {
      row["price"] = *event.price_;
      row["commission"] = event.commission_;
      row["tax"] = event.tax_;
    }
    events.push_back(std::move(row));
  }
  return events;
}

/**
 * @brief The reply after an advance whose line may have reached the disk, or did: its outcome is not known.
 * @param what What happened.
 * @return The reply (exit 4).
 */
inline Reply advance_unknown(const std::string& what) {
  return error_reply(
    Exit::UNKNOWN, "unknown.clock_advance", what + "; the clock may have moved",
    "cmdatl clock shows where the clock stands: read it before any other command"
  );
}

/**
 * @brief `cmdatl clock advance`: moves the mock clock, matching resting orders on the way.
 *
 * Refused before anything is recorded (nothing changed): a target not after now, past the data, a journal that is
 * not intact, a lost lock.
 * A move the state file did not record leaves the clock where it was (exit 1); one whose flush was not confirmed, a
 * market that halted, or anything failing after the move, leaves the outcome unknown (exit 4).
 *
 * @tparam Desk The desk type.
 * @param invocation The arguments, checked by `check_advance`.
 * @param account The account.
 * @param desk The desk.
 * @param output The output.
 * @return The reply.
 */
template <typename Desk>
Reply advance_reply(const Invocation& invocation, BasicAccount<Desk>& account, Desk& desk, Output& output) {
  (void)output;
  if (!account.journal_intact()) {
    return account.journal_damaged_reply();
  }
  const auto from = desk.now();
  Clock::time_point target = from;
  if (invocation.has("minutes")) {
    target = from + std::chrono::minutes(*whole_in(invocation.get("minutes"), 1, 20160));
  } else if (invocation.has("hours")) {
    target = from + std::chrono::hours(*whole_in(invocation.get("hours"), 1, 336));
  } else if (invocation.has("to")) {
    target = *parse_kst(invocation.get("to"));
  } else {
    const auto next = desk.next_session_after(from);
    if (!next) {
      return error_reply(
        Exit::FAILED, "clock.past_data",
        "no session after " + kst_iso(from) + " in the mock market's data, which ends " + data_end_text(desk),
        "cmdatl clock shows where the data ends"
      );
    }
    target = *next;
  }
  if (target <= from) {
    return error_reply(
      Exit::FAILED, "clock.backwards", "the clock is at " + kst_iso(from) + " and only moves forward",
      "cmdatl clock shows where the clock stands"
    );
  }
  if (target > desk.clock_limit()) {
    return error_reply(
      Exit::FAILED, "clock.past_data",
      "the mock market's data ends " + data_end_text(desk) + "; the clock goes at most a day past it",
      "cmdatl clock shows where the data ends"
    );
  }
  switch (desk.advance_to(target)) {
    case Moved::OK:
      break;
    case Moved::LOCK_LOST:
      return lock_lost_reply();
    case Moved::NOT_WRITTEN:
      return error_reply(
        Exit::FAILED, "file.unwritable",
        "the advance could not be written to the account's state file; the clock has not moved",
        "check the account's directory"
      );
    case Moved::UNCONFIRMED:
      return advance_unknown("the advance was written to the account's state file but not flushed to disk");
    case Moved::HALTED:
      return advance_unknown(desk.halted().value_or("the mock market halted"));
  }
  // Committed: from here a failure leaves the outcome unknown, never a plain failure.
  try {
    json::object body;
    body["from"] = kst_iso(from);
    body["now"] = kst_iso(desk.now());
    body["phase"] = phase_of(desk, account.market());
    auto events = events_json(desk);
    body["events"] = std::move(events);
    Reply reply;
    reply.body_ = std::move(body);
    return reply;
  } catch (const std::exception& error) {
    return advance_unknown(std::string("the advance was applied but its reply failed: ") + error.what());
  }
}

} // namespace cmdatl
