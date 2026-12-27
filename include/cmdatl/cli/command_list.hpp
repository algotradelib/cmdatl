#pragma once

#include "../account/reads.hpp"
#include "../auth/login.hpp"
#include "../core/home.hpp"
#include "../core/table.hpp"
#include "../orders/orders.hpp"
#include "../strategy/atlbroker.hpp"
#include "../strategy/backtest.hpp"
#include "../strategy/cache.hpp"
#include "../strategy/evaluate.hpp"
#include "../strategy/runs.hpp"
#include "../strategy/strategy.hpp"
#include "./describe.hpp"
#include "./environment.hpp"
#include "./guide.hpp"

#include <sstream>
#include <string>
#include <vector>

namespace cmdatl {

/** @brief The exit codes of a command that sends nothing. */
inline const std::vector<Exit> READ_EXITS{Exit::OK, Exit::FAILED, Exit::USAGE};
/** @brief The exit codes of a command that may send, or that plans or reconciles what was sent. */
inline const std::vector<Exit> SEND_EXITS{Exit::OK, Exit::FAILED, Exit::USAGE, Exit::REFUSED, Exit::UNKNOWN};
/** @brief The exit codes of a command that runs atlc and a driver on a program, and stops them on SIGINT or SIGTERM. */
inline const std::vector<Exit> PROGRAM_EXITS{Exit::OK, Exit::FAILED, Exit::USAGE, Exit::PROGRAM, Exit::INTERRUPTED};

/**
 * @brief Every command, in the order `cmdatl --help` lists them.
 *
 * Each command is defined once, here; the parser, the help and the schema are built from this list, so renaming
 * or reshaping a command is one entry (keep the old path with `alias` while the interface is experimental).
 *
 * @return The commands.
 */
inline std::vector<Command> command_list() {
  std::vector<Command> list;
  const auto add = [&list](Command& command) {
    if (command.exits_.empty()) {
      command.exits_ = command.may_send_ ? SEND_EXITS : READ_EXITS;
    }
    if (command.available_ && command.path_.size() == 2 && command.path_[0] == "order" && command.path_[1] != "list") {
      for (const auto& code : order_error_codes()) {
        command.error(code);
      }
    }
    list.push_back(command);
  };

  // clang-format off: clang-format would hang each chain under `make_command` (column 6); kept on 2-space steps.
  add(make_command({"status"}, "Read", "clock, phase, readiness, positions, cash, owed and working orders, quotes")
    .example("cmdatl status")
    .example("cmdatl status --fields now,orders_accepted_now,not_accepted")
    .returns("now", "the account's time, KST with its offset")
    .returns("phase", "the market phase: pre_open, open, post_close, closed or unknown")
    .returns("armed", "whether the operator's armed file exists")
    .returns("orders_accepted_now", "whether the preliminary gates of a placement pass now (a place still checks more)")
    .returns("not_accepted", "the gates that fail, in a fixed order; empty exactly when orders_accepted_now")
    .returns("orders_left_today", "placements the operator still allows today; null when the journal is damaged")
    .returns("positions", "holdings: symbol, quantity, sellable, average_price, last_price, market_value, currency")
    .returns(
      "cash", "the mock market's cash after every fill, before what resting buys reserve; null on a broker's account"
    )
    .returns("buying_power", "the broker's buying power; null where the broker states none")
    .returns(
      "run_budget",
      "with limits.budget, the account's run: id (null without one), opened, and when not open refused (no_run, "
      "currency), detail and next; else null"
    )
    .returns(
      "run_cash", "with limits.budget, the run's cash as its journal books it; null where unknown, or without a budget"
    )
    .returns("run_holding", "with limits.budget, the run's own shares by symbol (null where unknown); else null")
    .returns("owed", "orders the journal still waits on")
    .returns("orders", "working orders")
    .returns("quotes", "each allowed symbol, as quote's rows")
    .returns("data_end", "the last session's close in the mock data; null on a broker's account")
    .returns("capabilities", "what the account's broker offers")
    .returns(
      "assumed", "what cmdatl assumes where the broker does not say: trading_day_from_bars, holdings_valuation_only"
    )
    .returns("state_dir", "the account's state directory")
    .on_broker()
    .on_account(AccountKind::STATUS));
  add(make_command({"account"}, "Read", "positions, cash, buying power, owed orders, orders left today")
    .example("cmdatl account")
    .example("cmdatl account --value cash")
    .example("cmdatl account --symbol 005930 --fields positions.quantity")
    .option("symbol", "SYMBOL", "only this instrument's rows")
    .returns("now", "the account's time, KST with its offset")
    .returns("positions", "holdings: symbol, quantity, sellable, average_price, last_price, market_value, currency")
    .returns(
      "cash", "the mock market's cash after every fill, before what resting buys reserve; null on a broker's account"
    )
    .returns("buying_power", "the broker's buying power; null where the broker states none")
    .returns(
      "run_budget",
      "with limits.budget, the account's run: id (null without one), opened, and when not open refused (no_run, "
      "currency), detail and next; else null"
    )
    .returns(
      "run_cash", "with limits.budget, the run's cash as its journal books it; null where unknown, or without a budget"
    )
    .returns("run_holding", "with limits.budget, the run's own shares by symbol (null where unknown); else null")
    .returns(
      "owed",
      "orders the journal still waits on: symbol, side, quantity, journal_id, state, order_id, broker_status, next"
    )
    .returns("orders_left_today", "placements the operator still allows today; null when the journal is damaged")
    .error("usage.bad_value")
    .on_broker()
    .on_account(AccountKind::ACCOUNT, check_symbols));
  add(make_command({"quote"}, "Read", "last price, the price band if any, and whether orders are accepted now")
    .example("cmdatl quote 005930 000660")
    .arg("SYMBOL", "an instrument", true, true)
    .returns("now", "the account's time, KST with its offset")
    .returns("phase", "the market phase")
    .returns(
      "quotes",
      "one per symbol: symbol, last_price, currency, upper_limit, lower_limit, symbol_allowed, orders_accepted_now, "
      "not_accepted"
    )
    .error("quote.no_data")
    .error("usage.bad_value")
    .on_broker()
    .on_account(AccountKind::QUOTE, check_symbols));
  add(
    make_command(
      {"env"}, "Read", "configuration: cmdatl, algotradelib, atlc, atlbroker, the operator's file (no secrets)"
    )
    .example("cmdatl env")
    .example("cmdatl env --value atlc.ok")
    .returns("cmdatl", "cmdatl's version")
    .returns("algotradelib", "the library's version")
    .returns("atlc", "requested, path, source, version, minimum, ok, and error when the operator's file was not read")
    .returns("atlbroker", "the same fields for atlbroker, which reads a broker's spec")
    .returns("config", "the operator's file: path, exists, state (unset, missing, invalid, ok), and error")
    .returns("account", "broker, env and number, or null")
    .returns(
      "limits",
      "every limit, defaults filled (the collar as a decimal string), the run budget and its fees (null without one) "
      "and the transfers, or null"
    )
    .returns("armed", "the armed file: path, exists")
    .returns("state_dir", "the account's state directory")
    .returns("owner", "who last held the account, or null")
    .returns("capabilities", "what the account's broker offers")
    .returns("mock", "the mock market: bars, start, cash, costs (commission, sell tax, slippage ticks: all zero)")
    .returns("schema_version", "the version of cmdatl schema's format")
    .returns("modes", "the trading modes this build offers")
    .runs([](const Invocation&, const Table&, Output&) {
      return env_reply();
    }));

  add(make_command({"auth", "login"}, "Broker logins", "keep a broker's key and secret in the system's credential store")
    .example("cmdatl auth login")
    .example("cmdatl auth login --broker kis --env demo")
    .example("cmdatl auth login --broker toss --with-secret --force")
    .example("cmdatl auth login --broker eodhd --adapter adapters/eodhd")
    .describe(
      "Asks on a terminal for what is not given: the broker, demo or real (for a broker with a demo), and the\n"
      "broker's fields (KIS: app key, app secret, account number, product code, and an HTS ID for the order\n"
      "stream, which Enter leaves out; Kiwoom: app key, secret key;\n"
      "Toss: client id, client secret; Alpaca: API key ID, secret key; Upbit: access key, secret key;\n"
      "Binance (demo is its testnet): API key, the base64 line of its Ed25519 private key; its full PEM goes\n"
      "through --with-secret or a login variable), secrets without echo.\n"
      "--with-secret reads\n"
      "the broker's JSON credential document from standard input instead. The document is checked with the\n"
      "library's loaders and kept in the\n"
      "macOS keychain, the Linux keyring or Windows' Credential Manager, one login per broker and environment. A\n"
      "stored login comes before the broker's environment variables (docs/logins.md). Nothing is sent to\n"
      "the broker but, for one that lists its accounts (Alpaca, Kiwoom, Toss), one read of the account, whose number is stored\n"
      "with the login; otherwise the key is first used, and so first checked, by a demo or real run. Without a\n"
      "terminal nothing\n"
      "is asked. The store's own dialog is the system's: a signal does not dismiss it.\n"
      "A broker or data vendor cmdatl was not built for is a broker folder, named by its path with --adapter: its\n"
      "broker.toml says what is asked, and its document is stored unchecked, bound to the folder's path, and read\n"
      "by the folder's adapter at a run or a backtest that names the same folder. An atlbroker spec (a .toml path)\n"
      "is named the same way: atlbroker's info says what is asked. Either may name environment variables for its\n"
      "login, read where none is stored (docs/brokers.md)."
    )
    .option(
      "broker", "NAME",
      "kis, kiwoom, toss, alpaca, upbit, binance or a broker folder's name; asked on a terminal when not given"
    )
    .option(
      "adapter", "PATH",
      "the broker folder, or atlbroker spec (.toml), of a broker that is not built in, against the working directory"
    )
    .option("env", "ENV", "demo or real, for a broker with a demo; asked on a terminal when not given")
    .flag("with-secret", "read the broker's credential document as JSON from standard input")
    .option(
      "account-name", "NAME",
      "for a second account of a broker that names no account number (Upbit, Binance, such a spec): its name, 1 to 64 "
      "lowercase letters, digits, _ or -, its folder's last part; else the broker's name"
    )
    .flag("force", "replace a stored login for the same broker and environment without asking")
    .returns("broker", "the broker")
    .returns("environment", "demo or real")
    .returns("key", "the key, masked")
    .returns(
      "account", "the account number, masked, for a broker whose login has one; the account's name, for one that has none"
    )
    .returns("hts_id", "KIS's HTS ID, masked, or null when the login has none")
    .returns("adapter", "a broker folder's login: the folder it is bound to, canonical (no field of the login is shown)")
    .returns("store", "keychain, keyring or credential manager")
    .returns("checked", "false: the broker has not seen the login")
    .returns("replaced", "whether a stored login was replaced")
    .returns("token_warning", "present when the old login's saved access token may remain, usable until it expires")
    .exits({Exit::OK, Exit::FAILED, Exit::USAGE, Exit::INTERRUPTED})
    .error("usage.bad_value")
    .error("usage.missing_argument")
    .error("auth.no_store")
    .error("auth.store_locked")
    .error("auth.exists")
    .error("auth.bad_document")
    .error("auth.not_confirmed")
    .error("auth.account_unread")
    .error("auth.no_answer")
    .error("adapter.invalid")
    .error("adapter.unsafe")
    .error("atlbroker.missing")
    .error("atlbroker.failed")
    .error("config.missing")
    .error("config.invalid")
    .error("cache.unavailable")
    .error("interrupted")
    .runs([](const Invocation& invocation, const Table&, Output& output) {
      return auth::login_command(invocation, output, spec_reader());
    }));
  add(make_command({"auth", "status"}, "Broker logins", "the logins, masked; sends nothing")
    .example("cmdatl auth status")
    .example("cmdatl auth status --broker kis --env demo")
    .option("broker", "NAME", "only this broker's logins")
    .option("env", "ENV", "only demo or only real logins")
    .returns("store", "keychain, keyring or credential manager; null where the system has none")
    .returns(
      "logins",
      "one per login: broker, environment, key (masked), account (masked, where the login has one; an Upbit or "
      "Binance login's name, whole), hts_id "
      "(KIS: masked, or null), store (as above, or environment for a login from variables, all of it ****), checked, and "
      "locked when the store would not open it; a broker folder's login shows adapter (null: the login, which holds its "
      "folder, is not read) and no field"
    )
    .returns("environment_variables", "per built-in broker, which of its login variables were set at start (names only)")
    .error("usage.bad_value")
    .error("auth.no_store")
    .error("auth.store_locked")
    .runs([](const Invocation& invocation, const Table&, Output&) {
      return auth::status_command(invocation);
    }));
  add(make_command({"auth", "logout"}, "Broker logins", "remove a stored login")
    .example("cmdatl auth logout --broker kis --env demo")
    .option("broker", "NAME", "the login's broker")
    .option("env", "ENV", "demo or real")
    .returns("removed", "the login removed, such as kis/demo")
    .returns("token_warning", "present when the old login's saved access token may remain, usable until it expires")
    .exits({Exit::OK, Exit::FAILED, Exit::USAGE, Exit::INTERRUPTED})
    .error("usage.bad_value")
    .error("usage.missing_argument")
    .error("auth.no_store")
    .error("auth.store_locked")
    .error("auth.not_found")
    .error("auth.no_answer")
    .error("interrupted")
    .runs([](const Invocation& invocation, const Table&, Output& output) {
      return auth::logout_command(invocation, output);
    }));

  add(make_command({"order", "plan"}, "Trade", "what would be sent; gives a plan id")
    .example("cmdatl order plan 005930 --target 10 --limit 78200")
    .example("cmdatl order plan 005930 --target 0 --limit 79000")
    .describe(
      "What `order place` would send to move SYMBOL to N shares with a limit at P, checked against the\n"
      "operator's limits, the market phase and the account. Sends nothing. The plan id expires when the\n"
      "account changes or after the operator's plan lifetime. On the mock account each order command takes one\n"
      "simulated second."
    )
    .arg("SYMBOL", "an instrument the operator allows")
    .option(
      "target", "N",
      "the position to hold, in whole shares, or a decimal where the broker takes fractions (0 to sell out)", true
    )
    .option("limit", "P", "limit price, on the tick grid, inside the operator's collar", true)
    .returns("now", "the account's time, KST with its offset; on the mock account after the command's simulated second")
    .returns("symbol", "the instrument")
    .returns("target", "the position asked for")
    .returns("limit", "the limit price")
    .returns("phase", "the market phase the decision was made in")
    .returns("reason", "plan or met; on a refusal, once()'s reason")
    .returns("detail", "what the plan would do")
    .returns("held", "the position now")
    .returns("plan_id", "the plan, for order place")
    .returns("would", "buy, sell or withdraw")
    .returns("quantity", "shares or coins, for a buy or a sell")
    .returns("expires_at", "when the plan id lapses, KST with its offset")
    .returns("next", "the command to run next")
    .returns("owed", "orders the journal still waits on, for this symbol")
    .returns("events", "what the mock market did in the command's simulated second; null on a broker's account")
    .returns("result", "done, refused or unknown")
    .on_broker()
    .on_account(AccountKind::PLAN, check_order_args)
    .exits(ORDER_EXITS));
  add(make_command({"order", "place"}, "Trade", "send that plan, if nothing moved since")
    .example("cmdatl order place p9cc4b94da4")
    .describe(
      "Sends the plan order plan gave, once, if the account has not moved since and the plan has not lapsed,\n"
      "with the armed file present and the market in a permitted phase. On the mock account the order goes to the\n"
      "mock market; on a built-in broker's account it goes to the broker, to the demo or the real account the\n"
      "operator's file names."
    )
    .arg("PLAN_ID", "a plan id from order plan")
    .returns("now", "the account's time, KST with its offset; on the mock account after the command's simulated second")
    .returns("plan_id", "the plan")
    .returns("symbol", "the instrument")
    .returns("target", "the position asked for")
    .returns("limit", "the limit price")
    .returns("phase", "the market phase the decision was made in")
    .returns("reason", "placed, met or withdrawal_sent; on a refusal or unknown, the reason")
    .returns("detail", "what happened")
    .returns("order", "the order sent: order_id (null until the market names it), side, quantity, limit")
    .returns("withdrawals", "the order ids a withdrawal was sent for")
    .returns("next", "the command to run next")
    .returns("owed", "orders the journal still waits on, for this symbol")
    .returns("events", "what the mock market did in the command's simulated second; null on a broker's account")
    .returns("result", "done, refused or unknown")
    .sends()
    .on_broker()
    .on_account(AccountKind::PLACE, check_order_args)
    .exits(ORDER_EXITS));
  add(make_command({"order", "cancel"}, "Trade", "withdraw working orders on SYMBOL (never places)")
    .example("cmdatl order cancel 005930")
    .describe(
      "Withdraws the working orders on SYMBOL; needs no armed file and works in any phase. It withdraws only\n"
      "orders this account placed: on a broker's account, an order its journal placed and the broker acknowledged\n"
      "today with the same instrument, side, quantity and price; any other order is the operator's to withdraw in\n"
      "the broker's app."
    )
    .arg("SYMBOL", "an instrument")
    .returns(
      "now",
      "the account's time, KST with its offset; on the mock account one simulated second on unless at the data's end"
    )
    .returns("symbol", "the instrument")
    .returns("phase", "the market phase")
    .returns("reason", "withdrawal_sent or nothing_working; on a refusal or unknown, the reason")
    .returns("detail", "what happened")
    .returns("withdrawals", "the order ids a withdrawal was sent for (sent, not confirmed)")
    .returns("owed", "orders the journal still waits on, for this symbol")
    .returns("events", "what the mock market did in the command's simulated second; null on a broker's account")
    .returns("result", "done, refused or unknown")
    .error("quote.no_data")
    .sends()
    .on_broker()
    .on_account(AccountKind::CANCEL, check_order_args)
    .exits(ORDER_EXITS));
  add(make_command({"order", "reconcile"}, "Trade", "record fills from holdings (never places)")
    .example("cmdatl order reconcile")
    .example("cmdatl order reconcile 005930")
    .arg("SYMBOL", "an instrument", false)
    .returns(
      "now",
      "the account's time, KST with its offset; on the mock account one simulated second on unless at the data's end"
    )
    .returns("checked", "each symbol read: symbol, state (clean, working, holding_moved or a reason), detail")
    .returns("owed", "what is still owed, after the call")
    .returns("reason", "clean, awaiting, or the first row's reason")
    .returns("events", "what the mock market did in the command's simulated second; null on a broker's account")
    .returns("result", "done, refused or unknown")
    .error("quote.no_data")
    .on_broker()
    .on_account(AccountKind::RECONCILE, check_order_args)
    .exits(ORDER_EXITS));
  add(make_command({"order", "list"}, "Trade", "working orders")
    .example("cmdatl order list")
    .returns("now", "the account's time, KST with its offset")
    .returns("orders", "working orders: order_id, symbol, side, quantity, filled, price, status, currency")
    .on_broker()
    .on_account(AccountKind::ORDER_LIST));
  add(make_command({"order", "release"}, "Trade", "operator only: settle an unknown order")
    .example("cmdatl order release 005930 --reason \"checked the broker's order list\"")
    .arg("SYMBOL", "an instrument")
    .option("reason", "TEXT", "why the operator settles it", true)
    .returns(
      "now",
      "the account's time, KST with its offset; on the mock account one simulated second on unless at the data's end"
    )
    .returns("symbol", "the instrument")
    .returns("reason", "released; on a refusal or unknown, the reason")
    .returns("detail", "what was released")
    .returns("released", "the journal ids settled")
    .returns("approval_kept", "whether the approval file could not be renamed after its use (harmless)")
    .returns("owed", "orders the journal still waits on, for this symbol")
    .returns("events", "what the mock market did in the command's simulated second; null on a broker's account")
    .returns("result", "done, refused or unknown")
    .mutates("cmdatl account shows what is still owed; read it before releasing again")
    .on_broker()
    .on_account(AccountKind::RELEASE, check_order_args)
    .exits(ORDER_EXITS));

  add(make_command({"strategy", "new"}, "Strategy", "a program and a run spec to start from")
    .example("cmdatl strategy new dip --template mean-reversion")
    .example("cmdatl strategy new dip --dir strategies --force")
    .arg("NAME", "the program's name: a letter, then letters, digits, - or _")
    .option("template", "T", "mean-reversion (the default), crossover, momentum or breakout")
    .option("dir", "DIR", "where to write them (the working directory by default)")
    .flag("force", "replace NAME.atls and NAME.toml if they are regular files")
    .returns("program", "the .atls file, absolute")
    .returns("spec", "the run spec, absolute")
    .returns("next", "the backtest to run once bars.csv is beside the spec, and atlc check for the program alone")
    .exits({Exit::OK, Exit::FAILED, Exit::USAGE, Exit::INTERRUPTED})
    .error("strategy.name")
    .error("strategy.template")
    .error("strategy.exists")
    .error("file.unwritable")
    .error("interrupted")
    .runs([](const Invocation& invocation, const Table&, Output&) {
      return new_reply(invocation);
    }));
  add(make_command({"strategy", "backtest"}, "Strategy", "replay a program on its run settings and report")
    .describe(
      "TARGET is a program (.atls), a run spec (TOML), or both, at most one of each; KEY=VALUE words are settings (a "
      "dotted key before the first =), before or after them, and win over the spec's. A spec given with a program "
      "applies to it and names no other. cmdatl strategy reference run-spec lists the settings. "
      "The program is built once per shape (CMake and a C++17 compiler are needed; builds are cached)."
    )
    .example("cmdatl strategy backtest dip.toml")
    .example("cmdatl strategy backtest dip.toml params.lookback=30 --fills fills.csv")
    .example("cmdatl strategy backtest dip.atls bars.source=csv bars.file=bars.csv bars.symbol=005930")
    .example("cmdatl strategy backtest dip.atls daily.toml instruments.stock=005930")
    .arg("TARGET", "a program (.atls), a run spec, or both")
    .arg("SETTING", "KEY=VALUE with a dotted key (params.lookback=30), before or after TARGET", false, true)
    .option("fills", "FILE", "also write every fill")
    .option("equity", "FILE", "also write the equity curve")
    .returns("report", "the replay's report, unchanged")
    .returns("spec", "the run spec, absolute, or null when no spec is given")
    .returns("program", "the program, absolute")
    .returns("settings_given", "the KEY=VALUE settings given (the spec's and the program's own values are not listed)")
    .returns("atlc", "atlc's version")
    .returns("fills", "the fills file, absolute, when asked")
    .returns("equity", "the equity file, absolute, when asked")
    .returns(
      "fetched",
      "with bars.source naming a broker or a broker folder: the source, fetched_at, and per symbol the bars fetched, "
      "those new to the store, the first and last date and the file"
    )
    .returns("errors", "on a settings or program failure: the diagnostics, with file and line")
    .returns("stderr", "on a failure atlc, the build or the replay reported: its last stderr lines")
    .exits(PROGRAM_EXITS)
    .error("interrupted")
    .error("usage.missing_argument")
    .error("usage.bad_value")
    .error("cache.unavailable")
    .error("atlc.missing")
    .error("atlc.unsupported")
    .error("atlc.failed")
    .error("atlbroker.missing")
    .error("atlbroker.failed")
    .error("program.invalid")
    .error("program.flow_unavailable")
    .error("program.book_unavailable")
    .error("spec.invalid")
    .error("build.failed")
    .error("replay.failed")
    .error("unavailable.platform")
    .error("config.missing")
    .error("config.invalid")
    .error("adapter.not_found")
    .error("adapter.invalid")
    .error("adapter.unsafe")
    .error("auth.no_store")
    .error("auth.store_locked")
    .error("auth.not_found")
    .error("auth.adapter_mismatch")
    .error("fetch.failed")
    .runs([](const Invocation& invocation, const Table&, Output& output) {
      return backtest_reply(invocation, output);
    }));
  add(make_command({"strategy", "evaluate"}, "Strategy", "replay a program over a grid, windows, folds or paths")
    .describe(
      "TARGET and the settings are read as strategy backtest reads them, with [evaluate] and [grid], [windows], "
      "[walk_forward] or [bootstrap] (cmdatl strategy reference run-spec, \"Many replays\"); the backtest's build "
      "serves it. Each replay is one JSON line, in index order, then the reply; --fields selects in both, --value in "
      "the reply only. With evaluate.jobs above 1 the program's own C++ must be thread-safe. bars.source = stdin reads "
      "the bars from a generator's pipe."
    )
    .example("cmdatl strategy evaluate dip.toml grid.lookback=10,20,30")
    .example("cmdatl strategy evaluate dip.toml grid.lookback=10,20,30 evaluate.objective=total_return evaluate.jobs=4")
    .example("cmdatl strategy evaluate dip.toml grid.lookback=10,20 --fields index,params,report.total_return,best")
    .example("cmdatl strategy evaluate dip.toml bars.source=stdin bars.path_column=path")
    .example("cmdatl strategy evaluate dip.toml evaluate.method=windows windows.length=1y windows.step=3mo")
    .example(
      "cmdatl strategy evaluate dip.toml evaluate.method=walk-forward walk_forward.train=2y walk_forward.test=6mo "
      "grid.lookback=10,20,30 evaluate.objective=sharpe_annualized"
    )
    .example("cmdatl strategy evaluate dip.toml evaluate.method=bootstrap bootstrap.block=10 bootstrap.seed=7")
    .arg("TARGET", "a program (.atls), a run spec, or both")
    .arg("SETTING", "KEY=VALUE with a dotted key (grid.lookback=10,20,30), before or after TARGET", false, true)
    .streams("index", "a line's replay, from 0, in the order the grid gives")
    .streams("params", "the grid's values of this replay, by name")
    .streams("window", "windows, walk-forward: fold, role, warm_from, from, to and periods of the window; else null")
    .streams("path", "stdin: number, seed (null), id (the bars.path_column cell); bootstrap: number (0 the history), "
      "seed, id (null), scheme, block, join; else null")
    .streams("report", "the replay's report, as strategy backtest gives it, or null")
    .streams("failure", "without a report: kind (params, when the bounds refused the set, or replay) and message")
    .returns("method", "grid, windows, walk-forward or bootstrap")
    .returns("jobs", "the replays run at once")
    .returns("param_sets", "the grid's parameter sets")
    .returns("invalid", "the sets the program's bounds refused")
    .returns("tried", "param_sets - invalid")
    .returns("replays", "the lines printed; also on a failure after the driver started")
    .returns("paths", "stdin: the paths read; bootstrap: the paths replayed, history included; else null")
    .returns("failed", "the replays that failed otherwise")
    .returns("objective", "evaluate.objective, or null")
    .returns("direction", "max or min with an objective, else null")
    .returns("best", "index, params and value of the best replay by the objective, or null (always with stdin)")
    .returns("scheme", "windows and walk-forward: rolling or expanding; bootstrap: circular, moving or stationary")
    .returns("length", "windows: windows.length as written")
    .returns("step", "windows: windows.step as written, or the length")
    .returns("warmup", "windows: windows.warmup as written, or the program's warm-up in periods")
    .returns("windows", "windows: the windows replayed")
    .returns("uncovered_from", "windows, walk-forward: the first period's date after the last window or test, or null")
    .returns("halted", "windows and bootstrap: the replays that halted")
    .returns("summary", "windows with windows.summary: defined, null and the statistics named of each figure")
    .returns("block", "bootstrap: the block length in periods")
    .returns("join", "bootstrap: returns, differences or levels")
    .returns("seed", "bootstrap: the seed, as given or drawn")
    .returns("history", "bootstrap: path 0's figures, or null")
    .returns(
      "warnings",
      "bootstrap: block_below_lookback when the block is shorter than the program's warm-up, fill_rule_on_paths when "
      "replay.fill_function prices market orders on the paths; walk-forward: chain_unavailable and its message when "
      "the chain could not be made"
    )
    .returns("intervals", "bootstrap: each metric of bootstrap.intervals: level, lower, median, upper, defined, null")
    .returns("train", "walk-forward: walk_forward.train as written")
    .returns("test", "walk-forward: walk_forward.test as written")
    .returns("train_replays", "walk-forward: folds x tried, the trials a selection-bias correction counts")
    .returns(
      "folds",
      "walk-forward: per fold train_from, train_to, test_from, test_to, train_periods, test_periods, eligible, chosen "
      "(grid index or null), params, objective_value, test_index, test_total_return, test_max_drawdown, test_halted"
    )
    .returns("chained", "walk-forward: the tests chained into one report, measures included, or null")
    .returns(
      "chained_null_reason", "walk-forward: unchosen, failed, halted, empty, insolvent or chain_unavailable; else null"
    )
    .returns("spec", "the run spec, absolute, or null when no spec is given")
    .returns("program", "the program, absolute")
    .returns("settings_given", "the KEY=VALUE settings given")
    .returns("atlc", "atlc's version")
    .returns("fetched", "with bars.source naming a broker or a broker folder: what strategy backtest returns as fetched")
    .returns("errors", "on a settings or program failure: the diagnostics, with file and line")
    .returns("stderr", "on a failure atlc, the build or the driver reported: its last stderr lines")
    .exits(PROGRAM_EXITS)
    .error("interrupted")
    .error("usage.missing_argument")
    .error("usage.bad_value")
    .error("cache.unavailable")
    .error("atlc.missing")
    .error("atlc.unsupported")
    .error("atlc.failed")
    .error("atlbroker.missing")
    .error("atlbroker.failed")
    .error("program.invalid")
    .error("program.flow_unavailable")
    .error("program.book_unavailable")
    .error("spec.invalid")
    .error("build.failed")
    .error("replay.failed")
    .error("evaluate.refused")
    .error("unavailable.platform")
    .error("config.missing")
    .error("config.invalid")
    .error("adapter.not_found")
    .error("adapter.invalid")
    .error("adapter.unsafe")
    .error("auth.no_store")
    .error("auth.store_locked")
    .error("auth.not_found")
    .error("auth.adapter_mismatch")
    .error("fetch.failed")
    .runs([](const Invocation& invocation, const Table&, Output& output) {
      return evaluate_reply(invocation, output);
    }));
  add(make_command({"strategy", "reference"}, "Strategy", "the atls language reference, from the atlc cmdatl runs")
    .example("cmdatl strategy reference")
    .example("cmdatl strategy reference builtins")
    .example("cmdatl strategy reference run-spec")
    .arg("TOPIC", "a chapter (builtins, syntax, ...), or run-spec for cmdatl's run settings; the index when omitted", false)
    .returns("text", "the reference's index or chapter, as atlc reference prints it; run-spec as cmdatl has it")
    .returns("stderr", "on a failure atlc reported: its last stderr lines")
    .exits({Exit::OK, Exit::FAILED, Exit::USAGE, Exit::INTERRUPTED})
    .error("interrupted")
    .error("atlc.missing")
    .error("atlc.unsupported")
    .error("atlc.failed")
    .error("usage.bad_value")
    .error("config.missing")
    .error("config.invalid")
    .runs([](const Invocation& invocation, const Table&, Output&) {
      return reference_reply(invocation);
    }));

  add(make_command({"run"}, "Run", "run a strategy on its own mock market or a broker's account, in the foreground")
    .describe(
      "Builds the program's driver (CMake and a C++17 compiler are needed; builds are cached) and becomes it: the run "
      "trades a mock market made from the settings' data or, when the operator's file names a broker account (a "
      "built-in broker's, Alpaca's with limits.budget, or a broker folder's), that account in real time, and prints its events as JSON "
      "lines, its reply last, whatever "
      "the output format. Settings are read as strategy backtest reads them. The operator's file limits every order "
      "the run places, and no setting changes it. Ctrl-C, SIGTERM or SIGHUP (on Windows only Ctrl-C or Ctrl-Break) withdraws the run: no new orders, its "
      "own resting orders cancelled, others' left; under nohup, SIGHUP is ignored. The agent commands do not see a "
      "run's mock market."
    )
    .example("cmdatl run dip.toml")
    .example("cmdatl run dip.toml params.lookback=21")
    .example("cmdatl run dip.atls daily.toml > run.jsonl")
    .arg("TARGET", "a program (.atls), a run spec, or both; replay.market = \"kr\" and limit orders")
    .arg("SETTING", "KEY=VALUE with a dotted key (params.lookback=30), before or after TARGET", false, true)
    .flag(
      "resume",
      "with limits.budget: take up the account's current run, its cash and shares, and its limits.transfer entries; "
      "without it a new run opens, the old run's open orders cancelled first"
    )
    .flag(
      "wait-open-orders",
      "with limits.budget, for a new run: wait for the old run's open orders instead of cancelling them"
    )
    .returns("run", "the run id")
    .returns("result", "ended, refused, failed or unknown")
    .returns("outcome", "clean, refused_orders, or how the run ended otherwise")
    .returns(
      "stopped",
      "why the run stopped placing: end, signal, not_armed, lock_lost, event_log, trade_stream_not_ready, "
      "trade_stream_gave_up or depth_stream_gave_up"
    )
    .returns(
      "refused",
      "orders refused, by whom: boundary (the operator's limits or the market), guard, pricing; signal, once stopping; "
      "on a broker account, not_owned: cancellations of orders the run cannot show it placed"
    )
    .returns("from", "the run's first instant, market time")
    .returns("to", "the date of the data's last bar")
    .returns("ended_at", "the run's last instant, market time")
    .returns("executions", "fills")
    .returns("commission_paid", "commission, in won")
    .returns("tax_paid", "tax, in won")
    .returns("opening_equity", "the run's cash at its start")
    .returns("closing_equity", "cash and holdings at the last price, at the end")
    .returns("holdings_at_end", "shares held at the end, by symbol")
    .returns(
      "holdings_at_end_error",
      "on a broker account, why holdings_at_end is null: the broker's code, else the error's kind; null when read"
    )
    .returns("owed_at_end", "orders the run's journal still waits on")
    .returns(
      "left_resting",
      "on a broker account, orders others placed, left resting: order_id, symbol, side, quantity, price, currency; null "
      "when the last order list was not read or not told apart"
    )
    .exits({Exit::OK, Exit::FAILED, Exit::USAGE, Exit::REFUSED, Exit::UNKNOWN, Exit::PROGRAM, Exit::INTERRUPTED})
    .sends()
    .on_config(runs::run_reply));
  {
    auto& run = list.back();
    for (const auto& code : RUN_CODES) {
      run.error(code);
    }
  }

  add(make_command({"clock"}, "Mock account", "the mock account's time and phase")
    .example("cmdatl clock")
    .returns("now", "the account's time, KST with its offset")
    .returns("phase", "the market phase")
    .returns("data_end", "the last session's close in the mock data")
    .on_account(AccountKind::CLOCK));
  add(make_command({"clock", "advance"}, "Mock account", "move the mock clock")
    .example("cmdatl clock advance --next-open")
    .example("cmdatl clock advance --minutes 30")
    .example("cmdatl clock advance --to 2024-03-26T09:30")
    .describe(
      "Moves the mock clock forward by exactly one of the options, filling or expiring resting orders on the way.\n"
      "Exit 4 means the advance may have happened: read cmdatl clock before advancing again."
    )
    .option("minutes", "N", "by N minutes, 1 to 20160")
    .option("hours", "N", "by N hours, 1 to 336")
    .option("to", "TIME", "to a KST time, YYYY-MM-DDTHH:MM")
    .flag("next-open", "to the next session's open in the data")
    .returns("from", "the time before, KST with its offset")
    .returns("now", "the time after")
    .returns("phase", "the market phase after")
    .returns("events", "what the market did: at, kind, order_id, symbol, side, quantity, price, commission, tax")
    .error("usage.bad_value")
    .error("clock.backwards")
    .error("clock.past_data")
    .error("unknown.clock_advance")
    .mutates("cmdatl clock shows where the clock stands: read it before any other command")
    .on_account(AccountKind::ADVANCE, check_advance));

  add(make_command({"cache", "dir"}, "Cache", "where cmdatl's build cache is")
    .example("cmdatl cache dir")
    .returns("path", std::string("the cache's folder: $XDG_CACHE_HOME/cmdatl, else ") + CACHE_SHOWN)
    .error("cache.unavailable")
    .runs([](const Invocation&, const Table&, Output&) {
      return cache::dir_reply();
    }));
  add(make_command({"cache", "size"}, "Cache", "how large each folder of the cache is; reads only")
    .describe(
      "Counts each folder's regular files, links never followed. When a part cannot be read the reply is "
      "cache.unavailable (exit 1), with the counts and each folder's error kept, so a partial count never reads as a "
      "success."
    )
    .example("cmdatl cache size")
    .example("cmdatl cache size --value drivers.bytes")
    .returns("path", "the cache's folder")
    .returns(
      "drivers",
      "the builds: bytes (regular files' sizes, links never followed), entries (at the top level), and error when a "
      "part could not be read; a missing folder is 0 bytes"
    )
    .returns("backtests", "the backtests' copies of their builds, as drivers")
    .returns("calendars", "the market calendars a broker's reads cached, as drivers")
    .returns("tokens", "the brokers' access tokens, as drivers")
    .returns("bytes", "the four folders' bytes together")
    .error("cache.unavailable")
    .runs([](const Invocation&, const Table&, Output&) {
      return cache::size_reply();
    }));
  add(make_command({"cache", "clean"}, "Cache", "clear the builds no process is using; the next run builds again")
    .describe(
      "drivers/ is reserved for cmdatl's builds. Every entry there named <Struct>-<16 lowercase hex digits> that is a "
      "real directory holding a regular lock file is taken as a build, whoever made it: under its lock, taken without "
      "waiting, its src/, next/ and build/ folders are removed, and the folder and its lock stay; the next backtest or "
      "run of that program builds it again. A build another cmdatl holds is left as it is, and so is every other "
      "entry. Nothing outside drivers/ is touched and no link is followed, but a disk or folder mounted inside "
      "drivers/ is not noticed, and what is in it is deleted. The CACHEDIR.TAG cmdatl writes in drivers/ tells backup "
      "tools to skip the whole folder. After a build was killed with SIGKILL, let its children (atlc, CMake and the "
      "compiler) end before cleaning."
    )
    .example("cmdatl cache clean")
    .returns("cleared", "builds whose sources and objects were removed (a build already empty is not counted)")
    .returns("in_use", "builds another process holds, left as they are")
    .returns("ignored", "entries in drivers/ that do not look like a build (name, type or no lock), left as they are")
    .returns("failed", "builds that could not be cleared: path and error")
    .exits({Exit::OK, Exit::FAILED, Exit::USAGE, Exit::INTERRUPTED})
    .error("interrupted")
    .error("cache.unavailable")
    .error("cache.partial")
    .runs([](const Invocation&, const Table&, Output&) {
      return cache::clean_reply();
    }));

  add(make_command({"help"}, "Help", "help for cmdatl, a group or a command (as --help)")
    .example("cmdatl help")
    .example("cmdatl help order plan")
    .arg("COMMAND", "a command or group", false, true)
    .returns("text", "the help")
    .error("usage.unknown_command")
    .runs([](const Invocation& invocation, const Table& table, Output&) {
      const auto found = invocation.values_.find("COMMAND");
      const auto words = found == invocation.values_.end() ? std::vector<std::string>{} : found->second;
      std::ostringstream text;
      if (!write_help_for(text, table, words)) {
        const auto suggestions = table.suggest(words);
        return error_reply(
          Exit::USAGE,
          "usage.unknown_command",
          "no command " + join(words),
          suggestions.empty() ? "cmdatl help lists the commands" : "did you mean: " + join(suggestions, ", ")
        );
      }
      Reply reply;
      reply.text_ = text.str();
      return reply;
    }));
  add(make_command({"schema"}, "Help", "the machine contract: commands, fields, exit and error codes")
    .example("cmdatl schema")
    .example("cmdatl schema order")
    .example("cmdatl schema errors")
    .arg("COMMAND", "a command or group, or errors", false, true)
    .returns("schema_version", "raised when a command is renamed")
    .returns("commands", "one entry per command")
    .returns("errors", "with `schema errors`: the error catalog")
    .returns("global_options", "with no selector: the options every command takes")
    .error("usage.unknown_command")
    .runs([](const Invocation& invocation, const Table& table, Output&) {
      const auto found = invocation.values_.find("COMMAND");
      const auto words = found == invocation.values_.end() ? std::vector<std::string>{} : found->second;
      return schema_reply(table, words);
    }));
  add(make_command({"guide", "agent"}, "Help", "how an agent reads the account, places orders and runs strategies")
    .example("cmdatl guide agent")
    .example("cmdatl guide agent --format text")
    .returns("text", "the guide, the same text as the cmdatl-agent skill")
    .runs([](const Invocation&, const Table&, Output&) {
      return guide_reply("agent");
    }));
  add(make_command({"guide", "strategy"}, "Help", "how to write a strategy in atls, backtest it and run it")
    .example("cmdatl guide strategy")
    .example("cmdatl guide strategy --format text")
    .returns("text", "the guide, the same text as the cmdatl-strategy skill")
    .runs([](const Invocation&, const Table&, Output&) {
      return guide_reply("strategy");
    }));
  // clang-format on
  return list;
}

} // namespace cmdatl
