#pragma once

// `strategy backtest`: the settings read and checked against the program (`settings.hpp`), the backtest driver built
// once per program shape (`build.hpp`, a driver whose main is `cmdatl::replay::main`), a copy of it run with the
// settings as its arguments, and its report returned unchanged.

#include "../auth/login.hpp"
#include "../core/reply.hpp"
#include "../core/table.hpp"
#include "../system/credential_pipe.hpp"
#include "../system/files.hpp"
#include "../system/process.hpp"
#include "./atlbroker.hpp"
#include "./build.hpp"
#include "./settings.hpp"
#include "./strategy.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <vector>

namespace cmdatl {

/**
 * @brief What the backtest driver's end means: its one JSON report, or `replay.failed` (the driver is cmdatl's own, so
 *   its failures are never atlc's).
 * @param ran The driver's end.
 * @param report Set to the report.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> replay_outcome(const ChildResult& ran, json::object& report) {
  if (ran.kind_ == ChildResult::Kind::INTERRUPTED) {
    return interrupted_reply("the backtest");
  }
  const std::string next = "check the data and the parameters' bounds";
  if (ran.kind_ != ChildResult::Kind::FINISHED || ran.signaled_) {
    return atlc_failure(
      Exit::FAILED, "replay.failed", "the replay failed: " + ending_of(ran, "the backtest driver"), ran, next
    );
  }
  if (ran.code_ == 1) {
    return atlc_failure(Exit::FAILED, "replay.failed", "the replay failed: " + last_line(ran), ran, next);
  }
  if (ran.code_ != 0) {
    return atlc_failure(
      Exit::FAILED, "replay.failed", "the replay failed: " + ending_of(ran, "the backtest driver"), ran, next
    );
  }
  auto parsed = one_object(ran.stdout_);
  if (!parsed) {
    return atlc_failure(
      Exit::FAILED, "replay.failed", "the backtest driver exited 0 without exactly one JSON report", ran, next
    );
  }
  report = std::move(*parsed);
  return std::nullopt;
}

#if !defined(_WIN32)
/**
 * @brief A login written into a pipe whose read end this holds, on a descriptor above 3 closed on exec; the child gets
 *   it as descriptor 3 (`run_child`), and this process's own descriptor 3 is never touched. Closed when its owner
 *   goes, on every path.
 */
class StagedLogin {
public:
  StagedLogin() = default;
  StagedLogin(const StagedLogin&) = delete;
  StagedLogin& operator=(const StagedLogin&) = delete;

  /** @brief Closes the read end. */
  ~StagedLogin() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }

  /**
   * @brief Writes the framed login into a new pipe and keeps its read end.
   * @param document The login.
   * @return 0, or the error number.
   */
  int stage(const std::string& document) {
    const auto payload = sys::frame_credentials({document});
    if (!payload) {
      return EMSGSIZE;
    }
    int ends[2] = {-1, -1};
    if (::pipe(ends) != 0) {
      return errno;
    }
    // Above 3, so mapping it onto 3 in the child is never a no-op that leaves it closed on exec.
    fd_ = ::fcntl(ends[0], F_DUPFD_CLOEXEC, 4);
    const int lifted = errno;
    ::close(ends[0]);
    if (fd_ < 0) {
      ::close(ends[1]);
      return lifted;
    }
    std::size_t written = 0;
    const int error = write_whole(ends[1], payload->data(), payload->size(), written);
    ::close(ends[1]);
    return error;
  }

  /**
   * @brief The read end.
   * @return The descriptor, or -1 before `stage`.
   */
  int fd() const noexcept {
    return fd_;
  }

private:
  int fd_{-1};
};
#else
/** @brief No login is handed to a driver on Windows: `prepare_fetch` refuses what needs one. */
struct StagedLogin {
  int stage(const std::string&) {
    return ENOSYS;
  }
  int fd() const noexcept {
    return -1;
  }
};
#endif

/**
 * @brief Reads a backtest's outcome file written by the fetch: one JSON object.
 * @param path The file.
 * @return It, or none.
 */
