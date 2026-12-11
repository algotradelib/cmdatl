#pragma once

// What a run's driver and `run` both read: the run id's grammar, atlc's arguments, and the market settings a run
// refuses.

#include "./builtins.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cmdatl {

/**
 * @brief Whether a text is a run id: `r` and 12 lowercase hex digits.
 * @param text The text.
 * @return Whether it is.
 */
inline bool valid_run_id(const std::string& text) {
  return text.size() == 13 && text[0] == 'r' && std::all_of(text.begin() + 1, text.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

/**
 * @brief Whether a text can name an account: 1 to 64 letters, digits, `_` or `-`, so it is one safe path component (the
 *   account's directory) and one field of the journal's scope.
 * @param text The text.
 * @return Whether it can.
 */
inline bool account_number_text(const std::string& text) {
  return !text.empty() && text.size() <= 64 && std::all_of(text.begin(), text.end(), [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}

/**
 * @brief Whether a text can be an account name the operator chooses: 1 to 64 lowercase letters, digits, `_` or `-`, so
 *   two accepted names never share a directory on a case-insensitive disk.
 * @param text The text.
 * @return Whether it can.
 */
inline bool account_name_text(const std::string& text) {
  return !text.empty() && text.size() <= 64 && std::all_of(text.begin(), text.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}

/**
 * @brief Whether a text has a broker folder's name's form: a lowercase letter, then at most 31 lowercase letters, digits
 *   or `-`.
 * @param name The name.
 * @return Whether it has.
 */
inline bool broker_name_text(const std::string& name) {
  return !name.empty() && name.size() <= 32 && name[0] >= 'a' && name[0] <= 'z' &&
    std::all_of(name.begin(), name.end(), [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
}

/**
 * @brief Whether a name can be a broker folder's (what its login is stored under): of that form, and not a name cmdatl
 *   itself gives a meaning (`mock`, `paper`, the bar sources `csv`, `wide`, `store` and `stdin`, the built-in brokers'
 *   words `kis`, `kiwoom` and `toss`, and their store partitions such as `kis-krx`, which a folder would write into).
 * @param name The name.
 * @return Whether it can.
 */
inline bool user_broker_name(const std::string& name) {
  static const std::vector<std::string> reserved{"mock", "paper", "csv", "wide", "store", "stdin"};
  const bool built_in = std::any_of(builtin::FACTS.begin(), builtin::FACTS.end(), [&name](const builtin::Facts& facts) {
    return name == facts.word_ || name == facts.store_source_;
  });
  return broker_name_text(name) && !built_in && std::find(reserved.begin(), reserved.end(), name) == reserved.end();
}

/**
 * @brief Whether `auth status` and `auth logout` take a login's broker name: a folder's, or a built-in's store partition
 *   (`kis-krx`), reserved after a folder's login could be stored under it, so such a login stays listed and removable.
 * @param name The name.
 * @return Whether they take it.
 */
inline bool listed_broker_name(const std::string& name) {
  return user_broker_name(name) ||
    std::any_of(builtin::FACTS.begin(), builtin::FACTS.end(), [&name](const builtin::Facts& facts) {
      return name == facts.store_source_ && name != facts.word_;
    });
}

/**
 * @brief The last value of an atlc argument.
 * @param args atlc's arguments.
 * @param key The key.
 * @return Its value, if given.
 */
inline std::optional<std::string> atlc_value(const std::vector<std::string>& args, const std::string& key) {
  std::optional<std::string> found;
  for (const auto& arg : args) {
    if (arg.size() > key.size() && arg.compare(0, key.size(), key) == 0 && arg[key.size()] == '=') {
      found = arg.substr(key.size() + 1);
    }
  }
  return found;
}

/** @brief Why a run refuses a program with session handlers: one wording for `run` and the driver. */
inline constexpr const char* SESSION_UNSUPPORTED =
  "the program has on_open/on_close, and a run does not dispatch them: a daily bar covers the whole session, and an "
  "intraday bar can arrive after the phase in which it began has ended";

/** @brief What to do with a program with session handlers. */
inline constexpr const char* SESSION_UNSUPPORTED_NEXT =
  "run it with cmdatl strategy backtest (intraday bars, or bars.open_point on daily ones); a run takes programs "
  "without on_open/on_close";

/** @brief Why a run on a broker that states no buying power does not start: one wording for `run` and the driver. */
inline constexpr const char* NO_BUYING_POWER_RUN =
  "the broker states no buying power and the operator file writes no limits.budget, so a run cannot start; nothing "
  "was sent to the broker";

/** @brief What to do while a new run waits for the old run's open orders: one wording for events and replies. */
inline constexpr const char* RUN_CLOSING_NEXT =
  "the new run opens once the old run's open orders end: without --wait-open-orders each is cancelled once per "
  "process; an order the broker refused to cancel, or one waiting to be booked, holds it until the operator settles "
  "it (the broker's app, cmdatl order release)";

/** @brief What to do when a login is not the operator file's account: one wording for commands and runs. */
inline constexpr const char* ACCOUNT_MISMATCH_NEXT =
  "the operator fixes [account] in the operator file, or runs cmdatl auth login for this broker and environment again";

/** @brief What to do with a run budget and no run on the account. */
inline constexpr const char* NO_RUN_NEXT = "the operator starts a run on this account with cmdatl run";

/** @brief What to do on a broker that states no buying power. */
inline constexpr const char* NO_BUYING_POWER_RUN_NEXT =
  "the operator writes limits.budget and [limits.fees] to bound a run's buys; on a built-in broker's account cmdatl's "
  "order commands can sell meanwhile";

/** @brief What to do when a run's reads before its start stayed refused for the broker's request rate. */
inline constexpr const char* START_RATE_NEXT =
  "nothing was sent; the broker refused the reads for its request rate: start the run again in a minute";

/** @brief What to do when a run's reads before its start stayed refused for KIS's one access token a minute. */
inline constexpr const char* START_TOKEN_NEXT =
  "nothing was sent; KIS issues one access token a minute: start the run again in a minute, with no other program "
  "using the same KIS key";

/** @brief What to do when the broker asked a run's read before its start to wait longer than a minute. */
inline constexpr const char* START_LONG_WAIT_NEXT =
  "nothing was sent; the broker asked for a wait of more than a minute before reading again: start the run again "
  "after that wait";

/**
 * @brief Why a run spec's market settings are refused before anything is loaded, or nothing: the account's market, no
 *   store, no standard input, no short sales, no fill at a decided close, no open points.
 * @param args atlc's arguments.
 * @param account The account's market (`builtin::account_market_word`): `kr` for the mock, KIS and broker folders.
 * @return The key at fault and why, or nothing.
 */
inline std::optional<std::pair<std::string, std::string>> spec_refusal(
  const std::vector<std::string>& args, std::string_view account
) {
  const auto market = atlc_value(args, "replay.market");
  if (!market || *market != account) {
    return std::make_pair(
      std::string("replay.market"),
      "a run trades " + std::string(builtin::market_row(account).phrase_) +
        ", under the operator's limits: set [replay] market = \"" + std::string(account) + "\""
    );
  }
  if (atlc_value(args, "bars.source") == std::optional<std::string>("stdin")) {
    return std::make_pair(
      std::string("bars.source"),
      std::string("bars.source = \"stdin\" is an evaluation's key: use cmdatl strategy evaluate")
    );
  }
  if (atlc_value(args, "bars.store")) {
    return std::make_pair(std::string("bars.store"), std::string("a run reads files, not a store: give [bars] a file"));
  }
  if (atlc_value(args, "replay.shorts").value_or("false") == "true") {
    return std::make_pair(
      std::string("replay.shorts"), std::string("a run keeps the sellable check on: remove [replay] shorts")
    );
  }
  if (atlc_value(args, "replay.fill").value_or("next-open") != "next-open") {
    return std::make_pair(
      std::string("replay.fill"),
      std::string("a market-price rule prices a backtest's fills; a run's fills are the market's: remove [replay] fill")
    );
  }
  if (atlc_value(args, "replay.price_rule")) {
    return std::make_pair(
      std::string("replay.price_rule"),
      std::string(
        "a run's price grid is its market's (the mock's KRX table, a broker's reference data): remove [replay] "
        "price_rule"
      )
    );
  }
  if (atlc_value(args, "bars.open_point").value_or("false") == "true") {
    return std::make_pair(
      std::string("bars.open_point"),
      std::string("bars.open_point invents a bar a run never sees: remove [bars] open_point")
    );
  }
  return std::nullopt;
}

/**
 * @brief The intervals a run on a broker's account may trade: minutes to an hour, and a day (not a week or a month,
 *   which cannot be told finished while it is read).
 */
inline const std::vector<std::string> RUN_INTERVALS{"1m", "3m", "5m", "10m", "15m", "30m", "1h", "4h", "1d"};

/**
 * @brief Why a run on a broker's account refuses its spec's `bars.interval`, or nothing: the value (default `1d`) must
 *   be one the broker serves and one a run trades (`RUN_INTERVALS`).
 * @param args atlc's arguments.
 * @param served The intervals the broker's client serves, as `bars.interval` words.
 * @return The key and why, or nothing.
 */
inline std::optional<std::pair<std::string, std::string>> interval_refusal(
  const std::vector<std::string>& args, const std::vector<std::string>& served
) {
  const auto interval = atlc_value(args, "bars.interval").value_or("1d");
  std::string runs;
  for (const auto& one : RUN_INTERVALS) {
    if (std::find(served.begin(), served.end(), one) != served.end()) {
      runs += (runs.empty() ? "" : ", ") + one;
    }
  }
  const bool trades = std::find(RUN_INTERVALS.begin(), RUN_INTERVALS.end(), interval) != RUN_INTERVALS.end();
  if (trades && std::find(served.begin(), served.end(), interval) != served.end()) {
    return std::nullopt;
  }
  std::string offered = "a run on this account trades " + runs;
  if (runs.empty()) {
    offered = "this account's broker serves no interval a run trades";
  }
  return std::make_pair(
    std::string("bars.interval"),
    "bars.interval = \"" + interval + "\": " + offered + " (a week or a month cannot be told finished while it is read)"
  );
}

/**
 * @brief Why a run refuses a flow program or `build.trade_stream`, or nothing: the program's flow needs the key; the key
 *   needs a broker whose signed trade feed cmdatl supports (`builtin::Facts::trade_stream_`), one-minute bars, and no
 *   more symbols than the feed takes.
 * @param flow Whether the program reads `buy_volume` or `sell_volume`.
 * @param asked `build.trade_stream`.
 * @param facts The account's built-in broker, or null (the mock, a broker folder).
 * @param args atlc's arguments.
 * @return The key and why, or nothing.
 */
inline std::optional<std::pair<std::string, std::string>> flow_refusal(
  bool flow, bool asked, const builtin::Facts* facts, const std::vector<std::string>& args
) {
  if (!flow && !asked) {
    return std::nullopt;
  }
  if (!asked) {
    return std::make_pair(
      std::string("build.trade_stream"),
      std::string("the program reads buy_volume or sell_volume, which only a run with build.trade_stream = true gets")
    );
  }
  if (facts == nullptr || !facts->trade_stream_) {
    return std::make_pair(
      std::string("build.trade_stream"),
      std::string("this account's broker has no signed trade feed cmdatl supports yet, so a run gets no flow")
    );
  }
  const auto interval = atlc_value(args, "bars.interval").value_or("1d");
  if (interval != "1m") {
    return std::make_pair(
      std::string("bars.interval"),
      std::string("build.trade_stream sums trades into one-minute bars: set bars.interval = \"1m\"")
    );
  }
  const auto symbols = static_cast<std::size_t>(std::count_if(args.begin(), args.end(), [](const std::string& arg) {
    return arg.rfind("instrument.", 0) == 0;
  }));
  if (facts->trade_symbols_ != 0 && symbols > facts->trade_symbols_) {
    return std::make_pair(
      std::string("instruments"),
      std::to_string(symbols) + " symbols: the broker's trade feed takes at most " +
        std::to_string(facts->trade_symbols_) + " on one connection"
    );
  }
  return std::nullopt;
}

/**
 * @brief Why a run refuses a book-reading program or `build.depth_stream`, or nothing: the program's book fields need
 *   the key; the key needs a broker whose depth stream cmdatl supports (`builtin::Facts::depth_stream_`), symbols, no
 *   more than the stream takes, each one the stream accepts; a book-reading program needs intraday bars (the fields
 *   are undefined on daily ones). A run that only records may trade daily bars.
 * @param book Whether the program reads `bid_price`, `bid_quantity`, `ask_price` or `ask_quantity`.
 * @param asked `build.depth_stream`.
 * @param facts The account's built-in broker, or null (the mock, a broker folder).
 * @param args atlc's arguments.
 * @param accepts Whether the broker's depth stream takes a symbol, as the run subscribes it: a `bool`, or an
 *   `std::optional<bool>` that is empty when the installed library gives the stream no lane check, which refuses.
 * @return The key and why, or nothing.
 */
template <typename Accepts>
std::optional<std::pair<std::string, std::string>> book_refusal(
  bool book, bool asked, const builtin::Facts* facts, const std::vector<std::string>& args, Accepts&& accepts
) {
  if (!book && !asked) {
    return std::nullopt;
  }
  if (!asked) {
    return std::make_pair(
      std::string("build.depth_stream"),
      std::string(
        "the program reads bid_price, bid_quantity, ask_price or ask_quantity, which only a run with "
        "build.depth_stream = true gets"
      )
    );
  }
  if (facts == nullptr || !facts->depth_stream_) {
    return std::make_pair(
      std::string("build.depth_stream"),
      std::string("this account's broker has no depth stream cmdatl supports yet, so a run gets no book")
    );
  }
  if (book && atlc_value(args, "bars.interval").value_or("1d") == "1d") {
    return std::make_pair(
      std::string("bars.interval"),
      std::string("the book fields are undefined on daily bars: set bars.interval to minutes or an hour")
    );
  }
  std::vector<std::string> symbols;
  for (const auto& arg : args) {
    if (arg.rfind("instrument.", 0) == 0) {
      symbols.push_back(arg.substr(arg.find('=') + 1));
    }
  }
  if (symbols.empty()) {
    return std::make_pair(
      std::string("instruments"), std::string("build.depth_stream streams the books of the run's symbols: name them")
    );
  }
  if (symbols.size() > facts->depth_symbols_) {
    return std::make_pair(
      std::string("instruments"),
      std::to_string(symbols.size()) + " symbols: the broker's depth stream takes at most " +
        std::to_string(facts->depth_symbols_) + " on one connection"
    );
  }
  for (const auto& symbol : symbols) {
    const std::optional<bool> taken = accepts(symbol);
    if (!taken) {
      return std::make_pair(
        std::string("build.depth_stream"),
        std::string(
          "the installed algotradelib gives this broker's depth stream no check of its symbols (DepthStream::accepts), "
          "so the run cannot know the stream takes them: brew upgrade algotradelib"
        )
      );
    }
    if (!*taken) {
      return std::make_pair(std::string("instruments"), symbol + " is not a code the broker's depth stream takes");
    }
  }
  return std::nullopt;
}

} // namespace cmdatl
