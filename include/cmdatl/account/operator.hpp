#pragma once

// The operator's file: TOML named by CMDATL_CONFIG only, one account per file, read once per invocation.
//
// Strict in two layers: toml++ refuses what TOML 1.0 forbids (a key or a table defined twice, an unclosed table, a
// bare word as a value, text that is not UTF-8); the validator below then refuses any key it does not list, any
// value of another TOML type, and any value outside its range, with the file, the line and the column.

#include "../core/builtins.hpp"
#include "../core/home.hpp"
#include "../core/options.hpp"
#include "../core/reply.hpp"
#include "../core/runs.hpp"
#include "../core/time.hpp"
#include "../core/toml.hpp"
#include "../system/files.hpp"
#include "./bars.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cmdatl {

/** @brief The largest operator's file, in bytes. */
inline constexpr std::size_t MAX_CONFIG_BYTES = 64u << 10;

/**
 * @brief Whether a limit sits outside the collar around the last price: the one rule once() and a run's placements
 *   apply, in the same arithmetic, so they agree at the edge.
 * @param limit The limit price.
 * @param mark The last price.
 * @param collar The operator's collar, as a fraction.
 * @return Whether it is outside (a last price of zero or below is outside every collar).
 */
inline bool outside_collar(double limit, double mark, double collar) {
  return mark <= 0 || std::abs(limit - mark) > collar * mark;
}

/** @brief The fees a run budget estimates for each order (`[limits.fees]`), as decimals written. */
struct Fees {
  /** @brief The fraction of an order's value charged as commission, such as `0.00015`. */
  std::string commission_rate_;
  /** @brief The least commission on one order, in the account's currency. */
  std::string commission_minimum_;
  /** @brief A fraction charged on top of the commission (an institution fee), or empty for none. */
  std::string institution_rate_;
  /** @brief The fraction of a sell's value charged as tax, or empty for none. */
  std::string sell_tax_rate_;
};

/** @brief Cash the operator adds to the account's run or takes from it, once (`[[limits.transfer]]`). */
struct Transfer {
  /** @brief The operator's id for it, applied once. */
  std::string id_;
  /** @brief How much, in the account's currency, as a decimal. */
  std::string amount_;
  /** @brief Whether it is taken from the run. */
  bool withdrawal_{false};
};

/** @brief The operator's limits. */
struct Limits {
  /** @brief The symbols that may be traded at all. */
  std::vector<std::string> symbols_;
  /** @brief The largest position each symbol may reach, in shares; in parts of one (`FRACTION_PARTS`) on a broker that
   * takes fractions. */
  std::map<std::string, std::int64_t> position_;
  /** @brief The largest value of one order, in KRW, as a decimal. */
  std::string order_value_;
  /** @brief The most placements per KST date, every sender on the account. */
  std::int64_t daily_orders_{0};
  /** @brief The order type allowed: `limit`. */
  std::string order_type_{"limit"};
  /** @brief How far a limit may sit from the last price, as a fraction. */
  double collar_{0.05};
  /** @brief The market phases in which anything may be sent. */
  std::vector<std::string> phases_{"open"};
  /** @brief How long a plan id stays good, in seconds. */
  std::int64_t plan_ttl_{60};
  /** @brief How old holdings and the listing may be when a decision is made, in seconds. */
  std::int64_t portfolio_age_{30};
  /** @brief The run's starting cash in the account's currency, as a decimal, or empty for no run budget. */
  std::string budget_;
  /** @brief The fees the budget estimates; set exactly when `budget_` is. */
  std::optional<Fees> fees_;
  /** @brief Deposits and withdrawals for the account's run, in the file's order. */
  std::vector<Transfer> transfers_;
};

/** @brief What the mock market is built from. */
struct PaperSettings {
  /** @brief The bars file, absolute. */
  std::string bars_;
  /** @brief The opening cash, KRW. */
  std::int64_t cash_{0};
  /** @brief The first instant, as written (`YYYY-MM-DDTHH:MM`, KST). */
  std::string start_;
  /** @brief The first instant. */
  Clock::time_point start_at_{};
};

/** @brief Which quantities `limits.position` may state. */
enum class Quantities {
  /** @brief What the row of the broker the file names says: a command, which serves every broker. */
  BY_BROKER,
  /** @brief Whole shares only: a driver whose client takes no fraction. */
  WHOLE,
  /** @brief Decimals too: a driver whose client takes them. */
  FRACTIONAL,
};

/** @brief The operator's file, read and checked. */
struct OperatorConfig {
  /** @brief The file, absolute. */
  std::string path_;
  /** @brief Its directory, absolute. */
  std::string dir_;
  /** @brief The `atlc` key, absolute, or empty. */
  std::string atlc_;
  /** @brief The `atlbroker` key, absolute, or empty. */
  std::string atlbroker_;
  /** @brief The broker: `mock`, `kis` or a broker folder's name. */
  std::string broker_;
  /** @brief A broker folder's path (`account.adapter`), absolute as written, or empty for a built-in broker. */
  std::string adapter_;
  /** @brief Where `account.adapter` is written. */
  toml::source_position adapter_at_{};
  /** @brief A broker folder's options (`[account.options]`), as written; checked against its declarations by the run. */
  std::vector<options::Given> options_;
  /** @brief The environment: `mock` for the mock broker, else `demo` or `real`. */
  std::string env_;
  /** @brief The account's number; empty for a KIS account whose login names it (the run fills it from the login). */
  std::string number_;
  /** @brief The limits. */
  Limits limits_;
  /** @brief The mock market. */
  PaperSettings paper_;