inline std::optional<json::object> read_fetch_outcome(const std::filesystem::path& path) {
  std::string text;
  if (!build::read_file(path, text) || text.size() > (1u << 20)) {
    return std::nullopt;
  }
  boost::system::error_code ec;
  auto parsed = json::parse(text, ec);
  if (ec || !parsed.is_object()) {
    return std::nullopt;
  }
  return std::move(parsed.as_object());
}

/** @brief A backtest's scratch directory, made under the cache and removed with everything in it when this ends. */
class ScratchCopy {
public:
  /**
   * @brief Makes it: `<cache>/cmdatl/backtests/<8 random hex digits>`.
   * @param root The drivers' cache root (`<cache>/cmdatl/drivers`).
   */
  explicit ScratchCopy(const std::string& root) {
    const auto parent = std::filesystem::path(root).parent_path() / "backtests";
    if (make_private_folders(parent) != 0) {
      return;
    }
    std::random_device random;
    std::error_code ec;
    // Another name when one is taken.
    while (path_.empty() && !ec) {
      char name[9];
      std::snprintf(name, sizeof name, "%08x", random());
      if (std::filesystem::create_directory(parent / name, ec)) {
        path_ = parent / name;
      }
    }
  }

  ScratchCopy(const ScratchCopy&) = delete;
  ScratchCopy& operator=(const ScratchCopy&) = delete;

  /** @brief Removes it. */
  ~ScratchCopy() {
    if (!path_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(path_, ec);
    }
  }

  /**
   * @brief Where it is.
   * @return The path, or empty when it could not be made.
   */
  const std::filesystem::path& path() const noexcept {
    return path_;
  }

private:
  std::filesystem::path path_;
};

/**
 * @brief The steps a backtest and an evaluation share before their driver: the settings read, atlc found, and the
 *   settings checked against the program.
 * @param given The settings, sorted by `sort_words`.
 * @param output Where progress goes.
 * @param purpose What the settings are for.
 * @param atlc Set to the atlc found.
 * @param checked Set to the checked settings.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> checked_settings(
  GivenSettings& given, Output& output, spec::Purpose purpose, Atlc& atlc, CheckedSettings& checked
) {
  if (interrupted()) {
    return interrupted_reply();
  }
  if (auto refused = read_given(given)) {
    return refused;
  }
  // After the settings' own checks: finding atlc runs `atlc --version`, which may take a while.
  auto located = locate_atlc();
  if (located.refusal_) {
    return located.refusal_;
  }
  atlc = located.atlc_;
  return check_given(given, atlc.path_, output, purpose, checked);
}

/** @brief What a fetch needs: a broker folder's files or a built-in's traits name to build, the login, its arguments. */
struct Fetch {
  std::optional<auth::AdapterSnapshot> adapter_;
  std::string broker_;
  std::string login_;
  std::vector<std::string> args_;
  /** @brief The broker folder found, the login checked against it (its files moved to `adapter_`); none for a built-in. */
  std::optional<auth::UserBroker> folder_;
  bool demo_{false};
  /** @brief The login's name in the store. */
  std::string name_;
  /** @brief The command that stores it, for a hint. */
  std::string login_command_;
  /** @brief The built-in broker, or null. */
  const builtin::Facts* built_in_{nullptr};
};

