#pragma once

// A run's live wiring: the library's steps of a live run (`live::LiveRun`), with cmdatl's own code between them.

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

/** @brief The outcome of a library ending. */
inline Outcome outcome_of(atl::live::RunEnd end) {
  using End = atl::live::RunEnd;
  switch (end) {
    case End::CLEAN:
      return Outcome::CLEAN;
    case End::ON_FILL_UNSUPPORTED:
      return Outcome::ON_FILL_UNSUPPORTED;
    case End::RUN_REFUSED:
      return Outcome::RUN_REFUSED;
    case End::RECOVERY_HALTED:
      return Outcome::RECOVERY_HALTED;
    case End::REFERENCE_UNREADABLE:
      return Outcome::REFERENCE_UNREADABLE;
    case End::NOT_FINISHED:
    case End::LOCAL_FAILURE:
      return Outcome::LOCAL_FAILURE;
    case End::LOOP_ABANDONED:
      return Outcome::LOOP_ABANDONED;
    case End::CLOSING_INCOMPLETE:
      return Outcome::CLOSING_INCOMPLETE;
    case End::OWED_ORDER:
      return Outcome::OWED_ORDER;
    case End::OWED_AT_END:
      return Outcome::OWED_AT_END;
    case End::NOT_STARTED:
      return Outcome::NOT_STARTED;
  }
  return Outcome::LOCAL_FAILURE;
}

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

/** @brief How a read before the start is tried again: a rate refusal twice, after its `retry_after_` up to 61 s or 2 s;
 *  the token minute once a session, after 61 s. */
inline constexpr atl::live::StartRetries START_RETRIES{
  2, std::chrono::seconds(2), std::chrono::seconds(61), std::chrono::seconds(61)
};

/** @brief Which refusal ended a read before the start, so the reply can name the wait. */
using StartRead = atl::live::StartRead;

/** @brief A read before the start's last answer, and the refusal that ended it. */
template <typename Answer>
using StartAnswer = atl::live::StartAnswer<Answer>;

/** @brief A session's token wait (`live::StartBudget`), and its broker's short name for the line noted before it. */
struct StartBudget : atl::live::StartBudget {
  /** @brief The broker's short name. */
  std::string_view short_;
};

/**
 * @brief The line noted before a wait.
 * @param wait The wait.
 * @param broker The broker's short name.
 * @return The line.
 */
inline std::string start_wait_line(const atl::live::StartWait& wait, std::string_view broker) {
  if (wait.kind_ == StartRead::TOKEN) {
    return "cmdatl: " + std::string(broker) +
      " issues one access token a minute and refused this one; reading again in " + std::to_string(wait.wait_.count()) +
      " s (Ctrl-C stops; nothing was sent)";
  }
  return "cmdatl: the broker refused a read for its request rate; reading again in " +
    std::to_string(wait.wait_.count()) + " s (" + std::to_string(wait.attempt_) + " of " +
    std::to_string(wait.attempts_) + ")";
}

/**
 * @brief `live::read_at_start` within `START_RETRIES`, for reads before a run's start and a run's last holdings read.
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
auto read_at_start(Read&& read, Clock& clock, Note&& note, StartBudget& budget, bool signal_ends = true) {
  return atl::live::read_at_start(
    std::forward<Read>(read), clock,
    [&note, &budget](const atl::live::StartWait& wait) {
      note(start_wait_line(wait, budget.short_));
    },
    budget, START_RETRIES,
    [signal_ends] {
      return signal_ends && interrupted();
    }
  );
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
struct Wiring : atl::live::RunSettings {
  /** @brief States every library setting, so that no default of the library's reaches a run. */
  Wiring() {
    interval_ = atl::BarInterval::ONE_DAY;
    bar_count_ = 1;
    maximum_portfolio_age_ = std::chrono::seconds(30);
    maximum_price_limits_age_ = std::nullopt;
    closing_wait_ = std::chrono::seconds(60);
    owed_order_limit_ = std::chrono::minutes(10);
    window_ = atl::strategy::SessionWindow::krx();
    country_ = atl::Country::KR;
    currency_ = atl::Currency::krw();
    opening_ = std::nullopt;
    default_route_ = atl::Venue::UNSPECIFIED;
    final_rounds_ = FINAL_ROUNDS;
    final_step_ = FINAL_STEP;
  }

  /** @brief Filled with readers of the run's figures after recovery, emptied before `trade_on_rails` returns. */
  RunView* run_view_{nullptr};
  /** @brief The program's data values, read by the loop's data poll (`schedule_.data_`); empty without `data {}`. */
  std::vector<DataPoint> data_;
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

