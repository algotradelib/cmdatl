#pragma once

// How a run's orders on a broker's account ended, as events: from the closing lines the library's serialized runner
// appends to the account's journal (`CONFIRMED`), observed as they are appended, never read back from the file.
//
// The runner writes one closing line per order it accounts for: when holdings show exactly the holding the order was
// decided against plus what it filled, or its own history row shows it ended with nothing filled; with a run budget,
// the line also books what the history row says it filled and cost. The line keeps no terminal status, so the part of
// an order that did not fill is `ended`, with no reason; `cancel_acknowledged` says only that the broker acknowledged a
// cancellation of that placement.
//
// Delivery is best effort: an event queued for an append that succeeded is lost if the process dies before the next
// drain; the journal keeps the line, and a later run does not replay it.

#include "./events.hpp"

#include <algotradelib/runner>

#include <boost/json.hpp>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cmdatl {
namespace driver {

namespace atl = algotradelib;
namespace json = boost::json;

/**
 * @brief A journal that forwards to the run's `FileJournal` and turns the closing lines it appends successfully into
 *   `filled` and `ended` events.
 *
 * The runner takes it in place of the journal: `append` and `replay` return exactly what the journal's own return. The
 * first `replay()`, which is `recover_runner`'s, seeds the placements an earlier run left open from the replay it
 * returns, before the runner restores them.
 *
 * Tracking is lost, and no event is queued or written after, on any replay that was not read whole (a damaged line or a
 * torn tail, at the seeding or at a later read), a failed append (a missed acknowledgement would read as a lost reply),
 * or an error of its own, writing an event included.
 */
class NotifyingJournal {
public:
  /**
   * @brief Wraps a journal.
   * @param journal The run's journal, opened; it must outlive this.
   */
  explicit NotifyingJournal(atl::runner::FileJournal& journal) : journal_(&journal) {}

  /**
   * @brief Appends through the journal, and observes the line when it was written whole.
   * @param entry The line.
   * @return The journal's answer.
   */
  bool append(const atl::runner::JournalEntry& entry) {
    const bool written = journal_->append(entry);
    if (!written) {
      lost_ = true;
      return written;
    }
    if (!lost_) {
      try {
        observe(entry, true);
      } catch (...) {
        lost_ = true;
      }
    }
    return written;
  }

  /**
   * @brief Reads the journal back, checking each read; the first call also seeds the open placements from what it read.
   * @return The journal's replay, unchanged.
   */
  const atl::runner::JournalReplay& replay() const {
    const auto& read = journal_->replay();
    if (!read.readable() || read.unreadable_lines_ > 0 || read.truncated_tail_) {
      lost_ = true;
    }
    if (!seeded_) {
      seeded_ = true;
      if (!lost_) {
        try {
          for (const auto& entry : read.entries_) {
            observe(entry, false);
          }
        } catch (...) {
          lost_ = true;
        }
      }
    }
    return read;
  }

  /**
   * @brief Writes the events queued since the last drain, then forgets them; throws nothing.
   *
   * An exception from `emit` (serializing an event) loses tracking: the rest are dropped, and the run goes on as if
   * nothing were reported. A write that fails without throwing is `emit`'s to handle (the guard withdraws the run).
   * @tparam Emit A callable taking a `json::object`.
   * @param emit Where each event goes.
   */
  template <typename Emit>
  void drain(Emit&& emit) noexcept {
    try {
      auto queued = std::move(queued_);
      queued_.clear();
      for (auto& event : queued) {
        if (lost_) {
          return;
        }
        emit(std::move(event));
      }
    } catch (...) {
      lost_ = true;
      queued_.clear();
    }
  }

  /**
   * @brief Whether tracking was lost, so later events are not reported.
   * @return Whether it was.
   */
  bool lost() const noexcept {
    return lost_;
  }

protected:
  // A placement not yet closed, as its lines showed it.
  struct Open {
    // Its first line: the order, and the holding it was decided against (`baseline_`).
    atl::runner::JournalEntry first_;
    // The order number its acknowledgement named; empty without one.
    std::string accepted_;
    // Whether the broker acknowledged a cancellation of it.
    bool cancel_acknowledged_{false};
  };

  static bool same(const atl::Decimal64& a, const atl::Decimal64& b) {
    return !atl::decimal_less(a, b) && !atl::decimal_less(b, a);
  }

  static bool same(const std::optional<atl::Decimal64>& a, const std::optional<atl::Decimal64>& b) {
    return a.has_value() == b.has_value() && (!a || same(*a, *b));
  }

  // Follows one line; a closing line queues its events when `report` is set.
  void observe(const atl::runner::JournalEntry& entry, bool report) const {
    using Outcome = atl::runner::JournalOutcome;
    if (entry.action_ == atl::runner::JournalAction::CANCEL) {
      if (entry.outcome_ != Outcome::ACCEPTED || entry.order_id_.empty()) {
        return;
      }
      // Tied to the placement it names: acknowledged with this number, not yet closed, the same order.
      // The symbol, not the whole instrument: a listed row can name a venue the placement left unspecified.
      for (auto& [id, open] : open_) {
        const auto& placed = open.first_;
        if (
          open.accepted_ == entry.order_id_ && placed.instrument_.symbol_ == entry.instrument_.symbol_ &&
          placed.side_ == entry.side_ && same(placed.quantity_, entry.quantity_) && same(placed.price_, entry.price_)
        ) {
          open.cancel_acknowledged_ = true;
        }
      }
      return;
    }
    if (entry.action_ != atl::runner::JournalAction::PLACE) {
      return;
    }
    const auto found = open_.find(entry.id_);
    switch (entry.outcome_) {
      case Outcome::PENDING:
      case Outcome::INDETERMINATE:
      case Outcome::RESOLVED:
      case Outcome::HELD:
        if (found == open_.end()) {
          open_[entry.id_].first_ = entry;
        }
        return;
      case Outcome::ACCEPTED:
        if (found == open_.end()) {
          open_[entry.id_].first_ = entry;
        }
        open_[entry.id_].accepted_ = entry.order_id_;
        return;
      case Outcome::REJECTED:
        if (found != open_.end()) {
          open_.erase(found);
        }
        return;
      case Outcome::CONFIRMED:
        if (found != open_.end()) {
          if (report) {
            close(entry, found->second);
          }
          open_.erase(found);
        }
        return;
      case Outcome::RECORDED:
        return;
    }
  }