/**
 * @brief For a backtest or an evaluation that fetches its bars: the broker folder found and its files read once, and
 *   its options checked; or a built-in broker. No login is read: the build comes first (`fetch_login`).
 * @param given The settings.
 * @param checked The checked settings.
 * @param fetch Set to what the build and the login read need; left empty for a run that does not fetch.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> prepare_fetch(const GivenSettings& given, const CheckedSettings& checked, Fetch& fetch) {
  const auto& fetching = checked.resolved_.fetch_source_;
  const auto* built_in = checked.resolved_.fetch_builtin_;
#if defined(_WIN32)
  const auto& settings = checked.resolved_.args_;
  const std::pair<std::string, std::string> from_stdin("bars.source", "stdin");
  if (checked.resolved_.store_ || std::find(settings.begin(), settings.end(), from_stdin) != settings.end()) {
    return error_reply(
      Exit::FAILED, "unavailable.platform", "on Windows this version reads bars from CSV files only",
      "set bars.source to wide or csv"
    );
  }
#endif
  if (fetching.empty()) {
    return std::nullopt;
  }
  std::string options = "{}";
  fetch.login_command_ = "cmdatl auth login --broker " + fetching;
  if (built_in != nullptr) {
    // The real login, or the demo one where the row says its paper keys read the same bars (Alpaca), so a backtest never
    // needs keys that can spend real money.
    const auto* broker = auth::find_broker(fetching);
    fetch.name_ = auth::login_name(*broker, built_in->demo_bars_);
    fetch.login_command_ += broker->has_demo_ ? (built_in->demo_bars_ ? " --env demo" : " --env real") : "";
    fetch.built_in_ = built_in;
    fetch.broker_ = std::string(built_in->name_);
    fetch.args_ = {"fetch.source=" + fetching, "fetch.options=" + options};
    fetch.args_.push_back("fetch.store_source=" + std::string(built_in->store_source_));
    return std::nullopt;
  }
  auto found = auth::lookup_broker(fetching, checked.resolved_.fetch_adapter_, spec_reader());
  if (found.found_ != auth::BrokerFound::FOLDER) {
    return auth::broker_refusal(found);
  }
  const auto errors = spec::fetch_options(checked.resolved_, found.folder_->options_, options);
  if (!errors.empty()) {
    return settings_refusal(errors, given.spec_);
  }
  const auto& entry = found.folder_->entry_;
  const bool spec = found.folder_->snapshot_.spec_;
  if (spec) {
    // The bars are quoted in the spec's market: a replay in another would date and price them wrongly.
    const auto& args = checked.resolved_.args_;
    const auto market = std::find_if(args.begin(), args.end(), [](const auto& arg) {
      return arg.first == "replay.market";
    });
    const auto& quoted = found.folder_->market_;
    if (market == args.end() || quoted.empty() || market->second != quoted) {
      const auto says = quoted.empty() ? std::string("none of cmdatl's markets") : "\"" + quoted + "\"";
      return settings_refusal(
        {spec::Error::nowhere("`replay.market`: the spec " + checked.resolved_.fetch_adapter_ + " quotes " + says)},
        given.spec_
      );
    }
    fetch.demo_ = !entry.has_real_;
  }
  fetch.name_ = auth::login_name(entry, fetch.demo_);
  if (spec && entry.has_demo_) {
    fetch.login_command_ += fetch.demo_ ? " --env demo" : " --env real";
  }
  fetch.login_command_ += " --adapter " + found.folder_->folder_.string();
  fetch.args_ = {"fetch.source=" + fetching, "fetch.options=" + options};
  if (spec) {
    fetch.args_.push_back(std::string("fetch.env=") + (fetch.demo_ ? "demo" : "real"));
  }
  fetch.adapter_ = std::move(found.folder_->snapshot_);
  fetch.folder_ = std::move(found.folder_);
  return std::nullopt;
}

/**
 * @brief The fetch's login, read after the driver is built: a built-in broker's, or a broker folder's checked against
 *   the files that were compiled.
 * @param output Where progress goes.
 * @param fetch What `prepare_fetch` set; its login is set here.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> fetch_login(Output& output, Fetch& fetch) {
  if (fetch.args_.empty()) {
    return std::nullopt;
  }
  const auto& name = fetch.name_;
  auth::StoreAnswer answer;
  std::string kind = "store";
  std::string hint;
  bool hooked = false;
#if defined(CMDATL_RUN_TEST_HOOKS)
  // Test builds only: the login from a file, and the system's store never opened.
  if (const auto file = variable("CMDATL_TEST_FETCH_LOGIN")) {
    hooked = true;
    answer.status_ = build::read_file(*file, answer.value_) ? auth::StoreStatus::OK : auth::StoreStatus::NOT_FOUND;
  }
#endif
  if (!hooked) {
    const auto store = auth::open_store(auth::interaction_allowed(0));
    if (store == nullptr) {
      return auth::no_store_reply();
    }
    kind = store->kind();
    answer = store->get(name);
    if (answer.status_ == auth::StoreStatus::NOT_FOUND) {
      hint = store->missing_hint(name);
    }
  }
  if (answer.status_ == auth::StoreStatus::NOT_FOUND) {
    return error_reply(
      Exit::FAILED, "auth.not_found", "no login " + name + " in the credential store: the backtest fetches with it",
      hint.empty() ? "the operator runs " + fetch.login_command_ : hint
    );
  }
  if (answer.status_ != auth::StoreStatus::OK) {
    return auth::store_failure(kind, answer.status_, answer.detail_);
  }
  if (fetch.built_in_ != nullptr) {
    fetch.login_ = std::move(answer.value_);
    output.progress("cmdatl: fetching through " + std::string(fetch.built_in_->display_) + " with the login " + name);
    return std::nullopt;
  }
  if (!fetch.folder_ || !fetch.adapter_) {
    return error_reply(Exit::FAILED, "internal.error", "the fetch names neither a built-in broker nor a broker folder");
  }
  if (auto refused = auth::folder_login(answer.value_, name, *fetch.folder_, fetch.demo_, fetch.login_)) {
    return refused;
  }
  output.progress(
    "cmdatl: fetching through the broker folder " + fetch.adapter_->folder_ + " (" +
    build::adapter_digest(*fetch.adapter_) + ")"
  );
  return std::nullopt;
}

/** @brief The backtest driver's exit for a compiled program that reads the book without `replay.undefined_book`. */
inline constexpr int BOOK_REFUSED_EXIT = 5;