  /**
   * @brief The armed file: `<stem>.armed` beside the operator's file, fixed.
   * @return The path.
   */
  std::string armed_path() const {
    const std::filesystem::path file(path_);
    return (file.parent_path() / (file.stem().string() + ".armed")).string();
  }

  /**
   * @brief The operator's approval for `order release`: `<stem>.release` beside the operator's file, fixed.
   * @return The path.
   */
  std::string release_path() const {
    const std::filesystem::path file(path_);
    return (file.parent_path() / (file.stem().string() + ".release")).string();
  }

  /**
   * @brief The journal's scope, `<broker>:<env>:<number>`.
   * @return The scope.
   */
  std::string scope() const {
    return number_.empty() ? broker_ + ":" + env_ : broker_ + ":" + env_ + ":" + number_;
  }

  /**
   * @brief The account's directory name, `<broker>-<env>-<number>`.
   * @return The name.
   */
  std::string account_name() const {
    return number_.empty() ? broker_ + "-" + env_ : broker_ + "-" + env_ + "-" + number_;
  }

  /**
   * @brief Whether a symbol may be traded.
   * @param symbol The symbol.
   * @return Whether it is in `limits.symbols`.
   */
  bool allows(const std::string& symbol) const {
    return std::find(limits_.symbols_.begin(), limits_.symbols_.end(), symbol) != limits_.symbols_.end();
  }
};

/** @brief Why the operator's file was not read. */
struct ConfigError {
  /** @brief `config.missing`, `config.invalid` or `unsupported.broker`. */
  std::string code_;
  /** @brief What is wrong. */
  std::string message_;
  /** @brief The line, from 1, or 0 when none applies. */
  std::uint32_t line_{0};
  /** @brief The column, from 1, or 0 when none applies. */
  std::uint32_t column_{0};
};

/** @brief The operator's file as one invocation read it: every consumer in the invocation reads this one. */
struct ConfigSnapshot {
  /** @brief What was found. */
  enum class State {
    UNSET,
    MISSING,
    INVALID,
    OK,
  };
  /** @brief What was found. */
  State state_{State::UNSET};
  /** @brief `CMDATL_CONFIG` as written, or empty. */
  std::string path_;
  /** @brief The file, when `OK`. */
  std::optional<OperatorConfig> config_;
  /** @brief Why not, when `MISSING` or `INVALID`. */
  ConfigError error_;

  /**
   * @brief The state's name.
   * @return `unset`, `missing`, `invalid` or `ok`.
   */
  const char* state_name() const {
    switch (state_) {
      case State::UNSET:
        return "unset";
      case State::MISSING:
        return "missing";
      case State::INVALID:
        return "invalid";
      case State::OK:
        return "ok";
    }
    return "unknown";
  }
};