  // Queues the events of a closing line: `filled` when any filled, `ended` for what did not.
  void close(const atl::runner::JournalEntry& line, const Open& open) const {
    const auto zero = atl::Decimal64::parse("0");
    const bool booked = line.run_ && line.run_->filled_;
    std::optional<atl::Decimal64> filled;
    if (booked) {
      filled = *line.run_->filled_;
    } else if (const auto& before = open.first_.baseline_; line.baseline_ && before) {
      filled = line.side_ == atl::OrderSide::BUY ?
        atl::decimal_subtract(*line.baseline_, *before) :
        atl::decimal_subtract(*before, *line.baseline_);
    } else if (!line.baseline_) {
      filled = zero;
    }
    // A quantity nothing here can account for is not reported.
    if (!filled || atl::decimal_less(*filled, zero) || atl::decimal_less(line.quantity_, *filled)) {
      return;
    }
    const auto rest = atl::decimal_subtract(line.quantity_, *filled);
    if (!rest) {
      return;
    }
    json::object common{
      {"at", at_text(line.recorded_at_)},
      {"journal_id", line.id_},
      {"order_id", line.order_id_},
      {"symbol", line.instrument_.symbol_},
      {"side", line.side_ == atl::OrderSide::BUY ? "buy" : "sell"},
      {"acknowledged", !open.accepted_.empty() && open.accepted_ == line.order_id_},
    };
    if (atl::decimal_less(zero, *filled)) {
      json::object event{{"event", "filled"}};
      for (const auto& [key, value] : common) {
        event[key] = value;
      }
      event["quantity"] = filled->str();
      // Booked from the order's own history row; otherwise derived from holdings.
      event["evidence"] = booked ? "broker_row" : "holdings";
      if (booked && line.run_->amount_ && line.run_->fee_) {
        event["amount"] = line.run_->amount_->amount_.str();
        event["fee"] = line.run_->fee_->str();
        event["fee_estimated"] = line.run_->fee_estimated_;
        event["currency"] = line.run_->amount_->currency_.str();
      }
      queued_.push_back(std::move(event));
    }
    if (atl::decimal_less(zero, *rest)) {
      json::object event{{"event", "ended"}};
      for (const auto& [key, value] : common) {
        event[key] = value;
      }
      event["quantity"] = rest->str();
      if (line.price_) {
        event["price"] = line.price_->str();
      }
      // What did not fill is known only from a terminal history row.
      event["evidence"] = "broker_row";
      event["cancel_acknowledged"] = open.cancel_acknowledged_;
      queued_.push_back(std::move(event));
    }
  }

  atl::runner::FileJournal* journal_;
  // `replay()` is const for the runner, and seeds on its first call.
  mutable bool seeded_{false};
  mutable bool lost_{false};
  mutable std::map<std::string, Open> open_;
  mutable std::vector<json::object> queued_;
};

/**
 * @brief The `NotifyingJournal` of a broker whose fee can be paid in what the order bought
 *   (`BrokerCaps::has_base_fee`), where holdings show less than was filled: the runner hands it what the order's
 *   history row said, and the events state that.
 */
class SettlementJournal : public NotifyingJournal {
public:
  using NotifyingJournal::append;
  using NotifyingJournal::NotifyingJournal;

  /**
   * @brief Appends a closing line through the journal, and observes it with what the history row said.
   * @param entry The line.
   * @param settled The fill, the amount and the fee, each in its own currency.
   * @return The journal's answer.
   */
  bool append(const atl::runner::JournalEntry& entry, const atl::runner::OrderSettlement& settled) {
    const bool written = journal_->append(entry);
    if (!written) {
      lost_ = true;
      return written;
    }
    if (!lost_) {
      try {
        settle(entry, settled);
      } catch (...) {
        lost_ = true;
      }
    }
    return written;
  }

private:
  void settle(const atl::runner::JournalEntry& entry, const atl::runner::OrderSettlement& settled) {
    // The fill as a run with a budget books it, so the events are worked out in one place.
    const auto run = std::make_shared<atl::runner::RunRecord>(entry.run_ ? *entry.run_ : atl::runner::RunRecord{});
    run->filled_ = settled.filled_;
    auto line = entry;
    line.run_ = run;
    const auto before = queued_.size();
    observe(line, true);
    if (queued_.size() == before || queued_[before].at("event").as_string() != "filled") {
      return;
    }
    auto& event = queued_[before];
    if (settled.amount_) {
      event["amount"] = settled.amount_->amount_.str();
      event["currency"] = settled.amount_->currency_.str();
    }
    if (!settled.fee_) {
      return;
    }
    const bool other_currency = !settled.amount_ || !(settled.fee_->currency_ == settled.amount_->currency_);
    // A run books a fee in a third currency as zero; the event states the fee itself.
    if (other_currency || !event.contains("fee")) {
      event["fee"] = settled.fee_->amount_.str();
      event["fee_estimated"] = false;
    }
    if (other_currency) {
      event["fee_currency"] = settled.fee_->currency_.str();
    }
  }
};

} // namespace driver
} // namespace cmdatl