/**
 * @brief The reply to a driver that refused a compiled book-reading program (exit `BOOK_REFUSED_EXIT`): it connected to
 *   nothing and replayed nothing; nothing for any other end.
 * @param ran The driver's end.
 * @return The reply, or nothing.
 */
inline std::optional<Reply> book_unavailable(const ChildResult& ran) {
  if (ran.kind_ != ChildResult::Kind::FINISHED || ran.signaled_ || ran.code_ != BOOK_REFUSED_EXIT) {
    return std::nullopt;
  }
  return error_reply(
    Exit::PROGRAM, "program.book_unavailable",
    "the compiled program reads bid_price, bid_quantity, ask_price or ask_quantity, and bars from history carry no "
    "book",
    "set replay.undefined_book = true to replay it with the four undefined"
  );
}

/**
 * @brief What a successful fetch's `fetched` says of its bars: the history is the source's as of the fetch, revisions
 *   included, and the store as of it can hold more than it.
 * @param fetch The fetch.
 * @return The caveat.
 */
inline std::string fetched_caveat(const Fetch& fetch) {
  return "the bars are the " + std::string(fetch.adapter_ ? "broker folder" : "broker") +
    "'s history as of fetched_at, revised values included; bars.source = \"store\" with bars.as_of = fetched_at "
    "reads the store as it stood after this fetch, which can hold bars this fetch did not return (an older history, "
    "or bars an earlier fetch had)";
}

/**
 * @brief The reply to a fetch that failed (the driver's exit 3), with the outcome it wrote; nothing for any other end.
 * @param ran The driver's end.
 * @param fetched The outcome, if read.
 * @param source The fetch's `bars.source`.
 * @return The reply, or nothing.
 */
inline std::optional<Reply> fetch_failure(
  const ChildResult& ran, std::optional<json::object>& fetched, const std::string& source
) {
  if (ran.kind_ != ChildResult::Kind::FINISHED || ran.signaled_ || ran.code_ != 3) {
    return std::nullopt;
  }
  std::string message = "the fetch through " + source + " failed";
  const json::object* error = nullptr;
  if (fetched && fetched->contains("error") && fetched->at("error").is_object()) {
    error = &fetched->at("error").as_object();
  }
  if (error != nullptr && error->contains("message") && error->at("message").is_string()) {
    message += ": " + std::string(error->at("message").as_string());
  }
  auto reply = error_reply(
    Exit::FAILED, "fetch.failed", message,
    "check the login (cmdatl auth status) and the broker or broker folder; bars already fetched stay in the store"
  );
  if (fetched) {
    reply.body_["fetched"] = std::move(*fetched);
  }
  return reply;
}