namespace config_detail {

/**
 * @brief A path from the file, relative to its directory.
 * @param text The path as written.
 * @param dir The file's directory.
 * @return The absolute path.
 */
inline std::string resolved(const std::string& text, const std::string& dir) {
  const std::filesystem::path path(text);
  return path.is_absolute() ?
    path.lexically_normal().string() :
    (std::filesystem::path(dir) / path).lexically_normal().string();
}

/**
 * @brief Whether a text is an order value: `[0-9]{1,14}(\.[0-9]{1,4})?`, above 0 and at most 10^13.
 * @param text The text.
 * @return Whether it is.
 */
inline bool order_value_text(const std::string& text) {
  const auto dot = text.find('.');
  const auto whole = text.substr(0, dot);
  const auto fraction = dot == std::string::npos ? std::string() : text.substr(dot + 1);
  const auto digits = [](const std::string& part) {
    return std::all_of(part.begin(), part.end(), [](char c) {
      return c >= '0' && c <= '9';
    });
  };
  if (whole.empty() || whole.size() > 14 || !digits(whole)) {
    return false;
  }
  if (dot != std::string::npos && (fraction.empty() || fraction.size() > 4 || !digits(fraction))) {
    return false;
  }
  const auto units = std::stoll(whole);
  const bool fraction_zero = fraction.find_first_not_of('0') == std::string::npos;
  if (units == 0 && fraction_zero) {
    return false;
  }
  return units < 10000000000000LL || (units == 10000000000000LL && fraction_zero);
}

/**
 * @brief Whether a text is a fee: a rate `[0-9](\.[0-9]{1,8})?` at most 1, or an amount `[0-9]{1,14}(\.[0-9]{1,4})?`
 *   at most 10^13 (as `order_value`, so it always parses), 0 or more.
 * @param text The text.
 * @param rate Whether it is a fraction of an order's value.
 * @return Whether it is.
 */
inline bool fee_text(const std::string& text, bool rate) {
  const auto dot = text.find('.');
  const auto whole = text.substr(0, dot);
  const auto fraction = dot == std::string::npos ? std::string() : text.substr(dot + 1);
  const auto digits = [](const std::string& part) {
    return std::all_of(part.begin(), part.end(), [](char c) {
      return c >= '0' && c <= '9';
    });
  };
  if (whole.empty() || whole.size() > 14 || !digits(whole)) {
    return false;
  }
  if (dot != std::string::npos && (fraction.empty() || fraction.size() > (rate ? 8u : 4u) || !digits(fraction))) {
    return false;
  }
  const auto units = std::stoll(whole);
  const bool fraction_zero = fraction.find_first_not_of('0') == std::string::npos;
  return rate ?
    units == 0 || (units == 1 && fraction_zero) :
    units < 10000000000000LL || (units == 10000000000000LL && fraction_zero);
}

/**
 * @brief Reads an amount written as `order_value` is: an integer, or a string holding a decimal, above 0, at most
 *   10^13, with at most four decimals.
 * @param table The table.
 * @param key The key.
 * @param label The key's full name, for messages.
 * @param out Set to the decimal's text.
 * @return The refusal, or nothing.
 */
inline std::optional<Refusal> amount_of(
  const toml::table& table, const char* key, const std::string& label, std::string& out
) {
  const auto* node = table.get(key);
  if (const auto* whole = node->as_integer()) {
    if (whole->get() <= 0 || whole->get() > 10000000000000LL) {
      return refuse(node->source(), label + " must be above 0 and at most 10000000000000");
    }
    out = std::to_string(whole->get());
    return std::nullopt;
  }
  if (const auto* written = node->as_string()) {
    if (!order_value_text(written->get())) {
      return refuse(
        node->source(), label + " must be a decimal above 0 and at most 10000000000000, with at most four decimals"
      );
    }
    out = written->get();
    return std::nullopt;
  }
  return refuse(node->source(), label + " must be an integer, or a string holding a decimal, not " + type_name(*node));
}

/**
 * @brief Reads a fee: the integer 0, or a string holding a decimal of at most eight decimals (a rate at most 1).
 * @param table The table.
 * @param key The key.
 * @param label The key's full name, for messages.
 * @param rate Whether it is a fraction of an order's value.
 * @param out Set to the decimal's text.
 * @return The refusal, or nothing.
 */
inline std::optional<Refusal> fee_of(
  const toml::table& table, const char* key, const std::string& label, bool rate, std::string& out
) {
  const auto* node = table.get(key);
  if (const auto* whole = node->as_integer()) {
    if (whole->get() != 0) {
      return refuse(
        node->source(), label + " other than 0 is written as a string holding a decimal, such as \"0.00015\""
      );
    }
    out = "0";
    return std::nullopt;
  }
  const auto* written = node->as_string();
  if (written == nullptr || !fee_text(written->get(), rate)) {
    const std::string bound = rate ?
      " of at most eight decimals, at most 1 (a fraction: \"0.00015\" is 0.015 %)" :
      " of at most four decimals, at most 10000000000000";
    return refuse(node->source(), label + " must be 0 or a string holding a decimal" + bound);
  }
  out = written->get();
  return std::nullopt;
}

/**
 * @brief Whether an account number is written as the operator file takes it for an account and a product code (KIS's
 *   form, `builtin::Facts::account_and_product_`): eight digits, `-`, two digits.
 * @param text The number.
 * @return Whether it is.
 */
inline bool account_and_product_number(const std::string& text) {
  if (text.size() != 11 || text[8] != '-') {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (i != 8 && (text[i] < '0' || text[i] > '9')) {
      return false;
    }
  }
  return true;
}

/**
 * @brief Reads the run budget's keys of `[limits]`: `budget`, `[limits.fees]` (required with it, refused without it)
 *   and `[[limits.transfer]]` (each `id`, `amount`, `withdrawal`; only with a budget).
 * @param limits The `[limits]` table.
 * @param l Where they go.
 * @return The first refusal, or nothing.
 */
inline std::optional<Refusal> run_limits(const toml::table& limits, Limits& l) {
  if (limits.get("budget") != nullptr) {
    if (auto bad = amount_of(limits, "budget", "limits.budget", l.budget_)) {
      return bad;
    }
  }
  const auto* fees_node = limits.get("fees");
  if (l.budget_.empty()) {
    for (const auto* key : {"fees", "transfer"}) {
      if (const auto* node = limits.get(key)) {
        return refuse(
          node->source(), std::string("limits.") + key + " goes with limits.budget, the run's starting cash"
        );
      }
    }
    return std::nullopt;
  }
  if (fees_node == nullptr) {
    return refuse(
      limits.source(),
      "limits.budget needs [limits.fees]: commission_rate and commission_minimum, and institution_rate and "
      "sell_tax_rate where the broker charges them (write 0 where it charges none)"
    );
  }
  const auto* fees = fees_node->as_table();
  if (fees == nullptr) {
    return refuse(fees_node->source(), "limits.fees must be a table, not " + type_name(*fees_node));
  }
  if (
    auto bad =
      only_keys(*fees, "limits.fees", {"commission_minimum", "commission_rate", "institution_rate", "sell_tax_rate"})
  ) {
    return bad;
  }
  Fees f;
  for (const auto* key : {"commission_rate", "commission_minimum"}) {
    if (fees->get(key) == nullptr) {
      return refuse(fees->source(), std::string("[limits.fees] needs ") + key + " (0 where the broker charges none)");
    }
  }
  if (auto bad = fee_of(*fees, "commission_rate", "limits.fees.commission_rate", true, f.commission_rate_)) {
    return bad;
  }
  if (auto bad = fee_of(*fees, "commission_minimum", "limits.fees.commission_minimum", false, f.commission_minimum_)) {
    return bad;
  }
  if (fees->get("institution_rate") != nullptr) {
    if (auto bad = fee_of(*fees, "institution_rate", "limits.fees.institution_rate", true, f.institution_rate_)) {
      return bad;
    }
  }
  if (fees->get("sell_tax_rate") != nullptr) {
    if (auto bad = fee_of(*fees, "sell_tax_rate", "limits.fees.sell_tax_rate", true, f.sell_tax_rate_)) {
      return bad;
    }
  }
  l.fees_ = std::move(f);
  const auto* transfers = limits.get("transfer");
  if (transfers == nullptr) {
    return std::nullopt;
  }
  const auto* array = transfers->as_array();
  if (array == nullptr || !array->is_array_of_tables()) {
    return refuse(transfers->source(), "limits.transfer is written as [[limits.transfer]] tables");
  }
  if (array->size() > 100) {
    return refuse(transfers->source(), "limits.transfer lists at most 100 transfers");
  }
  for (const auto& element : *array) {
    const auto& table = *element.as_table();
    if (auto bad = only_keys(table, "limits.transfer", {"amount", "id", "withdrawal"})) {
      return bad;
    }
    Transfer t;
    std::optional<std::string> id;
    if (auto bad = string_of(table, "id", "limits.transfer.id", id)) {
      return bad;
    }
    if (
      !id || id->empty() || id->size() > 64 ||
      id->find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos
    ) {
      return refuse(table.source(), "a transfer needs an id of 1 to 64 letters, digits, '_' or '-'");
    }
    for (const auto& other : l.transfers_) {
      if (other.id_ == *id) {
        return refuse(table.source(), "limits.transfer lists the id " + *id + " twice");
      }
    }
    t.id_ = *id;
    if (table.get("amount") == nullptr) {
      return refuse(table.source(), "a transfer needs an amount");
    }
    if (auto bad = amount_of(table, "amount", "limits.transfer.amount", t.amount_)) {
      return bad;
    }
    if (const auto* withdrawal = table.get("withdrawal")) {
      const auto* flag = withdrawal->as_boolean();
      if (flag == nullptr) {
        return refuse(withdrawal->source(), "limits.transfer.withdrawal must be true or false");
      }
      t.withdrawal_ = flag->get();
    }
    l.transfers_.push_back(std::move(t));
  }
  return std::nullopt;
}

/**
 * @brief Reads a position limit on a broker that takes fractions: an integer, or a string holding a decimal.
 * @param table `limits.position`.
 * @param symbol The symbol.
 * @param cap Set to the limit, in parts of `FRACTION_PARTS`.
 * @return The refusal, or nothing.
 */
inline std::optional<Refusal> fractional_position(
  const toml::table& table, const std::string& symbol, std::int64_t& cap
) {
  const auto name = "limits.position." + symbol;
  const auto* node = table.get(symbol);
  if (node->is_integer()) {
    auto bad = integer_in(table, symbol.c_str(), name.c_str(), 0, MAX_SHARES, cap);
    cap *= FRACTION_PARTS;
    return bad;
  }
  const auto* written = node->as_string();
  if (written == nullptr) {
    return refuse(node->source(), name + " must be an integer, or a string holding a decimal, not " + type_name(*node));
  }
  const auto parts = parse_fraction(written->get());
  if (!parts || *parts > MAX_SHARES * FRACTION_PARTS) {
    return refuse(
      node->source(),
      name + " must be a decimal from 0 to " + std::to_string(MAX_SHARES) + " with at most nine decimals"
    );
  }
  cap = *parts;
  return std::nullopt;
}

/**
 * @brief Checks a parsed operator's file against every rule and builds the config.
 * @tparam QUANTITIES Which quantities `limits.position` may state.
 * @param root The parsed file.
 * @param config Where the config goes; its path and directory are already set.
 * @return The first refusal, or nothing.
 */
template <Quantities QUANTITIES>
std::optional<Refusal> validate(const toml::table& root, OperatorConfig& config) {
  if (const auto* node = root.get("paper")) {
    // The account an earlier cmdatl called paper is the mock account.
    return refuse(node->source(), "[paper] is now [mock]: the operator renames the table");
  }
  if (auto bad = only_keys(root, "", {"account", "atlbroker", "atlc", "limits", "mock"})) {
    return bad;
  }
  std::optional<std::string> text;
  const std::pair<const char*, std::string*> tools[] = {{"atlc", &config.atlc_}, {"atlbroker", &config.atlbroker_}};
  for (const auto& [key, out] : tools) {
    text = std::nullopt;
    if (auto bad = string_of(root, key, key, text)) {
      return bad;
    }
    if (text) {
      if (text->empty()) {
        return refuse(root.get(key)->source(), std::string(key) + " must name a file");
      }
      *out = resolved(*text, config.dir_);
    }
  }

  const toml::table* account = nullptr;
  if (auto bad = table_of(root, "account", account)) {
    return bad;
  }
  if (auto bad = only_keys(*account, "account", {"broker", "env", "number", "adapter", "options"})) {
    return bad;
  }
  const auto* broker = account->get("broker");
  if (broker == nullptr) {
    return refuse(account->source(), "[account] needs broker = \"mock\"");
  }
  if (broker->as_string() == nullptr) {
    return refuse(broker->source(), "account.broker must be a string, not " + type_name(*broker));
  }
  config.broker_ = broker->as_string()->get();
  if (config.broker_ == "paper") {
    return refuse(broker->source(), "broker = \"paper\" is now broker = \"mock\", with a [mock] table");
  }
  const auto* built_in = builtin::from_word(config.broker_);
  if (built_in != nullptr && !built_in->account_) {
    return refuse(
      broker->source(),
      "the broker " + config.broker_ + " is not supported in this version; broker = " + builtin::account_words() +
        " or \"mock\" is",
      "unsupported.broker"
    );
  }
  if (config.broker_ != "mock" && built_in == nullptr && !user_broker_name(config.broker_)) {
    return refuse(
      broker->source(),
      "account.broker must be " + builtin::account_words() + ", \"mock\" or a broker folder's name, not \"" +
        config.broker_ + "\""
    );
  }
  text = std::nullopt;
  if (auto bad = string_of(*account, "adapter", "account.adapter", text)) {
    return bad;
  }
  const bool folder = config.broker_ != "mock" && built_in == nullptr;
  if (folder && (!text || text->empty())) {
    return refuse(
      text ? account->get("adapter")->source() : account->source(),
      "[account] needs adapter = \"PATH\", the path of the broker folder " + config.broker_ + " (relative to this file)"
    );
  }
  if (!folder && text) {
    return refuse(
      account->get("adapter")->source(),
      "account.adapter names a broker folder, and " + config.broker_ + " is built in: remove it"
    );
  }
  if (text) {
    // As written, never simplified: the folder's checks see every directory on the way to it.
    config.adapter_ = (std::filesystem::path(config.dir_) / *text).string();
    config.adapter_at_ = account->get("adapter")->source().begin;
  }
  if (const auto* node = account->get("options")) {
    if (!folder) {
      return refuse(
        node->source(), "account.options are a broker folder's, and " + config.broker_ + " is built in: remove them"
      );
    }
    if (node->as_table() == nullptr) {
      return refuse(node->source(), "account.options must be a table, not " + type_name(*node));
    }
    for (const auto& [key, value] : *node->as_table()) {
      options::Given given{std::string(key.str()), {}, value.source().begin};
      if (!options::from_node(value, given.value_)) {
        return refuse(
          value.source(),
          "account.options." + given.name_ + " must be a string, an integer, a number or a boolean, not " +
            type_name(value)
        );
      }
      config.options_.push_back(std::move(given));
    }
  }
  text = std::nullopt;
  if (auto bad = string_of(*account, "env", "account.env", text)) {
    return bad;
  }
  if (config.broker_ == "mock") {
    if (text && *text != "mock") {
      return refuse(
        account->get("env")->source(),
        "account.env must be \"mock\" with the mock broker (demo and real come with the brokers that have them)"
      );
    }
    config.env_ = "mock";
  } else {
    // Demo unless real is written out: the library chooses the host from this alone.
    if (text && *text != "demo" && *text != "real") {
      return refuse(account->get("env")->source(), "account.env must be \"demo\" or \"real\", not \"" + *text + "\"");
    }
    config.env_ = text.value_or("demo");
  }
  text = std::nullopt;
  if (auto bad = string_of(*account, "number", "account.number", text)) {
    return bad;
  }
  if (!text && config.broker_ != "mock") {
    // The login names the account: one login per broker and environment, so the number is a pin, not a need.
    config.number_.clear();
  } else if (!text) {
    return refuse(account->source(), "[account] needs number, the account's number");
  }
  if (text) {
    if (!account_number_text(*text)) {
      return refuse(account->get("number")->source(), "account.number must be 1 to 64 of letters, digits, '_' or '-'");
    }
    if (built_in != nullptr && built_in->account_and_product_ && !account_and_product_number(*text)) {
      return refuse(
        account->get("number")->source(),
        "account.number for " + std::string(built_in->short_) +
          " is the eight-digit account and the two-digit product code, as \"12345678-01\""
      );
    }
    config.number_ = *text;
  }

  const toml::table* limits = nullptr;
  if (auto bad = table_of(root, "limits", limits)) {
    return bad;
  }
  if (
    auto bad = only_keys(
      *limits, "limits",
      {"budget", "collar", "daily_orders", "fees", "order_type", "order_value", "phases", "plan_ttl", "portfolio_age",
        "position", "symbols", "transfer"}
    )
  ) {
    return bad;
  }
  auto& l = config.limits_;
  const auto* symbols = limits->get("symbols");
  if (symbols == nullptr) {
    return refuse(limits->source(), "[limits] needs symbols, the symbols that may be traded");
  }
  if (symbols->as_array() == nullptr) {
    return refuse(symbols->source(), "limits.symbols must be an array of strings, not " + type_name(*symbols));
  }
  const auto& symbol_array = *symbols->as_array();
  if (symbol_array.empty() || symbol_array.size() > 50) {
    return refuse(symbols->source(), "limits.symbols must list 1 to 50 symbols");
  }
  for (const auto& element : symbol_array) {
    const auto* symbol = element.as_string();
    if (symbol == nullptr) {
      return refuse(element.source(), "limits.symbols must hold strings, not " + type_name(element));
    }
    if (!valid_symbol(symbol->get())) {
      return refuse(element.source(), "a symbol is 1 to 32 of letters, digits, '.', '_' or '-'");
    }
    if (std::find(l.symbols_.begin(), l.symbols_.end(), symbol->get()) != l.symbols_.end()) {
      return refuse(element.source(), "limits.symbols lists " + symbol->get() + " twice");
    }
    l.symbols_.push_back(symbol->get());
  }
  const auto* position = limits->get("position");
  if (position == nullptr) {
    return refuse(limits->source(), "[limits] needs position, the largest position of each symbol");
  }
  if (position->as_table() == nullptr) {
    return refuse(position->source(), "limits.position must be a table of integers, not " + type_name(*position));
  }
  for (const auto& entry : *position->as_table()) {
    const auto symbol = std::string(entry.first.str());
    if (!config.allows(symbol)) {
      return refuse(entry.first.source(), "limits.position names " + symbol + ", which limits.symbols does not list");
    }
    std::int64_t cap = 0;
    if constexpr (QUANTITIES != Quantities::WHOLE) {
      if (QUANTITIES == Quantities::FRACTIONAL || builtin::takes_fractions(config.broker_)) {
        if (auto bad = fractional_position(*position->as_table(), symbol, cap)) {
          return bad;
        }
        l.position_[symbol] = cap;
        continue;
      }
    }
    if (auto bad = integer_in(*position->as_table(), symbol.c_str(), "limits.position." + symbol, 0, MAX_SHARES, cap)) {
      return bad;
    }
    l.position_[symbol] = cap;
  }
  for (const auto& symbol : l.symbols_) {
    if (l.position_.count(symbol) == 0) {
      return refuse(position->source(), "limits.position has no entry for " + symbol + ": every symbol needs one");
    }
  }
  const auto* order_value = limits->get("order_value");
  if (order_value == nullptr) {
    return refuse(
      limits->source(),
      "[limits] needs order_value, the largest value of one order in " +
        std::string(builtin::market_row(builtin::account_market_word(config.broker_)).currency_)
    );
  }
  if (const auto* whole = order_value->as_integer()) {
    if (whole->get() <= 0 || whole->get() > 10000000000000LL) {
      return refuse(order_value->source(), "limits.order_value must be above 0 and at most 10000000000000");
    }
    l.order_value_ = std::to_string(whole->get());
  } else if (const auto* written = order_value->as_string()) {
    if (!order_value_text(written->get())) {
      return refuse(
        order_value->source(),
        "limits.order_value must be a decimal above 0 and at most 10000000000000, with at most four decimals"
      );
    }
    l.order_value_ = written->get();
  } else {
    return refuse(
      order_value->source(),
      "limits.order_value must be an integer, or a string holding a decimal, not " + type_name(*order_value)
    );
  }
  const auto* daily = limits->get("daily_orders");
  if (daily == nullptr) {
    return refuse(
      limits->source(),
      "[limits] needs daily_orders, the most placements per " +
        std::string(builtin::market_row(builtin::account_market_word(config.broker_)).day_)
    );
  }
  if (auto bad = integer_in(*limits, "daily_orders", "limits.daily_orders", 0, 10000, l.daily_orders_)) {
    return bad;
  }
  text = std::nullopt;
  if (auto bad = string_of(*limits, "order_type", "limits.order_type", text)) {
    return bad;
  }
  if (text && *text != "limit") {
    return refuse(limits->get("order_type")->source(), "limits.order_type must be \"limit\"");
  }
  if (const auto* collar = limits->get("collar")) {
    const auto* value = collar->as_floating_point();
    if (value == nullptr) {
      return refuse(
        collar->source(),
        "limits.collar must be a float such as 0.05, not " + type_name(*collar) +
          (collar->is_integer() ? " (write it with a decimal point)" : "")
      );
    }
    if (!(value->get() > 0) || !(value->get() <= 0.30)) {
      return refuse(collar->source(), "limits.collar must be above 0 and at most 0.30");
    }
    l.collar_ = value->get();
  }
  if (const auto* phases = limits->get("phases")) {
    const auto* array = phases->as_array();
    if (array == nullptr) {
      return refuse(phases->source(), "limits.phases must be an array of strings, not " + type_name(*phases));
    }
    if (array->empty()) {
      return refuse(phases->source(), "limits.phases must list at least one phase");
    }
    l.phases_.clear();
    for (const auto& element : *array) {
      const auto* phase = element.as_string();
      if (phase == nullptr) {
        return refuse(element.source(), "limits.phases must hold strings, not " + type_name(element));
      }
      const auto& name = phase->get();
      if (name != "pre_open" && name != "open" && name != "post_close") {
        return refuse(element.source(), "a phase orders may go out in is pre_open, open or post_close, not " + name);
      }
      if (std::find(l.phases_.begin(), l.phases_.end(), name) != l.phases_.end()) {
        return refuse(element.source(), "limits.phases lists " + name + " twice");
      }
      l.phases_.push_back(name);
    }
  }
  if (auto bad = integer_in(*limits, "plan_ttl", "limits.plan_ttl", 1, 3600, l.plan_ttl_)) {
    return bad;
  }
  if (auto bad = integer_in(*limits, "portfolio_age", "limits.portfolio_age", 1, 86400, l.portfolio_age_)) {
    return bad;
  }
  if (auto bad = run_limits(*limits, l)) {
    return bad;
  }

  if (config.broker_ != "mock") {
    // A broker's account has its own market: a [mock] table would only mislead.
    if (const auto* node = root.get("mock")) {
      return refuse(node->source(), "[mock] describes the mock market; a " + config.broker_ + " account has none");
    }
    return std::nullopt;
  }
  const toml::table* mock = nullptr;
  if (auto bad = table_of(root, "mock", mock)) {
    return bad;
  }
  if (auto bad = only_keys(*mock, "mock", {"bars", "cash", "start"})) {
    return bad;
  }
  auto& p = config.paper_;
  text = std::nullopt;
  if (auto bad = string_of(*mock, "bars", "mock.bars", text)) {
    return bad;
  }
  if (!text || text->empty()) {
    return refuse(mock->source(), "[mock] needs bars, the CSV of daily bars");
  }
  p.bars_ = resolved(*text, config.dir_);
  if (mock->get("cash") == nullptr) {
    return refuse(mock->source(), "[mock] needs cash, the opening cash in KRW");
  }
  if (auto bad = integer_in(*mock, "cash", "mock.cash", 1, 10000000000000LL, p.cash_)) {
    return bad;
  }
  const auto* start = mock->get("start");
  if (start == nullptr) {
    return refuse(mock->source(), "[mock] needs start, the first instant (\"YYYY-MM-DDTHH:MM\", KST)");
  }
  if (start->is_date_time() || start->is_date() || start->is_time()) {
    return refuse(start->source(), "mock.start is written as a string, such as start = \"2024-03-25T09:30\"");
  }
  if (start->as_string() == nullptr) {
    return refuse(start->source(), "mock.start must be a string, not " + type_name(*start));
  }
  const auto at = parse_kst(start->as_string()->get());
  if (!at) {
    return refuse(
      start->source(), "mock.start must be a real KST instant written YYYY-MM-DDTHH:MM, from 1990-01-01 to 2100-12-31"
    );
  }
  p.start_ = start->as_string()->get();
  p.start_at_ = *at;
  return std::nullopt;
}

} // namespace config_detail