/** @brief How many working orders the boundary refused to cancel as another's. */
template <typename Tag>
std::size_t others_of(
  const std::vector<atl::WorkingOrder<Tag>>& working,
  const std::function<bool(const std::string&, const std::string&)>& withheld
) {
  std::size_t others = 0;
  for (const auto& row : working) {
    if (!row.reserved_ && withheld && withheld(row.ref_.primary_, row.ref_.secondary_)) {
      ++others;
    }
  }
  return others;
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
  return atl::live::closing_complete_beside(report, others_of(working, withheld));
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

/** @brief Takes a library run's ending, with its report and rounds. */
inline void take_ending(Traded& traded, atl::live::RunResult result) {
  traded.outcome_ = outcome_of(result.end_);
  traded.report_ = std::move(result.report_);
  traded.detail_ = std::move(result.detail_);
  traded.final_rounds_ = result.final_rounds_;
  traded.run_refusal_ = result.run_refusal_;
}

// Whether a strategy counts the targets it could not price, as atlc's generated strategies do.
template <typename Strategy, typename = void>
struct counts_pricing_refusals : std::false_type {};

template <typename Strategy>
struct counts_pricing_refusals<
  Strategy, std::void_t<decltype(std::declval<const Strategy&>().pricing_refusals().total())>
> : std::true_type {};

namespace live_detail {

// Empties the run's readers when `trade` returns: its figures, then the boundary's sessions.
class Detach {
public:
  Detach(const Wiring* wiring, bool session) : wiring_(wiring), session_(session) {}
  Detach(const Detach&) = delete;
  Detach& operator=(const Detach&) = delete;
  ~Detach() {
    if (wiring_->run_view_ != nullptr) {
      *wiring_->run_view_ = RunView{};
    }
    if (session_ && wiring_->session_to_boundary_) {
      wiring_->session_to_boundary_({}, {});
    }
  }

private:
  const Wiring* wiring_;
  bool session_;
};

// The book counts by value, so the end and a pending `book_missing` outlive the source.
class BookSync {
public:
  explicit BookSync(std::function<void()>* sync) : sync_(sync) {}
  BookSync(const BookSync&) = delete;
  BookSync& operator=(const BookSync&) = delete;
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

private:
  std::function<void()>* sync_;
};

// cmdatl's part of a run, between the library's steps (`live::trade`).
template <typename Clock, typename Ready, typename Closed, typename Stream>
struct RailHooks : atl::live::RunHooks {
  const Wiring* wiring_;
  Clock* clock_;
  Ready* ready_;
  Closed* closed_;
  std::ostream* err_;
  Stream* stream_;
  Traded* traded_;
  StartBudget* budget_;
  // The instrument whose reference read a signal ended; empty for none.
  std::string interrupted_;

  template <typename Runner>
  Detach bound(Runner& runner) {
    const bool intraday = atl::bar_interval_length(wiring_->interval_) && wiring_->session_to_boundary_;
    if (intraday) {
      wiring_->session_to_boundary_(
        [&runner]() {
          return runner.batch_session();
        },
        [&runner]() {
          return runner.session_now();
        }
      );
    }
    return Detach(wiring_, intraday);
  }

  template <typename Runner>
  void recovered(Runner& runner, bool ok) {
    *err_ << "recovery: " << runner.obligations().size() << " placement(s) owed after restore\n";
    auto* view = wiring_->run_view_;
    if (ok && view != nullptr && wiring_->limits_.run_budget_) {
      view->summary_ = [&runner]() {
        return runner.run_recovery();
      };
      view->cash_ = [&runner]() {
        return runner.run_cash();
      };
      view->holding_ = [&runner](const atl::InstrumentId& id) {
        return runner.run_holding(id);
      };
    }
  }

  // Lot size and price grid, once, read again after a rate or token refusal, within bounds.
  template <typename MarketData>
  auto reference(MarketData& market_data, const atl::InstrumentId& instrument) {
    auto read = read_at_start(
      [&market_data, &instrument]() {
        return market_data.instrument(instrument);
      },
      *clock_,
      [this](const std::string& line) {
        if (wiring_->start_note_) {
          wiring_->start_note_(line);
        }
      },
      *budget_
    );
    if (read.refused_ == StartRead::INTERRUPTED) {
      interrupted_ = instrument.symbol_;
    } else if (!read.answer_) {
      traded_->start_read_ = read.refused_;
    }
    return std::move(read.answer_);
  }

  template <typename Run>
  auto source(Run& run) {
    if constexpr (std::is_same<Stream, NoOrderStream>::value) {
      return run.source();
    } else {
      return run.source(*stream_);
    }
  }

  template <typename Source, typename Loop, typename Runner>
  BookSync built(Source& source, Loop& loop, Runner&) {
    if constexpr (Runner::takes_records) {
      // The run's mock vendor: each value released at the first data poll at or after its time, stamped by the loop.
      using Record = typename Runner::DataRecord;
      std::vector<typename atl::mock::DataFeed<Record>::Entry> entries;
      for (const auto& point : wiring_->data_) {
        Record record;
        record.name_ = point.name_;
        record.instrument_ = point.instrument_;
        record.value_ = point.value_;
        entries.emplace_back(point.at_, record);
      }
      loop.set_data_poll(atl::mock::DataFeed<Record>(std::move(entries)));
    }
#if defined(CMDATL_DEPTH_STREAM)
    if constexpr (atl::is_depth_stream<Stream>) {
      if (wiring_->book_sync_ != nullptr && wiring_->book_counts_ != nullptr) {
        *wiring_->book_sync_ = [&source, counts = wiring_->book_counts_]() {
          counts->attached_ = source.tops_attached();
          counts->missing_ = source.tops_missing();
          if (!counts->first_missing_ && source.first_missing()) {
            const auto& first = *source.first_missing();
            counts->first_missing_ = std::make_pair(first.instrument_.symbol_, first.period_end_);
          }
        };
        return BookSync(wiring_->book_sync_);
      }
    }
#endif
    static_cast<void>(source);
    return BookSync(nullptr);
  }

  bool ready() {
    return (*ready_)();
  }

  template <typename Runner>
  void ran(Runner& runner, const atl::runner::LoopReport& report) {
    if constexpr (counts_pricing_refusals<std::decay_t<decltype(runner.strategy())>>::value) {
      traded_->pricing_refused_ = static_cast<std::size_t>(runner.strategy().pricing_refusals().total());
    }
    *err_
      << "loop: " << report.iterations_ << " iteration(s), " << report.blocked_ << " blocked, "
      << report.plans_withheld_ << " plan(s) withheld, " << report.orders_guard_refused_ << " refused by the guard, "
      << report.orders_binding_refused_ << " refused before sending, final gate "
      << (report.final_gate_ ? atl::strategy::halt_reason_name(*report.final_gate_) : std::string_view("none"))
      << ", closing wait " << std::chrono::duration_cast<std::chrono::milliseconds>(report.closing_waited_).count()
      << " ms" << (report.closing_wait_expired_ ? " (expired)" : "") << '\n';
  }

  template <typename Runner>
  std::size_t others(Runner& runner) {
    return others_of(runner.context().portfolio().working_, wiring_->withheld_);
  }

  void closed() {
    (*closed_)();
  }

  template <typename Runner>
  void confirmed(Runner& runner, int rounds) {
    *err_ << "finalization: " << rounds << " round(s), " << runner.obligations().size() << " owed\n";
  }

  template <typename Runner>
  void ended(Runner&, const atl::live::RunResult& result) {
    if (result.end_ == atl::live::RunEnd::RECOVERY_HALTED) {
      *err_ << "HALTED: " << result.detail_ << '\n';
    } else if (outcome_of(result.end_) == Outcome::LOCAL_FAILURE) {
      *err_ << "LOCAL FAILURE: " << result.detail_ << '\n';
    }
  }
};

} // namespace live_detail

/**
 * @brief Trades a strategy on a session through its journal: the library's run (`live::trade`) with cmdatl's part
 *   between its steps. A program with `on_fill` is refused before recovery.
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
  static_assert(
    std::is_same<std::void_t<decltype(session.close())>, void>::value,
    "a run's session is its placement boundary: close() refuses every later placement"
  );
  Traded traded;
  StartBudget own_budget;
  live_detail::RailHooks<Clock, std::remove_reference_t<Ready>, std::remove_reference_t<Closed>, Stream> hooks;
  hooks.wiring_ = &wiring;
  hooks.clock_ = &clock;
  hooks.ready_ = &on_ready;
  hooks.closed_ = &on_closed;
  hooks.err_ = &err;
  hooks.stream_ = stream;
  hooks.traded_ = &traded;
  hooks.budget_ = wiring.start_budget_ != nullptr ? wiring.start_budget_ : &own_budget;
  take_ending(
    traded,
    atl::live::trade(
      session, market_data, journal, std::move(strategy), wiring, stop, clock, std::forward<Rests>(nothing_rests), hooks
    )
  );
  if (traded.outcome_ == Outcome::ON_FILL_UNSUPPORTED) {
    traded.detail_ = "the program defines on_fill, which a live runner never calls";
  } else if (!hooks.interrupted_.empty()) {
    traded.outcome_ = Outcome::INTERRUPTED;
    traded.detail_ = "a signal arrived while reference data for " + hooks.interrupted_ + " waited to be read again";
  }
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