/**
 * @brief The backtest driver, built once per program shape and copied into a scratch directory, and its arguments; a
 *   broker folder's history is read from the store it is fetched into.
 * @param given The settings.
 * @param checked The checked settings.
 * @param atlc The atlc found.
 * @param fetch What a fetch builds with: a broker folder's files, or a built-in broker.
 * @param output Where progress goes.
 * @param scratch Set to the scratch directory that holds the copy.
 * @param argv Set to the driver and its arguments.
 * @return The refusal, or nothing.
 */
inline std::optional<Reply> driver_argv(
  const GivenSettings& given, const CheckedSettings& checked, const Atlc& atlc, const Fetch& fetch, Output& output,
  std::optional<ScratchCopy>& scratch, std::vector<std::string>& argv
) {
#if defined(CMDATL_RUN_TEST_HOOKS)
  // Test builds only: a stand-in driver instead of the build, so the reply's mapping is tested without CMake.
  if (const auto stand_in = variable("CMDATL_TEST_BACKTEST_DRIVER")) {
    argv.push_back(*stand_in);
  }
#endif
  if (argv.empty()) {
    const auto root = build::cache_root();
    if (!root) {
      return error_reply(
#if defined(_WIN32)
        Exit::FAILED, "cache.unavailable", "neither XDG_CACHE_HOME nor LOCALAPPDATA is an absolute path"
#else
        Exit::FAILED, "cache.unavailable", "neither XDG_CACHE_HOME nor HOME names an absolute directory"
#endif
      );
    }
    scratch.emplace(*root);
    if (scratch->path().empty()) {
      return error_reply(
        Exit::FAILED, "cache.unavailable", "a scratch directory for the backtest cannot be made under " + *root
      );
    }
    build::Request request{
      atlc.path_,
      atlc.version_,
      given.program_,
      checked.info_.program_.struct_,
      checked.resolved_.indicators_,
    };
    request.kind_ = build::DriverKind::BACKTEST;
    request.store_ = checked.resolved_.store_;
    request.duckdb_ = checked.resolved_.duckdb_;
    request.fill_header_ = checked.resolved_.fill_header_;
    request.fill_function_ = checked.resolved_.fill_function_;
    request.header_ = checked.resolved_.header_;
    request.program_measures_ = checked.info_.program_.measures_;
    request.measures_ = checked.resolved_.measures_;
    request.adapter_ = fetch.adapter_;
    request.broker_ = fetch.broker_;
    const auto progress = [&output](const std::string& line) {
      output.progress(line);
    };
    if (auto failed = build::build_driver(request, scratch->path(), progress)) {
      return failed;
    }
    if (interrupted()) {
      return interrupted_reply();
    }
    argv.push_back((scratch->path() / "driver").string());
  }
  const bool fetching = !checked.resolved_.fetch_source_.empty();
  for (const auto& [key, value] : checked.resolved_.args_) {
    // A broker folder's history is read from the store it is fetched into; how many bars and of which interval are
    // the fetch's.
    if (fetching && key == "bars.source") {
      argv.push_back("bars.source=store");
    } else if (fetching && (key == "bars.count" || key == "bars.interval")) {
      argv.push_back("fetch." + key.substr(5) + "=" + value);
    } else {
      argv.push_back(key + "=" + value);
    }
  }
  return std::nullopt;
}

/**
 * @brief Whether two output paths name one file: the same path once links in it are resolved, or the same file.
 * @param a One path.
 * @param b The other.
 * @return Whether writing one would overwrite the other.
 */
inline bool same_output(const std::filesystem::path& a, const std::filesystem::path& b) {
  std::error_code error;
  auto resolved = [&error](const std::filesystem::path& path) {
    auto canonical = std::filesystem::weakly_canonical(path, error);
    // libstdc++ returns a relative, unnormalized path when the tail does not exist (`no/../x`, `./x`).
    return std::filesystem::absolute(error ? path : canonical).lexically_normal();
  };
  if (resolved(a) == resolved(b)) {
    return true;
  }
  // Hard links: two paths, one file.
  return std::filesystem::equivalent(a, b, error) && !error;
}