/**
 * @brief Reads the operator's file named by `CMDATL_CONFIG`, once: opened without blocking on a FIFO, checked through
 *   its descriptor (a regular file of at most 64 KiB), read through the same descriptor, bounded in nesting, parsed
 *   by toml++ and checked.
 * @tparam QUANTITIES Which quantities `limits.position` may state.
 * @return The snapshot.
 */
template <Quantities QUANTITIES = Quantities::BY_BROKER>
ConfigSnapshot load_operator_config() {
  ConfigSnapshot snapshot;
  const char* named = std::getenv("CMDATL_CONFIG");
  if (named == nullptr || *named == '\0') {
    snapshot.state_ = ConfigSnapshot::State::UNSET;
    snapshot.error_ = {"config.missing", "CMDATL_CONFIG is not set: it names the operator's file", 0, 0};
    return snapshot;
  }
  snapshot.path_ = named;
  const auto invalid = [&snapshot](std::string message, std::uint32_t line = 0, std::uint32_t column = 0) {
    snapshot.state_ = ConfigSnapshot::State::INVALID;
    snapshot.error_ = {"config.invalid", std::move(message), line, column};
    return snapshot;
  };
  std::string text;
  const auto read = read_whole(snapshot.path_, MAX_CONFIG_BYTES, text);
  if (read.error_ == ENOENT || read.error_ == ENOTDIR) {
    snapshot.state_ = ConfigSnapshot::State::MISSING;
    snapshot.error_ = {"config.missing", "CMDATL_CONFIG names " + snapshot.path_ + ", which does not exist", 0, 0};
    return snapshot;
  }
  if (read.status_ != FileRead::Status::OK) {
    return invalid("the operator's file " + snapshot.path_ + " was not read: " + read.text(MAX_CONFIG_BYTES));
  }
  OperatorConfig config;
  std::error_code ec;
  const auto absolute = std::filesystem::absolute(snapshot.path_, ec);
  config.path_ = (ec ? std::filesystem::path(snapshot.path_) : absolute).lexically_normal().string();
  config.dir_ = std::filesystem::path(config.path_).parent_path().string();
  if (auto deep = config_detail::nesting_refusal(text)) {
    return invalid(
      "the operator's file " + snapshot.path_ + " is not TOML this version reads: " + deep->message_, deep->at_.line,
      deep->at_.column
    );
  }
  if (auto foreign = config_detail::non_ascii_refusal(text)) {
    return invalid(
      "the operator's file " + snapshot.path_ + " is not valid TOML: " + foreign->message_, foreign->at_.line,
      foreign->at_.column
    );
  }
  toml::table root;
  try {
    // Without a source path: toml++ copies one into a shared string in a constructor marked noexcept, so an
    // allocation failing there would end the process; the messages here name the file themselves.
    root = toml::parse(std::string_view(text));
  } catch (const TomlInvariant& error) {
    return invalid("the operator's file " + snapshot.path_ + " is not TOML this version reads (" + error.what() + ")");
  } catch (const toml::parse_error& error) {
    return invalid(
      "the operator's file " + snapshot.path_ + " is not valid TOML: " + std::string(error.description()),
      error.source().begin.line, error.source().begin.column
    );
  }
  if (auto refusal = config_detail::validate<QUANTITIES>(root, config)) {
    snapshot.state_ = ConfigSnapshot::State::INVALID;
    snapshot.error_ = {
      refusal->code_,
      "the operator's file " + snapshot.path_ + ": " + refusal->message_,
      refusal->at_.line,
      refusal->at_.column,
    };
    return snapshot;
  }
  snapshot.state_ = ConfigSnapshot::State::OK;
  snapshot.config_ = std::move(config);
  return snapshot;
}

