#pragma once

// `run`: a strategy on its own mock market or the operator file's broker account, in the caller's foreground.
//
// `run` reads and checks its settings (`settings.hpp`), makes the run's directory (`<state root>/runs/<account>/<run
// id>`, new), builds the program's driver into it (`build.hpp`), and replaces itself with the driver (`execve`), so the
// driver is the process the caller started: its events and its reply go to the caller's stdout, a signal reaches it
// directly, and its exit is the command's. cmdatl holds no lock across the exec; the driver takes the run's own.

#include "../account/account.hpp"
#include "../account/operator.hpp"
#include "../auth/login.hpp"
#include "../core/builtins.hpp"
#include "../core/errors.hpp"
#include "../core/options.hpp"
#include "../core/reply.hpp"
#include "../core/runs.hpp"
#include "../core/table.hpp"
#include "../system/credential_pipe.hpp"
#include "../system/files.hpp"
#include "../system/process.hpp"
#include "./atlbroker.hpp"
#include "./atlc.hpp"
#include "./build.hpp"
#include "./settings.hpp"
#include "./spec.hpp"
#include "./strategy.hpp"

#include <boost/json.hpp>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <random>
#include <regex>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cmdatl {
namespace runs {

namespace json = boost::json;

/**
 * @brief The catalog's `next` for a code.
 * @param code The code.
 * @return The text, or empty.
 */
inline std::string next_for(const std::string& code) {
  for (const auto& entry : error_catalog()) {
    if (entry.code_ == code) {
      return entry.next_;
    }
  }
  return {};
}

/**
 * @brief Whether a text is an offset as a run takes it: digits, a point, digits, below 1 (such as `0.01`).
 * @param text The text.
 * @return Whether it is.
 */
inline bool valid_offset(const std::string& text) {
  static const std::regex grammar("0(\\.[0-9]{1,8})?|\\.[0-9]{1,8}");
  return text.size() <= 10 && std::regex_match(text, grammar);
}

/**
 * @brief A fresh run id: `r` and 12 random lowercase hex digits; no clock in it.
 * @return The id, or nothing when the system gives no random numbers.
 */
inline std::optional<std::string> new_run_id() {
  try {
    std::random_device random;
    char text[16];
    std::snprintf(text, sizeof text, "r%08x%04x", random(), random() & 0xffffu);
    return std::string(text);
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

/** @brief Removes a run's directory when `run` fails before the driver could start. */
class DirGuard {
public:
  /**
   * @brief Guards a directory.
   * @param dir It.
   */
  explicit DirGuard(std::filesystem::path dir) : dir_(std::move(dir)) {}

  DirGuard(const DirGuard&) = delete;
  DirGuard& operator=(const DirGuard&) = delete;

  /** @brief Removes the directory. */
  ~DirGuard() {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

private:
  std::filesystem::path dir_;
};

/**
 * @brief Why a run on a broker's account is refused before any login is read: no such broker, a data vendor's folder,
 *   an environment its broker does not have, a spec's market other than `kr`, or a spec's demo that reads market data
 *   with a real login.
 * @param config The operator's file, for a broker's account.
 * @param found The broker, found once from the operator's file.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> run_login_refusal(const OperatorConfig& config, const auth::BrokerLookup& found) {
  const auto* broker = found.broker();
  if (broker == nullptr) {
    return auth::broker_refusal(found);
  }
  const bool demo = config.env_ == "demo";
  if (found.folder_ && found.folder_->data_only_) {
    return error_reply(
      Exit::FAILED, "unsupported.broker",
      "the broker folder " + config.broker_ + " is a data vendor's (data_only): it has no account to trade",
      "use it as a backtest's [bars] source"
    );
  }
  if (demo && !broker->has_demo_) {
    return error_reply(
      Exit::FAILED, "config.invalid",
      config.broker_ + " has no demo environment" + (found.folder_ ? " (its broker.toml says so)" : "") +
        ": the operator file's account.env must be real",
      "the operator writes env = \"real\" in [account], or trades another account"
    );
  }
  if (!demo && !broker->has_real_) {
    return error_reply(
      Exit::FAILED, "config.invalid",
      config.broker_ + " has no real environment (its spec says so): the operator file's account.env must be demo",
      "the operator writes env = \"demo\" in [account], or trades another account"
    );
  }
  if (found.folder_ && found.folder_->snapshot_.spec_ && found.folder_->market_ != "kr") {
    return error_reply(
      Exit::FAILED, "unsupported.broker",
      "the spec " + config.adapter_ + " trades another market than KRX's (kr), the only one a spec's run trades",
      "use the spec for a backtest's bars (bars.adapter)"
    );
  }
  if (demo && found.folder_ && found.folder_->demo_needs_real_market_data_) {
    return error_reply(
      Exit::FAILED, "unsupported.broker",
      "the spec " + config.adapter_ +
        " says its demo reads market data with a real login, which a run on a spec "
        "does not read",
      "the operator trades its real account (env = \"real\" in [account])"
    );
  }
  return std::nullopt;
}

/**
 * @brief Reads the logins a run on a broker's account needs, in this process (the store's access list names `cmdatl`):
 *   the account's (`<broker>/<env>`), then for a built-in whose market data comes from the real login on demo (KIS's,
 *   whose demo host refuses reference data and the calendar) that login, read only for market data, or an empty
 *   document on real. A broker folder's run reads its own
 *   login only, bound to the folder found, and is refused for a data vendor's folder. A demo account its broker does not
 *   have (Toss, a folder whose broker.toml says so) is refused before any login is read.
 * Logins from the environment get a listing broker's number here, from the broker, where a stored login keeps it.
 * @param config The operator's file, for a broker's account.
 * @param found The broker, found once from the operator's file (`lookup_broker`); a folder's files are compiled from it.
 * @param store The credential store, or null where the system has none.
 * @param documents Set to the documents, in that order.
 * @param unreadable The code of an unanswered account listing: `account.unreadable`, or a run's `run.account_unreadable`.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> read_run_logins(
  const OperatorConfig& config, const auth::BrokerLookup& found, auth::CredentialStore* store,
  std::vector<std::string>& documents, const std::string& unreadable = "account.unreadable"
) {
  if (auto refused = run_login_refusal(config, found)) {
    return refused;
  }
  const auto* broker = found.broker();
  const bool demo = config.env_ == "demo";
  if (store == nullptr) {
    return auth::no_store_reply();
  }
  const auto read =
    [&store](const std::string& name, const std::string& message, const std::string& login, std::string& out) {
      const auto answer = store->get(name);
      if (answer.status_ == auth::StoreStatus::OK) {
        out = answer.value_;
        return std::optional<Reply>();
      }
      if (answer.status_ == auth::StoreStatus::NOT_FOUND) {
        const auto hint = store->missing_hint(name);
        return std::optional<Reply>(
          error_reply(Exit::FAILED, "auth.not_found", message, hint.empty() ? "the operator runs " + login : hint)
        );
      }
      return std::optional<Reply>(auth::store_failure(store->kind(), answer.status_, answer.detail_));
    };
  std::string account;
  const auto own = auth::login_name(*broker, demo);
  if (
    auto refused = read(
      own, "no login " + own + " in the credential store",
      "cmdatl auth login --broker " + config.broker_ + " --env " + config.env_ +
        (found.folder_ ? " --adapter " + found.folder_->folder_.string() : std::string()),
      account
    )
  ) {
    return refused;
  }
  if (found.folder_) {
    std::string document;
    if (auto refused = auth::folder_login(account, own, *found.folder_, demo, document)) {
      return refused;
    }
    account = std::move(document);
  }
  // A second document only where the broker's market data comes from the real login on demo (empty on real): the
  // count the driver unframes (`BuiltinAccountBroker::logins`).
  const auto* built_in = found.folder_ ? nullptr : builtin::from_word(config.broker_);
  const bool second = broker->real_market_data_on_demo_;
  std::string market;
  if (second && demo && store->from_environment()) {
    // One set of variables is one key pair, and the real host refuses a demo key: refused, never tried.
    return error_reply(
      Exit::FAILED, "auth.not_found",
      "a " + std::string(built_in->short_) + " demo account also reads market data with the real login, and the " +
        "environment holds one set of keys",
      "the operator uses a cmdatl built without CMDATL_AUTH_ENV for a " + std::string(built_in->short_) +
        " demo account"
    );
  }
  if (second && demo) {
    if (
      auto refused = read(
        auth::login_name(*broker, false),
        "a run on a " + std::string(built_in->short_) +
          " demo account reads market data with the real login (a demo host refuses reference data and the "
          "calendar), and there is none; it is only read, never traded",
        "cmdatl auth login --broker " + std::string(built_in->word_) + " --env real", market
      )
    ) {
      return refused;
    }
  }
  if (store->from_environment() && broker->discovers_ && !found.folder_) {
    // The environment carries no number for a broker that lists its accounts: asked now, as auth login asks it.
    const auto& env = auth::environment_registration();
    std::string number;
    std::string why = "the broker named no account number a journal can be kept under";
    try {
      number = env && env->discover_ ? env->discover_(broker->name_, account) : std::string();
    } catch (const std::exception& e) {
      why = e.what(); // whether the read reached the broker and a short code, never the reply
    }
    if (!account_number_text(number)) {
      return error_reply(
        Exit::FAILED, unreadable,
        "the account of the keys in the environment could not be read for " + own + ": " + why + "; nothing was sent",
        "the operator checks the variables and the account's env, then runs it again",
        unreadable == "account.unreadable" // each code's retry, as the error catalog states it
      );
    }
    if (interrupted()) {
      return error_reply(Exit::INTERRUPTED, "interrupted", "a signal arrived after the account read; nothing was sent");
    }
    auto parsed = boost::json::parse(account);
    parsed.as_object()[std::string(brokers::ACCOUNT_NUMBER_KEY)] = number;
    account = boost::json::serialize(parsed);
  }
  documents = {std::move(account)};
  if (second) {
    documents.push_back(std::move(market));
  }
  return std::nullopt;
}

/**
 * @brief Checks the operator file's `[account.options]` against the broker folder's declarations, before anything is
 *   read or built: each option declared, of its type and among its choices, and every required one given.
 * @param config The operator's file.
 * @param found The broker, found once from the operator's file.
 * @param text Set to the options as the driver connects with them, a JSON object's text (`{}` for none).
 * @return The refusal (`config.invalid`, with the file, line and column), or nothing.
 */
inline std::optional<Reply> account_options(
  const OperatorConfig& config, const auth::BrokerLookup& found, std::string& text
) {
  text = options::text_of(config.options_);
  if (!found.folder_) {
    return std::nullopt;
  }
  const auto refused = [&config](const std::string& message, const toml::source_position& at) {
    ConfigSnapshot snapshot;
    snapshot.state_ = ConfigSnapshot::State::INVALID;
    snapshot.path_ = config.path_;
    snapshot.error_ = {"config.invalid", "the operator's file " + config.path_ + ": " + message, at.line, at.column};
    return config_reply(snapshot);
  };
  const auto& declared = found.folder_->options_;
  std::set<std::string> names;
  for (const auto& given : config.options_) {
    names.insert(given.name_);
    if (const auto problem = options::check(declared, "account.options." + given.name_, given.name_, given.value_)) {
      return refused(*problem, given.at_);
    }
  }
  const auto absent = options::missing(declared, names);
  if (!absent.empty() || text.size() > options::MAX_TEXT) {
    return refused(
      absent.empty() ?
        "account.options make more than " + std::to_string(options::MAX_TEXT) + " bytes of JSON" :
        "the broker folder " + config.broker_ + " needs account.options." + absent.front() +
          " (required in its broker.toml)",
      config.adapter_at_
    );
  }
  return std::nullopt;
}

/**
 * @brief A run driver's arguments: the run's id, on a broker's account the options checked here (the driver reads the
 *   operator's file again and connects only with these, and refuses without them), then the settings.
 * @param driver The driver.
 * @param id The run's id.
 * @param broker Whether the run trades a broker's account.
 * @param options The options' JSON text, from `account_options`.
 * @param args The settings, `key=value`.
 * @return The arguments.
 */
inline std::vector<std::string> driver_args(
  const std::string& driver, const std::string& id, bool broker, const std::string& options, const std::string& env,
  const std::vector<std::string>& args, const std::string& opening = "new", bool record_depth = false
) {
  std::vector<std::string> out{driver, "run.id=" + id};
  if (broker) {
    out.push_back("run.options=" + options);
    if (!env.empty()) {
      out.push_back("run.env=" + env);
    }
  }
  if (opening != "new") {
    out.push_back("run.opening=" + opening);
  }
  if (record_depth) {
    out.push_back("run.record_depth=true");
  }
  out.insert(out.end(), args.begin(), args.end());
  return out;
}

/**
 * @brief `run TARGET [KEY=VALUE]...`; see the file comment. Returns only when the driver could not be started.
 * @param invocation The arguments.
 * @param snapshot The operator's file, read and `OK`.
 * @param output Where progress goes.
 * @return The reply, when nothing was started.
 */
inline Reply run_reply(const Invocation& invocation, const ConfigSnapshot& snapshot, Output& output) {
  const auto& config = *snapshot.config_;
  const bool broker = config.broker_ != "mock";
  // A built-in without buying power and no budget: refused before anything else, since nothing in the spec could
  // change it.
  const bool budget = !config.limits_.budget_.empty();
  if (const auto* entry = brokers::find_entry(config.broker_); entry != nullptr && !entry->buying_power_ && !budget) {
    return error_reply(Exit::FAILED, "config.invalid", NO_BUYING_POWER_RUN, NO_BUYING_POWER_RUN_NEXT);
  }
  const bool resume = invocation.has("resume");
  const bool wait = invocation.has("wait-open-orders");
  if ((resume || wait) && !budget) {
    return error_reply(
      Exit::USAGE, "usage.bad_value",
      "--resume and --wait-open-orders take up a run budget's run: the operator file has no limits.budget",
      "leave them out"
    );
  }
  if ((resume || wait) && !broker) {
    return error_reply(
      Exit::USAGE, "usage.bad_value",
      "a mock run's market and journal are its own: it has no earlier run to resume or wait for",
      "leave out --resume and --wait-open-orders"
    );
  }
  if (resume && wait) {
    return error_reply(
      Exit::USAGE, "usage.bad_value", "--wait-open-orders is for a new run, not with --resume", "give one of them"
    );
  }
  if (!resume && !config.limits_.transfers_.empty()) {
    return error_reply(
      Exit::FAILED, "config.invalid",
      "the operator file's limits.transfer entries fund the account's current run; a new run starts with limits.budget",
      "the operator removes them before a new run, or the run is started with --resume"
    );
  }
  const std::string opening = resume ? "resume" : wait ? "wait" : "new";
  GivenSettings given;
  if (auto refused = sort_words(target_and_settings(invocation), given)) {
    return std::move(*refused);
  }
  output.progress("cmdatl: starting a run of " + given.target_);
  if (interrupted()) {
    return interrupted_reply();
  }
  // Until the exec, a failure is the command's own (exit 1, nothing sent) and the run's directory is removed.
  try {
    if (auto refused = read_given(given)) {
      return std::move(*refused);
    }
    const auto atlc = find_atlc(&snapshot);
    const std::string install = "install atlc, or name it with CMDATL_ATLC; cmdatl env shows what was found";
    if (atlc.path_.empty() || atlc.version_.empty()) {
      return error_reply(
        Exit::FAILED, "atlc.missing",
        atlc.path_.empty() ? "atlc was not found" : atlc.path_ + " did not answer --version", install
      );
    }
    if (!at_least(atlc.version_, MINIMUM_ATLC)) {
      return error_reply(
        Exit::FAILED, "atlc.unsupported", "atlc " + atlc.version_ + " is not a version cmdatl reads",
        "install a newer atlc"
      );
    }
    CheckedSettings checked;
    if (auto refused = check_given(given, atlc.path_, output, spec::Purpose::RUN, checked, broker)) {
      return std::move(*refused);
    }
    const auto& resolved = checked.resolved_;
    if (resolved.store_) {
      return error_reply(
        Exit::USAGE, "spec.invalid", "a run reads files, not a store: give [bars] a file", "fix the run spec"
      );
    }
    // A run keeps the offset grammar its collar pre-check compares (at most 8 decimals).
    if (!resolved.offset_.empty() && !valid_offset(resolved.offset_)) {
      return error_reply(
        Exit::USAGE, "spec.invalid",
        "orders.offset = " + resolved.offset_ + ": a run takes an offset of at most 8 decimals below 1",
        "fix the run spec or the settings given on the command line"
      );
    }
    std::vector<std::string> args;
    for (const auto& [key, value] : resolved.args_) {
      args.push_back(key + "=" + value);
    }
    // A market-price rule prices a replay's fills; a run's fills are the market's, so a rule would only mislead.
    if (!resolved.fill_header_.empty()) {
      auto reply = error_reply(
        Exit::USAGE, "spec.invalid",
        "a market-price rule prices a backtest's fills; a run's fills are the market's: remove [replay] fill_header "
        "and fill_function",
        "fix the run spec"
      );
      reply.body_["key"] = std::string("replay.fill_header");
      return reply;
    }
    // The early refusals, with nothing built; the driver checks each again, and its checks are what count, except
    // `flow_refusal` below, which the driver does not repeat.
    if (const auto refusal = spec_refusal(args, builtin::account_market_word(config.broker_))) {
      auto reply = error_reply(Exit::USAGE, "spec.invalid", refusal->second, "fix the run spec");
      reply.body_["key"] = refusal->first;
      return reply;
    }
    // The interval, before any login is read; what a broker folder serves its driver checks.
    if (broker) {
      const auto* entry = brokers::find_entry(config.broker_);
      const auto interval = atlc_value(args, "bars.interval").value_or("1d");
      const auto serves = [entry](algotradelib::BarInterval one) {
        return entry == nullptr ||
          std::count(entry->intervals_.begin(), entry->intervals_.end(), algotradelib::bar_interval_name(one)) != 0;
      };
      if (const auto refusal = brokers::interval_refusal(interval, serves)) {
        auto reply = error_reply(Exit::USAGE, "spec.invalid", *refusal, "fix the run spec");
        reply.body_["key"] = "bars.interval";
        return reply;
      }
    }
    // Flow before any login is read: the mock and broker folders have no signed trade feed.
    if (
      const auto refusal = flow_refusal(
        checked.info_.program_.flow_, resolved.trade_stream_, broker ? builtin::from_word(config.broker_) : nullptr,
        args
      )
    ) {
      auto reply = error_reply(Exit::USAGE, "spec.invalid", refusal->second, "fix the run spec");
      reply.body_["key"] = refusal->first;
      return reply;
    }
    // Books before any login is read: the mock and broker folders have no depth stream; each symbol is asked of the
    // broker's stream as the driver subscribes it.
    // The catalog and the market are looked up only when a lane is checked: an ordinary run builds neither.
    std::optional<decltype(account_market(config))> lane_market;
    if (
      const auto refusal = book_refusal(
        checked.info_.program_.book_, resolved.depth_stream_, broker ? builtin::from_word(config.broker_) : nullptr,
        args, [&](const std::string& symbol) -> std::optional<bool> {
          const auto* depth_entry = broker ? brokers::find_entry(config.broker_) : nullptr;
          // No lane check from the library refuses (fail closed); `book_refusal` names it.
          if (depth_entry == nullptr || depth_entry->accepts_ == nullptr) {
            return std::nullopt;
          }
          if (!lane_market) {
            lane_market = account_market(config);
          }
          return depth_entry->accepts_(instrument_of(*lane_market, symbol));
        }
      )
    ) {
      auto reply = error_reply(Exit::USAGE, "spec.invalid", refusal->second, "fix the run spec");
      reply.body_["key"] = refusal->first;
      return reply;
    }
    for (const auto& arg : args) {
      if (arg.rfind("instrument.", 0) == 0) {
        const auto symbol = arg.substr(arg.find('=') + 1);
        if (!config.allows(symbol)) {
          auto reply = error_reply(
            Exit::REFUSED, "refused.symbol_not_allowed", symbol + " is not in the operator's limits.symbols",
            next_for("refused.symbol_not_allowed")
          );
          reply.body_["symbol"] = symbol;
          return reply;
        }
      }
    }
    if (config.limits_.order_type_ == "limit" && resolved.order_type_ != "limit") {
      return error_reply(
        Exit::REFUSED, "refused.order_type",
        "the run spec's [orders] type is " + resolved.order_type_ + "; the operator allows limit orders only",
        next_for("refused.order_type")
      );
    }
    if (!resolved.offset_.empty() && !(std::stod(resolved.offset_) <= config.limits_.collar_)) {
      return error_reply(
        Exit::REFUSED, "refused.collar",
        "the run spec's [orders] offset " + resolved.offset_ + " is above the operator's collar " +
          decimal_text(config.limits_.collar_),
        next_for("refused.collar")
      );
    }
    std::error_code ec;
    if (!std::filesystem::exists(config.armed_path(), ec)) {
      return error_reply(
        Exit::REFUSED, "refused.not_armed", "the operator's armed file does not exist", next_for("refused.not_armed")
      );
    }
    // The broker found once: a broker folder's login is checked against the files that are compiled.
    std::vector<std::string> logins;
    auth::BrokerLookup found;
    std::string options_text;
    if (broker) {
      found = auth::lookup_broker(config.broker_, config.adapter_, spec_reader(&snapshot));
      if (auto refused = account_options(config, found, options_text)) {
        return std::move(*refused);
      }
      if (auto refused = run_login_refusal(config, found)) {
        return std::move(*refused);
      }
    }
    const auto id = new_run_id();
    if (!id) {
      return error_reply(Exit::FAILED, "run.failed", "no random bytes for the run's id", next_for("run.failed"), true);
    }
    const auto where = run_dir(config, *id);
    if (!where) {
      return error_reply(
        Exit::FAILED, "state.unavailable",
        std::string("neither XDG_STATE_HOME nor ") + HOME_VARIABLE + " names an absolute directory"
      );
    }
    const std::filesystem::path dir = *where;
    if (std::filesystem::exists(dir, ec) || make_private_folders(dir) != 0) {
      return error_reply(Exit::FAILED, "file.unwritable", "the run's directory " + dir.string() + " cannot be made");
    }
    DirGuard guard(dir);
    build::Request request{
      atlc.path_, atlc.version_, given.program_, checked.info_.program_.struct_, resolved.indicators_
    };
    request.fill_header_ = resolved.fill_header_;
    request.fill_function_ = resolved.fill_function_;
    request.header_ = resolved.header_;
    // Read on a broker's account only; a mock run polls its own market.
    request.order_stream_ = broker && resolved.order_stream_;
    request.trade_stream_ = broker && resolved.trade_stream_;
    request.depth_stream_ = broker && resolved.depth_stream_;
    if (const auto* built_in = broker ? builtin::from_word(config.broker_) : nullptr) {
      // The driver compiles the broker named by its traits name (`tossinvest`, never the user's `toss`).
      request.broker_ = std::string(built_in->name_);
    } else if (broker) {
      // A broker folder: compiled as it was read, and its login checked against those files below.
      const auto& snapshot = found.folder_->snapshot_;
      output.progress(
        "cmdatl: compiling the broker folder " + snapshot.folder_ + " (" + build::adapter_digest(snapshot) + ")"
      );
      request.adapter_ = std::move(found.folder_->snapshot_);
    }
    const auto progress = [&output](const std::string& line) {
      output.progress(line);
    };
    // The build before any login is read: a driver the installed library cannot compile, or a program it refuses at
    // compile time, never asks the credential store.
    if (auto failed = build::build_driver(request, dir, progress)) {
      return std::move(*failed);
    }
    if (broker) {
#if defined(CMDATL_RUN_TEST_HOOKS)
      // Test builds only: a run that reaches the store says so, and no system store is opened.
      if (variable("CMDATL_TEST_NO_STORE")) {
        return error_reply(Exit::FAILED, "test.store_opened", "the run reached the credential store");
      }
#endif
      const auto store = auth::open_store(auth::interaction_allowed(0));
      if (auto refused = read_run_logins(config, found, store.get(), logins, "run.account_unreadable")) {
        return std::move(*refused);
      }
    }
    const auto driver = (dir / "driver").string();
    auto argv_owned = driver_args(
      driver, *id, broker, options_text, found.folder_ && found.folder_->snapshot_.spec_ ? config.env_ : "", args,
      opening, broker && resolved.record_depth_
    );
    std::vector<std::string> envp_owned;
    for (auto& entry : build::own_environment()) {
      if (entry.rfind("CMDATL_CONFIG=", 0) != 0) {
        envp_owned.push_back(std::move(entry));
      }
    }
    envp_owned.push_back("CMDATL_CONFIG=" + config.path_);
    output.progress("cmdatl: run " + *id + " in " + dir.string());
    std::cout.flush();
    std::cerr.flush();
#if defined(_WIN32)
    const auto payload = broker ? sys::frame_credentials(logins) : std::string();
    if (!payload) {
      return error_reply(
        Exit::FAILED, "run.failed", "the logins could not be handed to the driver: they are too long",
        next_for("run.failed")
      );
    }
    const auto error = run_in_place(argv_owned, envp_owned, *payload);
    if (error == ERROR_CANCELLED) {
      return interrupted_reply();
    }
    const auto why = std::system_category().message(static_cast<int>(error));
#else
    std::vector<char*> argv;
    for (auto& arg : argv_owned) {
      argv.push_back(arg.data());
    }
    argv.push_back(nullptr);
    std::vector<char*> envp;
    for (auto& entry : envp_owned) {
      envp.push_back(entry.data());
    }
    envp.push_back(nullptr);
    // The stops are blocked from the last check through the exec: one arriving in between stays pending, and the
    // driver receives it once it has noted its own handlers (`handle_signals` unblocks them).
    const sigset_t stops = stop_signals();
    sigset_t before;
    ::sigprocmask(SIG_BLOCK, &stops, &before);
    if (interrupted()) {
      ::sigprocmask(SIG_SETMASK, &before, nullptr);
      return interrupted_reply();
    }
    // A broker's logins on descriptor 3, staged last so no build child inherited them.
    if (broker) {
      const auto payload = sys::frame_credentials(logins);
      const int staged = payload ? sys::stage_credentials(*payload) : EMSGSIZE;
      if (staged != 0) {
        ::sigprocmask(SIG_SETMASK, &before, nullptr);
        return error_reply(
          Exit::FAILED, "run.failed",
          "the logins could not be handed to the driver: " + std::string(std::strerror(staged)), next_for("run.failed"),
          true
        );
      }
    }
    ::execve(driver.c_str(), argv.data(), envp.data());
    const int error = errno;
    if (broker) {
      ::close(sys::CREDENTIAL_FD);
    }
    ::sigprocmask(SIG_SETMASK, &before, nullptr);
    const std::string why = std::strerror(error);
#endif
    return error_reply(
      Exit::FAILED, "run.failed", "the driver could not be started: " + why, next_for("run.failed"), true
    );
  } catch (const std::exception& error) {
    return error_reply(
      Exit::FAILED, "internal.error", error.what(), "nothing was started; report the defect with the command line"
    );
  }
}

} // namespace runs
} // namespace cmdatl