/**
 * @brief `strategy backtest TARGET [KEY=VALUE]... [--fills FILE] [--equity FILE]`; see the file comment.
 * @param invocation The arguments.
 * @param output Where progress goes: cmdatl's first line, then atlc's and the build's and the driver's stderr lines.
 * @return The reply.
 */
inline Reply backtest_reply(const Invocation& invocation, Output& output) {
  GivenSettings given;
  if (auto refused = sort_words(target_and_settings(invocation), given)) {
    return std::move(*refused);
  }
  // Before anything runs: the equity file, written second, would replace the fills file.
  if (
    invocation.has("fills") && invocation.has("equity") &&
    same_output(invocation.get("fills"), invocation.get("equity"))
  ) {
    return error_reply(
      Exit::USAGE, "usage.bad_value", "--fills and --equity name the same file: " + invocation.get("fills"),
      "give --fills and --equity different files"
    );
  }
  output.progress("cmdatl: replaying " + given.target_);
  Atlc atlc;
  CheckedSettings checked;
  if (auto refused = checked_settings(given, output, spec::Purpose::BACKTEST, atlc, checked)) {
    return std::move(*refused);
  }
  const auto& fetching = checked.resolved_.fetch_source_;
  Fetch fetch;
  if (auto refused = prepare_fetch(given, checked, fetch)) {
    return std::move(*refused);
  }
  std::vector<std::string> argv;
  std::optional<ScratchCopy> scratch;
  if (auto failed = driver_argv(given, checked, atlc, fetch, output, scratch, argv)) {
    return std::move(*failed);
  }
  // The login after the build, so a driver the library cannot compile never asks the credential store.
  if (auto refused = fetch_login(output, fetch)) {
    return std::move(*refused);
  }
  const auto outcome = (scratch ? scratch->path() : std::filesystem::temp_directory_path()) / "fetch.json";
  if (!fetching.empty()) {
    argv.insert(argv.end(), fetch.args_.begin(), fetch.args_.end());
    argv.push_back("fetch.outcome=" + outcome.string());
  }
  std::string fills;
  if (invocation.has("fills")) {
    fills = std::filesystem::absolute(invocation.get("fills")).string();
    argv.push_back("output.fills=" + fills);
  }
  std::string equity;
  if (invocation.has("equity")) {
    equity = std::filesystem::absolute(invocation.get("equity")).string();
    argv.push_back("output.equity=" + equity);
  }
  // The login on descriptor 3 for the driver only: a pipe made after the build (no build child sees it), mapped onto 3
  // in the driver alone, and closed here once the driver has ended, on every path.
  StagedLogin staged;
  if (!fetching.empty()) {
    if (const int error = staged.stage(fetch.login_)) {
      return error_reply(
        Exit::FAILED, "replay.failed",
        "the login could not be handed to the driver: " + std::string(std::strerror(error))
      );
    }
  }
  const auto ran = run_child(
    argv,
    [&output](const std::string& line) {
      output.progress(line);
    },
    nullptr, staged.fd()
  );
  if (auto refused = book_unavailable(ran)) {
    return std::move(*refused);
  }
  std::optional<json::object> fetched;
  if (!fetching.empty()) {
    fetched = read_fetch_outcome(outcome);
    if (auto failed = fetch_failure(ran, fetched, fetching)) {
      return std::move(*failed);
    }
  }
  json::object report;
  if (auto failed = replay_outcome(ran, report)) {
    return std::move(*failed);
  }
  Reply reply;
  reply.body_["report"] = std::move(report);
  reply.body_["spec"] = given.spec_.empty() ? json::value(nullptr) : json::value(given.spec_);
  reply.body_["program"] = given.program_;
  reply.body_["settings_given"] = settings_given(given);
  reply.body_["atlc"] = atlc.version_;
  if (!fills.empty()) {
    reply.body_["fills"] = fills;
  }
  if (!equity.empty()) {
    reply.body_["equity"] = equity;
  }
  if (fetched) {
    (*fetched)["caveat"] = fetched_caveat(fetch);
    reply.body_["fetched"] = std::move(*fetched);
  }
  return reply;
}

} // namespace cmdatl