/**
 * @brief The reply for an operator's file that was not read: its code, with the file, the line and the column.
 * @param snapshot The snapshot, not `OK`.
 * @return The reply (exit 1).
 */
inline Reply config_reply(const ConfigSnapshot& snapshot) {
  const auto& error = snapshot.error_;
  std::string next = "the operator fixes their file; cmdatl env shows what was read";
  if (error.code_ == "config.missing") {
    next = "the operator sets CMDATL_CONFIG to their file";
  } else if (error.code_ == "unsupported.broker") {
    next = "this version trades the mock broker only";
  }
  auto reply = error_reply(Exit::FAILED, error.code_, error.message_, next);
  auto& object = reply.body_["error"].as_object();
  object["file"] = snapshot.path_.empty() ? json::value(nullptr) : json::value(snapshot.path_);
  object["line"] = error.line_ == 0 ? json::value(nullptr) : json::value(error.line_);
  object["column"] = error.column_ == 0 ? json::value(nullptr) : json::value(error.column_);
  return reply;
}

/**
 * @brief The root of every account's state: `cmdatl` in `XDG_STATE_HOME` or `~/.local/state`, or `cmdatl/state` in
 *   `XDG_STATE_HOME` or `LOCALAPPDATA` on Windows (`network::user_folder`).
 * @return The root, or nothing.
 */
inline std::optional<std::string> state_root() {
  return algotradelib::network::user_folder("XDG_STATE_HOME", STATE_BELOW_HOME, STATE_FOLDER);
}

/**
 * @brief The account's state directory: `<root>/accounts/<broker>-<env>-<number>`.
 * @param config The operator's file.
 * @return The directory, or nothing when there is no state root.
 */
inline std::optional<std::string> account_dir(const OperatorConfig& config) {
  const auto root = state_root();
  if (!root) {
    return std::nullopt;
  }
  return (std::filesystem::path(*root) / "accounts" / config.account_name()).string();
}

/**
 * @brief A run's directory: `<root>/runs/<broker>-<env>-<number>/<run id>`, beside `accounts/`, never inside an
 *   account's directory, so a run's files never change how an account's state is classified.
 * @param config The operator's file.
 * @param run The run's id.
 * @return The directory, or nothing when there is no state root.
 */
inline std::optional<std::string> run_dir(const OperatorConfig& config, const std::string& run) {
  const auto root = state_root();
  if (!root) {
    return std::nullopt;
  }
  return (std::filesystem::path(*root) / "runs" / config.account_name() / run).string();
}

} // namespace cmdatl
