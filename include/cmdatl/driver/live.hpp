#pragma once

// A run's live wiring: the library's runner, journal, recovery, session source and polling loop composed in the order
// the runner requires, then a finalization stage. cmdatl's own code for cmdatl's behaviour, on the library's public
// API: it takes the run's journal as given (one writer per process), states the buying-power currencies, refuses a
// program with `on_fill` before recovery, calls back once just before the loop starts, and after the loop reads the
// broker until the runner has confirmed every order it sent, since a closing pass only sends its cancellations.

#include "../core/runs.hpp"
#include "../system/process.hpp"
#include "./stream.hpp"

#include <algotradelib/live>
#include <algotradelib/mock>
#include <algotradelib/runner>
#include <algotradelib/strategy>

#include <boost/json.hpp>

#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace cmdatl {
namespace driver {

namespace atl = algotradelib;

/** @brief How the wiring ended: the loop's own endings, and the refusals before it started. */
enum class Outcome {
  /** @brief The loop ended, and any closing pass it made got every instruction out. */
  CLEAN,
  /** @brief A stop that closes ran and `closing_complete()` is false. */
  CLOSING_INCOMPLETE,
  /** @brief Recovery halted the runner; nothing was started. */
  RECOVERY_HALTED,
  /**
   * @brief A run budget's run was not taken up for a reason the operator settles (no run to resume, the budget's
   *   currency, a transfer); nothing was started.
   */
  RUN_REFUSED,
  /** @brief An instrument's reference data could not be read; nothing was started. */
  REFERENCE_UNREADABLE,
  /** @brief The program defines `on_fill`, which a live runner never calls; nothing was started. */
  ON_FILL_UNSUPPORTED,
  /** @brief The loop gave up after repeated poll failures. */
  LOOP_ABANDONED,
  /** @brief Local machinery failed during the run (usually a journal write) and the runner halted itself. */
  LOCAL_FAILURE,
  /** @brief The loop stopped placing by itself: an order stayed owed too long with nobody to account for it. */
  OWED_ORDER,
  /** @brief The callback before the loop asked not to start (its start line could not be written). */
  NOT_STARTED,
  /** @brief A signal arrived while a read before the start waited to be tried again; nothing was started. */
  INTERRUPTED,
  /** @brief After the loop, the finalization stage could not show that nothing rests and nothing is owed. */
  OWED_AT_END,
};

/**
 * @brief The outcome as a word, for the run's summary.
 * @param outcome The outcome.
 * @return The word.
 */
inline const char* outcome_name(Outcome outcome) {
  switch (outcome) {
    case Outcome::CLEAN:
      return "clean";
    case Outcome::CLOSING_INCOMPLETE:
      return "closing_incomplete";
    case Outcome::RECOVERY_HALTED:
      return "recovery_halted";
    case Outcome::RUN_REFUSED:
      return "run_refused";
    case Outcome::REFERENCE_UNREADABLE:
      return "reference_unreadable";
    case Outcome::ON_FILL_UNSUPPORTED:
      return "on_fill_unsupported";
    case Outcome::LOOP_ABANDONED:
      return "loop_abandoned";
    case Outcome::LOCAL_FAILURE:
      return "local_failure";
    case Outcome::OWED_ORDER:
      return "owed_order";
    case Outcome::NOT_STARTED:
      return "not_started";
    case Outcome::INTERRUPTED:
      return "interrupted";
    case Outcome::OWED_AT_END:
      return "owed_at_end";
  }
  return "unmapped";
}

/** @brief How many times the finalization stage reads the broker before it gives up. */
inline constexpr int FINAL_ROUNDS = 10;

/** @brief How far the market moves between two finalization reads. */
inline constexpr std::chrono::minutes FINAL_STEP{1};

/** @brief How many times a read before the start is tried again after the broker refused it for its request rate. */
inline constexpr int START_RATE_RETRIES = 2;

/** @brief The wait before a read refused for the request rate is tried again, when the broker named none. */
inline constexpr std::chrono::seconds START_RATE_WAIT{2};

/** @brief The wait before a read whose access token the broker refused for its one-a-minute rule is tried again. */
inline constexpr std::chrono::seconds START_TOKEN_WAIT{61};

/** @brief The longest wait a broker's `retry_after_` may ask for before a start's read is tried again. */
inline constexpr std::chrono::seconds START_RATE_WAIT_LIMIT = START_TOKEN_WAIT;

/** @brief Which refusal ended a read before the start, so the reply can name the wait. */
enum class StartRead {
  /** @brief The read answered, or failed in a way that is not tried again. */
  NONE,
  /** @brief The broker refused it for its request rate, each time it was tried. */
  RATE,
  /** @brief The broker refused the session's access token for its one-a-minute rule, after the session's one wait. */
  TOKEN,
  /** @brief A signal arrived during a wait; the read was not tried again. */
  INTERRUPTED,
  /** @brief The broker asked for a wait above `START_RATE_WAIT_LIMIT`; nothing waited, the read not tried again. */
  LONG_WAIT,
};

/**
 * @brief What a session has used of its waits before the start, and its broker's token-minute rule: one wait for a
 *   second access token refused within a minute (KIS's), where the broker's facts name its code.
 */
struct StartBudget {
  /** @brief Whether the session's wait for the token minute was used. */
  bool token_waited_{false};
  /** @brief The broker's code for a second access token asked within a minute; empty for none (no wait). */
  std::string_view token_minute_code_;
  /** @brief The broker's short name, for the line noted before that wait. */
  std::string_view short_;
};

/**
 * @brief A read before the start's last answer, and the refusal that ended it.
 * @tparam Answer The read's result type.
 */
template <typename Answer>
struct StartAnswer {
  /** @brief The last answer. */
  Answer answer_;
  /** @brief The refusal that ended it; `NONE` when it answered. */
  StartRead refused_{StartRead::NONE};
};

/**
 * @brief Reads, and reads again after a rate or token refusal, within bounds, waiting on the clock between reads.
 *
 * For reads before a run's start and a run's last holdings read only, never for a placement or a cancellation.
 * A refusal for the broker's request rate is read again at most `START_RATE_RETRIES` times per call.
 * Each of those waits is the broker's `retry_after_`, or `START_RATE_WAIT` when it named none or a negative one.
 * A `retry_after_` above `START_RATE_WAIT_LIMIT` is returned at once as `LONG_WAIT`, neither waited nor shortened.
 * A broker's one-token-a-minute refusal (a non-empty `budget.token_minute_code_`) is waited out once per session
 * (`START_TOKEN_WAIT`).
 * A second one on the same session, in this call or a later one, is returned at once.
 * Any other failure is returned at once, and the counts never reset when the kind of refusal changes.
 * Before each wait `note` is given a line saying so; after it, a signal returns `INTERRUPTED` without reading again,
 * unless `signal_ends` is false.
 * @tparam Read A callable returning the library's `Result`.
 * @tparam Clock The clock: `wait_for(duration)`.
 * @tparam Note A callable taking the line, for the operator.
 * @param read The read.
 * @param clock The clock waited on.
 * @param note Told before each wait.
 * @param budget The session's waits already used.
 * @param signal_ends Whether a signal seen after a wait ends the reads; false for a read made while the run stops.
 * @return The last answer and the refusal that ended it.
 */
template <typename Read, typename Clock, typename Note>
auto read_at_start(Read&& read, Clock& clock, Note&& note, StartBudget& budget, bool signal_ends = true)
  -> StartAnswer<std::decay_t<decltype(read())>> {
  auto answer = read();
  int rate_retries = 0;
  while (!answer) {
    const auto& error = answer.error();
    std::chrono::seconds wait{0};
    std::string line;
    if (atl::error_category_is_rate_limit(error.category_)) {
      if (rate_retries == START_RATE_RETRIES) {
        return {std::move(answer), StartRead::RATE};
      }
      wait = error.retry_after_ && *error.retry_after_ >= std::chrono::seconds::zero() ?
        *error.retry_after_ :
        START_RATE_WAIT;
      // Checked before any conversion to the clock's units: a long or unrepresentable delay is never waited.
      if (wait > START_RATE_WAIT_LIMIT) {
        return {std::move(answer), StartRead::LONG_WAIT};
      }
      ++rate_retries;
      line = "cmdatl: the broker refused a read for its request rate; reading again in " +
        std::to_string(wait.count()) + " s (" + std::to_string(rate_retries + 1) + " of " +
        std::to_string(START_RATE_RETRIES + 1) + ")";
    } else if (
      error.category_ == atl::ErrorCategory::AUTHENTICATION && !budget.token_minute_code_.empty() &&
      error.broker_code_ == budget.token_minute_code_
    ) {
      if (budget.token_waited_) {
        return {std::move(answer), StartRead::TOKEN};
      }
      budget.token_waited_ = true;
      wait = START_TOKEN_WAIT;
      line = "cmdatl: " + std::string(budget.short_) +
        " issues one access token a minute and refused this one; reading again in " + std::to_string(wait.count()) +
        " s (Ctrl-C stops; nothing was sent)";
    } else {
      return {std::move(answer), StartRead::NONE};
    }
    note(line);
    clock.wait_for(wait);
    if (signal_ends && interrupted()) {
      return {std::move(answer), StartRead::INTERRUPTED};
    }
    answer = read();
  }
  return {std::move(answer), StartRead::NONE};
}

/**
 * @brief The `next` of a reply whose read before the start stayed refused.
 * @param refused The refusal that ended the read.
 * @param otherwise The `next` for any other failure.
 * @return The `next`.
 */
inline std::string start_read_next(StartRead refused, std::string otherwise) {
  switch (refused) {
    case StartRead::RATE:
      return START_RATE_NEXT;
    case StartRead::TOKEN:
      return START_TOKEN_NEXT;
    case StartRead::LONG_WAIT:
      return START_LONG_WAIT_NEXT;
    case StartRead::NONE:
    case StartRead::INTERRUPTED:
      break;
  }
  return otherwise;
}

/** @brief A budgeted run's figures, read from the runner while `trade_on_rails` holds it; all empty otherwise. */
struct RunView {
  /** @brief How recovery took up the run, or nothing. */
  std::function<std::optional<atl::runner::RunRecoverySummary>()> summary_;
  /** @brief The run's cash, or nothing (no budget, closing, or unknown). */
  std::function<std::optional<atl::Money>()> cash_;
  /** @brief The run's own shares of an instrument, or nothing. */
  std::function<std::optional<atl::Decimal64>(const atl::InstrumentId&)> holding_;
};

/**
 * @brief A budgeted run's figures for an event: `run` (its id, whether it resumed, closing), `run_cash` and
 *   `run_holding` by symbol; null where unknown, nothing without a budget.
 * @param view The run's readers.
 * @param symbols The run's symbols.
 * @param ids Their instruments, in the same order.
 * @param event Where the fields go.
 */
inline void run_fields(
  const RunView& view, const std::vector<std::string>& symbols, const std::vector<atl::InstrumentId>& ids,
  boost::json::object& event
) {
  if (!view.summary_) {
    return;
  }
  const auto summary = view.summary_();
  if (summary) {
    boost::json::object run{
      {"id", summary->id_},
      {"opened", summary->opened_},
      {"resumed", summary->resumed_},
      {"closing", summary->closing_},
      {"transfers_applied", static_cast<std::int64_t>(summary->transfers_applied_)},
    };
    if (summary->closing_) {
      run["next"] = RUN_CLOSING_NEXT;
    }
    event["run_budget"] = std::move(run);
  } else {
    event["run_budget"] = nullptr;
  }
  const auto cash = view.cash_();
  event["run_cash"] = cash ? boost::json::value(cash->amount_.str()) : boost::json::value(nullptr);
  boost::json::object holding;
  for (std::size_t i = 0; i < symbols.size() && i < ids.size(); ++i) {
    const auto held = view.holding_(ids[i]);
    holding[symbols[i]] = held ? boost::json::value(held->str()) : boost::json::value(nullptr);
  }
  event["run_holding"] = std::move(holding);
}

/** @brief One value of the program's `data {}`, published at `at_`, as the run's mock vendor releases it. */
struct DataPoint {
  /** @brief When it was published: the loop receives it at its first data poll at or after this. */
  std::chrono::system_clock::time_point at_;
  /** @brief The value's index in the program's `data {}`. */
  std::size_t name_{0};
  /** @brief The instrument it is for; empty for every instrument. */
  std::optional<atl::InstrumentId> instrument_;
  /** @brief The value; NaN is undefined. */
  double value_{0};
};

/** @brief What the wiring is told: fixed by the driver from the operator's file and the market, never by a run's arguments. */
struct Wiring {
  /** @brief The run's instruments. */
  std::vector<atl::InstrumentId> universe_;
  /** @brief The limits the guard enforces (the rails' `risk_limits` for the run's symbols). */
  atl::strategy::RiskLimits limits_;
  /** @brief How often each kind is polled; every cadence the run needs is stated. */
  atl::runner::PollSchedule schedule_;
  /** @brief The bars' interval: a day for the mock run; a run on a broker's account trades what its spec names. */
  atl::BarInterval interval_{atl::BarInterval::ONE_DAY};
  /** @brief How many bars each bar read asks for: the first read is the history. */
  int bar_count_{1};
  /** @brief How old holdings and the listing may be when a decision is made. */
  std::chrono::nanoseconds maximum_portfolio_age_{std::chrono::seconds(30)};
  /** @brief How old a price band may be before the loop stops clamping to it; none, for a broker without bands. */
  std::optional<std::chrono::nanoseconds> maximum_price_limits_age_;
  /** @brief How long a closing stop waits for the listing and holdings to account for the run's own orders. */
  std::chrono::nanoseconds closing_wait_{std::chrono::seconds(60)};
  /**
   * @brief The market's session window, which the loop derives dates in, and phases where the broker states no session
   *   hours.
   */
  atl::strategy::SessionWindow window_{atl::strategy::SessionWindow::krx()};
  /** @brief The calendar's country. */
  atl::Country country_{atl::Country::KR};
  /** @brief The account's currency, whose buying power the guard reads. */
  atl::Currency currency_{atl::Currency::krw()};
  /** @brief How a budgeted runner takes up the account's run; none: a new run (the library's default). */
  std::optional<atl::runner::RunOpening> opening_;
  /** @brief Filled with readers of the run's figures after recovery, emptied before `trade_on_rails` returns. */
  RunView* run_view_{nullptr};
  /** @brief How long an order may stay owed with nobody able to account for it; the loop's own default, stated. */
  std::chrono::nanoseconds owed_order_limit_{std::chrono::minutes(10)};
  /** @brief The venue an order is sent to. */
  atl::Venue default_route_{atl::Venue::UNSPECIFIED};
  /** @brief The program's data values, read by the loop's data poll (`schedule_.data_`); empty without `data {}`. */
  std::vector<DataPoint> data_;
  /** @brief How many times the finalization stage reads the broker before it gives up. */
  int final_rounds_{FINAL_ROUNDS};
  /** @brief The wait before each finalization read. */
  std::chrono::nanoseconds final_step_{FINAL_STEP};
  /** @brief Told, when it happens, of each wait before a reference read is tried again; may be empty. */
  std::function<void(const std::string&)> start_note_;
  /** @brief The market-data session's waits before the start, shared with the driver's own reads; none, its own. */
  StartBudget* start_budget_{nullptr};
  /**
   * @brief On intraday bars, given the runner's decided-in and current sessions once it is bound, and empty functions
   *   before `trade_on_rails` returns; may be empty.
   */
  std::function<void(
    std::function<std::optional<atl::strategy::MarketSession>()>,
    std::function<std::optional<atl::strategy::MarketSession>()>
  )>
    session_to_boundary_;
  /** @brief Whether the boundary refused to cancel an order (number, rest of reference) as another's; may be empty. */
  std::function<bool(const std::string&, const std::string&)> withheld_;
  /**
   * @brief With a depth stream, set to copy the source's book counts into `*book_counts_` while the source lives, called
   *   once more and emptied before `trade_on_rails` returns; may be null.
   */
  std::function<void()>* book_sync_{nullptr};
  /** @brief Where `book_sync_` copies the counts; may be null. */
  BookCounts* book_counts_{nullptr};
};

/** @brief The library's source with `Stream`, named through a pack so a driver without one builds on old libraries. */
template <typename Stream, typename... Args>
struct SourceFor {
  using type = atl::live::SessionSource<Args..., Stream>;
};

/** @brief The three-parameter source. */
template <typename... Args>
struct SourceFor<NoOrderStream, Args...> {
  using type = atl::live::SessionSource<Args...>;
};

/** @brief Builds `Source`, handing it `*stream` unless `Stream` is `NoOrderStream`. */
template <typename Source, typename Stream, typename Session, typename MarketData>
Source source_of(Session& session, MarketData& market_data, Stream* stream, std::vector<atl::InstrumentId> universe) {
  if constexpr (std::is_same<Stream, NoOrderStream>::value) {
    static_cast<void>(stream);
    return Source(session, market_data, std::move(universe));
  } else {
    return Source(session, market_data, *stream, std::move(universe));
  }
}

/**
 * @brief Whether a closing pass is complete but for the cancellations the boundary refused as another's.
 * @tparam Tag The broker's tag.
 * @param report The loop's report.
 * @param working The runner's working orders after the loop.
 * @param withheld The boundary's answer per order reference; empty: nothing is taken off.
 * @return Whether the closing pass is complete but for those.
 */
template <typename Tag>
bool closing_complete_beside(
  const atl::runner::LoopReport& report, const std::vector<atl::WorkingOrder<Tag>>& working,
  const std::function<bool(const std::string&, const std::string&)>& withheld
) {
  std::size_t others = 0;
  for (const auto& row : working) {
    if (!row.reserved_ && withheld && withheld(row.ref_.primary_, row.ref_.secondary_)) {
      ++others;
    }
  }
  if (others == 0 || others > report.closing_rejected_) {
    return report.closing_complete();
  }
  auto counted = report;
  counted.closing_rejected_ -= others;
  return counted.closing_complete();
}

/** @brief How the wiring ended, and the loop's report when the loop ran. */
struct Traded {
  /** @brief The outcome. */
  Outcome outcome_{Outcome::CLEAN};
  /** @brief The loop's report, when it ran. */
  std::optional<atl::runner::LoopReport> report_;
  /** @brief What went wrong, in the library's words, when anything did. */
  std::string detail_;
  /** @brief How many finalization rounds ran. */
  int final_rounds_{0};
  /** @brief Targets the strategy did not submit because it could not price them (atlc's `pricing_refusals()`). */
  std::size_t pricing_refused_{0};
  /** @brief With `REFERENCE_UNREADABLE`, the refusal that ended the read. */
  StartRead start_read_{StartRead::NONE};
  /** @brief With `RUN_REFUSED`, the library's kind. */
  atl::runner::RunRefusal run_refusal_{atl::runner::RunRefusal::NONE};
};

// Whether a strategy counts the targets it could not price, as atlc's generated strategies do.
template <typename Strategy, typename = void>
struct counts_pricing_refusals : std::false_type {};

template <typename Strategy>
struct counts_pricing_refusals<
  Strategy, std::void_t<decltype(std::declval<const Strategy&>().pricing_refusals().total())>
> : std::true_type {};

/**
 * @brief Trades a strategy on a session through its journal, in the order the runner requires: bind through the
 *   journal; refuse `on_fill`; recover; read each instrument's reference data; build the source on the journal with the
 *   bar query and the buying-power currencies; build and configure the loop; call `on_ready`; run; then finalize:
 *   close the session to placements and read holdings and the order list, one market minute apart, until the runner
 *   owes nothing, `nothing_rests` holds and no local failure stands; map the ending.
 *
 * **This places orders**, through the session (the run's placement boundary).
 * Exceptions from the clock (the bound, a halted market) and the session propagate: the caller treats them as an
 * unknown outcome.
 * @tparam Strategy The strategy type.
 * @tparam Session The session type, with `close()` stopping later placements.
 * @tparam MarketData The market-data session type.
 * @tparam Journal The journal: `runner::FileJournal`, or a journal forwarding to it (`NotifyingJournal`).
 * @tparam Clock The clock: `now()`, `monotonic_now()` and `wait_for(duration)`.
 * @tparam Ready A callable returning `bool`: whether to start the loop (false ends with `NOT_STARTED`, nothing sent).
 * @tparam Rests A callable returning `bool`: whether the broker's own list shows no working order.
 * @tparam Closed A callable, called when the session has been closed to placements.
 * @tparam Stream The broker's order stream (`MaskedStream`), or `NoOrderStream`.
 * @param session The session.
 * @param market_data The session reference data, quotes, bars and the calendar are read from: `session` itself, or one
 *   that cannot trade.
 * @param journal The run's journal, already opened as the process's one writer.
 * @param strategy The strategy, configured.
 * @param wiring The settings.
 * @param stop The stop source the loop reads.
 * @param clock The clock, shared by the runner and the loop.
 * @param on_ready Called once, after recovery and reference data, just before the loop.
 * @param nothing_rests Whether no order the run must still see go rests, read once a round while nothing is owed.
 * @param on_closed Called once, right after the session is closed to placements.
 * @param err Where the recovery and the loop's report are printed for the operator.
 * @param stream The order stream, started at the first poll and stopped by the caller; null without one.
 * @return How it ended.
 */
template <
  typename Strategy, typename Session, typename MarketData, typename Journal, typename Clock, typename Ready,
  typename Rests, typename Closed, typename Stream = NoOrderStream
>
Traded trade_on_rails(
  Session& session, MarketData& market_data, Journal& journal, Strategy strategy, const Wiring& wiring,
  atl::runner::StopSource& stop, Clock clock, Ready&& on_ready, Rests&& nothing_rests, Closed&& on_closed,
  std::ostream& err, Stream* stream = nullptr
) {
  Traded traded;
  // One clock for the loop and the journal: lines are stamped, and recovery's sweep asks the broker about, the market's
  // times.
  atl::runner::ClockReference<Clock> shared_clock(clock);
  // Through the journal: without it an order in flight when the process dies leaves no trace.
  auto bound = atl::live::bind_journaled(
    session, journal, std::move(strategy), wiring.limits_, atl::live::default_series_capacity, wiring.default_route_,
    shared_clock
  );
  // A live runner never calls on_fill: such a program would silently skip its own logic. Refused before recovery,
  // since binding sent nothing.
  if constexpr (decltype(bound)::on_fill_never_fires) {
    traded.outcome_ = Outcome::ON_FILL_UNSUPPORTED;
    traded.detail_ = "the program defines on_fill, which a live runner never calls";
    return traded;
  }
  if (wiring.limits_.run_budget_ && wiring.opening_) {
    bound.set_run_opening(*wiring.opening_);
  }
  // On intraday bars the library's intraday policy; a daily run keeps the runner's default.
  struct TakeSessionBack {
    const Wiring* wiring_;
    ~TakeSessionBack() {
      if (wiring_ != nullptr && wiring_->session_to_boundary_) {
        wiring_->session_to_boundary_({}, {});
      }
    }
  } take_session_back{nullptr};
  if (atl::bar_interval_length(wiring.interval_)) {
    bound.set_intraday_live(true);
    if (wiring.session_to_boundary_) {
      wiring.session_to_boundary_(
        [&bound]() {
          return bound.batch_session();
        },
        [&bound]() {
          return bound.session_now();
        }
      );
      take_session_back.wiring_ = &wiring;
    }
  }
  // Whatever a previous process left owed is withheld until the broker's lists resolve it.
  const auto recovery = atl::runner::recover_runner(bound, journal);
  err << "recovery: " << bound.obligations().size() << " placement(s) owed after restore\n";
  // The run's refusals the operator settles; damage and an unwritten opening halt, below.
  if (wiring.limits_.run_budget_) {
    using Kind = atl::runner::RunRefusal;
    const auto& run = bound.run_recovery();
    if (
      run && !run->opened_ &&
      (run->refusal_ == Kind::NO_RUN || run->refusal_ == Kind::CURRENCY || run->refusal_ == Kind::TRANSFER)
    ) {
      traded.outcome_ = Outcome::RUN_REFUSED;
      traded.run_refusal_ = run->refusal_;
      traded.detail_ = run->refused_;
      return traded;
    }
  }
  if (const auto failure = bound.local_failure()) {
    traded.outcome_ = Outcome::RECOVERY_HALTED;
    traded.detail_ = *failure;
    err << "HALTED: " << *failure << '\n';
    return traded;
  }
  (void)recovery;
  struct Unview {
    RunView* view_;
    ~Unview() {
      if (view_ != nullptr) {
        *view_ = RunView{};
      }
    }
  } unview{wiring.run_view_};
  if (wiring.run_view_ != nullptr && wiring.limits_.run_budget_) {
    wiring.run_view_->summary_ = [&bound]() {
      return bound.run_recovery();
    };
    wiring.run_view_->cash_ = [&bound]() {
      return bound.run_cash();
    };
    wiring.run_view_->holding_ = [&bound](const atl::InstrumentId& id) {
      return bound.run_holding(id);
    };
  }
  // Lot size and price grid, once: no order can be priced without them, and the loop does not poll them.
  // Read again after a rate or token refusal, within bounds, before anything is started.
  StartBudget own_budget;
  auto& budget = wiring.start_budget_ != nullptr ? *wiring.start_budget_ : own_budget;
  const auto note = [&wiring](const std::string& line) {
    if (wiring.start_note_) {
      wiring.start_note_(line);
    }
  };
  for (const auto& instrument : wiring.universe_) {
    auto reference = read_at_start(
      [&market_data, &instrument]() {
        return market_data.instrument(instrument);
      },
      shared_clock, note, budget
    );
    if (reference.refused_ == StartRead::INTERRUPTED) {
      traded.outcome_ = Outcome::INTERRUPTED;
      traded.detail_ = "a signal arrived while reference data for " + instrument.symbol_ + " waited to be read again";
      return traded;
    }
    if (!reference.answer_) {
      traded.outcome_ = Outcome::REFERENCE_UNREADABLE;
      traded.detail_ = "reference data for " + instrument.symbol_ + ": " + reference.answer_.error().message_;
      traded.start_read_ = reference.refused_;
      return traded;
    }
    if (const auto& currency = reference.answer_.value().currency_; !(currency == wiring.currency_)) {
      traded.outcome_ = Outcome::REFERENCE_UNREADABLE;
      traded.detail_ = "reference data for " + instrument.symbol_ + ": in " + currency.str() + ", not the account's " +
        wiring.currency_.str();
      return traded;
    }
    bound.context().set_instrument(std::move(reference.answer_.value()));
  }
  // The journal resolves recovered instruments; the currencies let the guard read buying power.
  using Source = typename SourceFor<Stream, Session, Journal, MarketData>::type;
  Source source = source_of<Source>(session, market_data, stream, wiring.universe_);
  source.set_journal(journal);
  source.set_bar_query(wiring.interval_, wiring.bar_count_);
  source.set_calendar_country(wiring.country_);
  source.set_buying_power_currencies({wiring.currency_});
#if defined(CMDATL_DEPTH_STREAM)
  // The book counts by value, so the end and a pending `book_missing` outlive the source.
  struct BookSync {
    std::function<void()>* sync_;
    ~BookSync() {
      if (sync_ != nullptr && *sync_) {
        // The last copy is best effort: an allocation failing here leaves the counts of the slice before.
        try {
          (*sync_)();
        } catch (...) {
        }
        *sync_ = {};
      }
    }
  } book_sync{nullptr};
  if constexpr (atl::is_depth_stream<Stream>) {
    if (wiring.book_sync_ != nullptr && wiring.book_counts_ != nullptr) {
      *wiring.book_sync_ = [&source, counts = wiring.book_counts_]() {
        counts->attached_ = source.tops_attached();
        counts->missing_ = source.tops_missing();
        if (!counts->first_missing_ && source.first_missing()) {
          const auto& first = *source.first_missing();
          counts->first_missing_ = std::make_pair(first.instrument_.symbol_, first.period_end_);
        }
      };
      book_sync.sync_ = wiring.book_sync_;
    }
  }
#endif
  atl::runner::PollingLoop<decltype(bound), decltype(source), atl::runner::ClockReference<Clock>> loop(
    bound, source, wiring.schedule_, shared_clock
  );
  // Every age stated, and the market's own window. No control file: the driver stops on a signal.
  loop.set_maximum_portfolio_age(wiring.maximum_portfolio_age_);
  loop.set_maximum_price_limits_age(wiring.maximum_price_limits_age_);
  loop.set_closing_wait(wiring.closing_wait_);
  loop.set_owed_order_limit(wiring.owed_order_limit_);
  loop.set_session_window(wiring.window_);
  if constexpr (decltype(bound)::takes_records) {
    // The run's mock vendor: each value released at the first data poll at or after its time, stamped by the loop.
    using Record = typename decltype(bound)::DataRecord;
    std::vector<typename atl::mock::DataFeed<Record>::Entry> entries;
    for (const auto& point : wiring.data_) {
      Record record;
      record.name_ = point.name_;
      record.instrument_ = point.instrument_;
      record.value_ = point.value_;
      entries.emplace_back(point.at_, record);
    }
    loop.set_data_poll(atl::mock::DataFeed<Record>(std::move(entries)));
  }
  if (!on_ready()) {
    traded.outcome_ = Outcome::NOT_STARTED;
    traded.detail_ = "the run did not start";
    return traded;
  }
  traded.report_ = loop.run(stop, 0);
  const auto& report = *traded.report_;
  if constexpr (counts_pricing_refusals<std::decay_t<decltype(bound.strategy())>>::value) {
    traded.pricing_refused_ = static_cast<std::size_t>(bound.strategy().pricing_refusals().total());
  }
  err
    << "loop: " << report.iterations_ << " iteration(s), " << report.blocked_ << " blocked, " << report.plans_withheld_
    << " plan(s) withheld, " << report.orders_guard_refused_ << " refused by the guard, "
    << report.orders_binding_refused_ << " refused before sending, final gate "
    << (report.final_gate_ ? atl::strategy::halt_reason_name(*report.final_gate_) : std::string_view("none"))
    << ", closing wait " << std::chrono::duration_cast<std::chrono::milliseconds>(report.closing_waited_).count()
    << " ms" << (report.closing_wait_expired_ ? " (expired)" : "") << '\n';
  // A failed journal write is the most urgent: what the runner was sending is unknown.
  if (const auto failure = bound.local_failure()) {
    traded.outcome_ = Outcome::LOCAL_FAILURE;
    traded.detail_ = *failure;
    err << "LOCAL FAILURE: " << *failure << '\n';
    return traded;
  }
  if (report.abandoned_) {
    traded.outcome_ = Outcome::LOOP_ABANDONED;
    return traded;
  }
  const bool closing = report.stopped_by_ && atl::runner::stop_intent_closes(*report.stopped_by_);
  if (closing && !closing_complete_beside(report, bound.context().portfolio().working_, wiring.withheld_)) {
    traded.outcome_ = Outcome::CLOSING_INCOMPLETE;
    return traded;
  }
  if (report.owed_stop_) {
    traded.outcome_ = Outcome::OWED_ORDER;
    return traded;
  }
  // Finalization: a closing pass sends its cancellations and confirms nothing, so the journal still owes a withdrawn
  // order until the history is read. Nothing is placed from here on.
  session.close();
  on_closed();
  std::optional<bool> rests_clear;
  const auto settled_now = [&]() {
    rests_clear.reset();
    if (!bound.obligations().empty() || bound.local_failure()) {
      return false;
    }
    rests_clear = nothing_rests();
    return *rests_clear;
  };
  bool settled = settled_now();
  while (!settled && traded.final_rounds_ < wiring.final_rounds_ && !bound.local_failure()) {
    ++traded.final_rounds_;
    shared_clock.wait_for(wiring.final_step_);
    (void)source.poll(atl::runner::PollKind::HOLDINGS, bound);
    (void)source.poll(atl::runner::PollKind::WORKING_ORDERS, bound);
    settled = settled_now();
  }
  err << "finalization: " << traded.final_rounds_ << " round(s), " << bound.obligations().size() << " owed\n";
  if (const auto failure = bound.local_failure()) {
    traded.outcome_ = Outcome::LOCAL_FAILURE;
    traded.detail_ = *failure;
    err << "LOCAL FAILURE: " << *failure << '\n';
    return traded;
  }
  if (!settled) {
    const bool clear = rests_clear ? *rests_clear : nothing_rests();
    traded.outcome_ = Outcome::OWED_AT_END;
    traded.detail_ = std::to_string(bound.obligations().size()) + " order(s) owed, " +
      (clear ? "none resting" : "one of the run's may still rest, listed or unseen") + " after " +
      std::to_string(traded.final_rounds_) + " finalization round(s)";
    return traded;
  }
  traded.outcome_ = Outcome::CLEAN;
  return traded;
}

/**
 * @brief `trade_on_rails` with the market data read through the trading session itself.
 * @tparam Strategy The strategy type.
 * @tparam Session The session type.
 * @tparam Journal The journal.
 * @tparam Clock The clock.
 * @tparam Ready Called before the loop.
 * @tparam Rests Whether nothing rests.
 * @tparam Closed Called once the session is closed.
 * @param session The session.
 * @param journal The run's journal.
 * @param strategy The strategy.
 * @param wiring The settings.
 * @param stop The stop source.
 * @param clock The clock.
 * @param on_ready Called once before the loop.
 * @param nothing_rests Whether the broker's list shows no working order.
 * @param on_closed Called once the session is closed to placements.
 * @param err Where the recovery and the loop's report go.
 * @return How it ended.
 */
template <
  typename Strategy, typename Session, typename Journal, typename Clock, typename Ready, typename Rests, typename Closed
>
Traded trade_on_rails(
  Session& session, Journal& journal, Strategy strategy, const Wiring& wiring, atl::runner::StopSource& stop,
  Clock clock, Ready&& on_ready, Rests&& nothing_rests, Closed&& on_closed, std::ostream& err
) {
  return trade_on_rails(
    session, session, journal, std::move(strategy), wiring, stop, clock, std::forward<Ready>(on_ready),
    std::forward<Rests>(nothing_rests), std::forward<Closed>(on_closed), err
  );
}

} // namespace driver
} // namespace cmdatl
