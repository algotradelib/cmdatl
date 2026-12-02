#pragma once

// Which working orders an account's journal owns, by positive evidence only: the run's start checks the account with
// it, the run's boundary before each withdrawal, and once() before a withdrawal on a broker's account.

#include "../core/time.hpp"
#include "./accepted.hpp"
#include "./account.hpp"
#include "./market.hpp"
#include "./session.hpp"

#include <algotradelib/runner>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace cmdatl {

/**
 * @brief Which of the account's working orders a run may take as its own, from an earlier run or its own placements:
 *   the run withdraws only those.
 *
 * A row is owned only with positive evidence: the journal still owes a named placement on one of the run's instruments
 * that was sent on `today` (its earliest line is its `PENDING` line, written before the send, on `today`) and whose
 * broker number came from an acknowledgement (`ACCEPTED`) also written on `today`; every line of that placement names
 * that number or none, no other placement's line names it, and the row carries that number with the same instrument,
 * side and quantity, the same limit price when the row shows one, and an order date of `today` when the row shows one.
 * A row whose date the broker did not state (`ordered_date_assumed_`, a Kiwoom working order) is dated `today` only by
 * exactly one row of `dated` with its number, a stated date of `today` and the same instrument, side, quantity and price;
 * a row with that number that disagrees, or none, leaves it unowned (its number may be another day's order's).
 * Day orders expire at the close, so a placement sent on an earlier day owns no working row, even when its
 * acknowledgement was written today (a process suspended between the broker's answer and its line); one whose send day
 * the journal does not show owns none; a placement whose acknowledgement was lost (no number in the journal, or one
 * only a recovery sweep wrote) owns none either.
 * Each placement owns at most one row. It reads the journal and appends nothing.
 * @tparam Tag The broker's tag.
 * @param replay The account's journal, as read at the start.
 * @param owed What the journal still owes, as the library restores it.
 * @param ids The run's instruments.
 * @param market The account's market, whose day `today` is.
 * @param today The account's date (`market_day`), as days from 1970-01-01.
 * @param rows The working orders.
 * @param dated Today's order history (`dated_orders`), the evidence for a row whose date was assumed; may be empty.
 * @return For each row, the journal id of the placement that owns it, or empty when none does.
 */
template <typename Tag>
std::vector<std::string> inherited_orders(
  const atl::runner::JournalReplay& replay, const std::vector<Owed>& owed, const std::vector<atl::InstrumentId>& ids,
  const AccountMarket& market, std::int64_t today, const std::vector<atl::WorkingOrder<Tag>>& rows,
  const std::vector<AcceptedOrder<Tag>>& accepted, const std::vector<atl::OrderSnapshot>& dated = {}
) {
  const auto same = [](const atl::Decimal64& a, const atl::Decimal64& b) {
    return !atl::decimal_less(a, b) && !atl::decimal_less(b, a);
  };
  const auto on_today = [&market, today](std::chrono::system_clock::time_point at) {
    return in_interval(at) && market_day(market, at) == today;
  };
  // The broker numbers today's acknowledgements gave the placements still owed, each with its line.
  struct Claim {
    const atl::runner::JournalEntry* acknowledged_{nullptr};
    bool contested_{false};
    bool used_{false};
  };
  std::map<std::string, Claim> claims;
  const auto named = std::string(atl::runner::obligation_state_name(atl::runner::ObligationState::NAMED));
  for (const auto& row : owed) {
    if (row.state_ != named || row.order_id_.empty()) {
      continue;
    }
    const atl::runner::JournalEntry* acknowledged = nullptr;
    // When the placement was sent: its earliest line, which must be a `PENDING` line (written before the send).
    std::optional<std::chrono::system_clock::time_point> earliest;
    std::optional<std::chrono::system_clock::time_point> sent;
    bool consistent = true;
    for (const auto& entry : replay.entries_) {
      if (entry.action_ != atl::runner::JournalAction::PLACE || entry.id_ != row.journal_id_) {
        continue;
      }
      if (!earliest || entry.recorded_at_ < *earliest) {
        earliest = entry.recorded_at_;
      }
      if (entry.outcome_ == atl::runner::JournalOutcome::PENDING && (!sent || entry.recorded_at_ < *sent)) {
        sent = entry.recorded_at_;
      }
      if (entry.requires_operator_ || (!entry.order_id_.empty() && entry.order_id_ != row.order_id_)) {
        consistent = false;
      }
      if (
        acknowledged == nullptr && entry.outcome_ == atl::runner::JournalOutcome::ACCEPTED &&
        entry.order_id_ == row.order_id_ && on_today(entry.recorded_at_)
      ) {
        acknowledged = &entry;
      }
    }
    if (!consistent || acknowledged == nullptr || !sent || *sent != *earliest || !on_today(*sent)) {
      continue;
    }
    if (std::find(ids.begin(), ids.end(), acknowledged->instrument_) == ids.end()) {
      continue;
    }
    // A second placement with the same number is found below, among the lines that name it.
    Claim claim;
    claim.acknowledged_ = acknowledged;
    claims.emplace(row.order_id_, claim);
  }
  // A number another placement's line names is no evidence of either, when that placement could still rest today: it is
  // owed, or one of its lines is today's (or has no date). An earlier day's settled placement reused no number today.
  std::set<std::string> owed_ids;
  for (const auto& row : owed) {
    owed_ids.insert(row.journal_id_);
  }
  std::set<std::string> current;
  for (const auto& entry : replay.entries_) {
    if (
      entry.action_ == atl::runner::JournalAction::PLACE &&
      (!in_interval(entry.recorded_at_) || on_today(entry.recorded_at_))
    ) {
      current.insert(entry.id_);
    }
  }
  for (const auto& entry : replay.entries_) {
    if (entry.action_ != atl::runner::JournalAction::PLACE || entry.order_id_.empty()) {
      continue;
    }
    const auto found = claims.find(entry.order_id_);
    if (
      found != claims.end() && entry.id_ != found->second.acknowledged_->id_ &&
      (owed_ids.count(entry.id_) != 0 || current.count(entry.id_) != 0)
    ) {
      found->second.contested_ = true;
    }
  }
  std::vector<std::string> owners(rows.size());
  for (std::size_t at = 0; at < rows.size(); ++at) {
    const auto& order = rows[at].order_;
    const auto found = order.order_id_.empty() ? claims.end() : claims.find(order.order_id_);
    if (found == claims.end() || found->second.contested_ || found->second.used_) {
      continue;
    }
    const auto& line = *found->second.acknowledged_;
    const bool price_agrees = !order.price_ || (line.price_ && same(*order.price_, *line.price_));
    // The listed row and its one dated history row both state the acknowledged limit, and the history dates it today.
    const auto corroborated = [&]() {
      const auto at_limit = [&line, &same](const std::optional<atl::Decimal64>& price) {
        return line.price_ && price && same(*price, *line.price_);
      };
      std::size_t matches = 0;
      for (const auto& row : dated) {
        if (row.order_id_ != order.order_id_) {
          continue;
        }
        const bool agrees = !row.ordered_date_assumed_ && row.ordered_at_ && on_today(*row.ordered_at_) &&
          row.instrument_ == order.instrument_ && row.side_ == order.side_ && same(row.quantity_, order.quantity_) &&
          at_limit(row.price_);
        if (!agrees) {
          return false;
        }
        ++matches;
      }
      return matches == 1 && at_limit(order.price_);
    };
    const bool date_agrees =
      order.ordered_date_assumed_ ? corroborated() : !order.ordered_at_ || on_today(*order.ordered_at_);
    // The whole reference the broker gave, from the record of acknowledgements: exactly one line today with this number,
    // for this order, under the row's reference (KIS's branch included).
    std::size_t recorded = 0;
    bool reference_agrees = false;
    for (const auto& record : accepted) {
      if (record.day_ != today || record.ref_.primary_ != order.order_id_) {
        continue;
      }
      ++recorded;
      reference_agrees = rows[at].ref_ == record.ref_ && record.symbol_ == line.instrument_.symbol_ &&
        record.side_ == line.side_ && same(record.quantity_, line.quantity_) &&
        record.price_.has_value() == line.price_.has_value() && (!record.price_ || same(*record.price_, *line.price_));
    }
    if (
      !(order.instrument_ == line.instrument_) || order.side_ != line.side_ || !same(order.quantity_, line.quantity_) ||
      !price_agrees || !date_agrees || recorded != 1 || !reference_agrees
    ) {
      continue;
    }
    found->second.used_ = true;
    owners[at] = line.id_;
  }
  return owners;
}

/**
 * @brief Today's order history on the symbols of the working rows whose date the broker did not state, the evidence
 *   `inherited_orders` needs for them; nothing is read when no row's date was assumed (KIS, Toss).
 *
 * One page per symbol: a page that says more follow, or a failed read, adds nothing, so such a row stays unowned.
 * @tparam Session The account's session.
 * @tparam Tag The broker's tag.
 * @param session The session.
 * @param rows The working orders.
 * @param date The account's date.
 * @param complete Set to false when a page said more follow or a read failed; may be null.
 * @return The history's rows.
 */
template <typename Session, typename Tag>
std::vector<atl::OrderSnapshot> dated_orders(
  Session& session, const std::vector<atl::WorkingOrder<Tag>>& rows, const atl::Date& date, bool* complete = nullptr
) {
  std::vector<std::string> symbols;
  for (const auto& row : rows) {
    const auto& symbol = row.order_.instrument_.symbol_;
    if (row.order_.ordered_date_assumed_ && std::find(symbols.begin(), symbols.end(), symbol) == symbols.end()) {
      symbols.push_back(symbol);
    }
  }
  std::vector<atl::OrderSnapshot> out;
  for (const auto& symbol : symbols) {
    atl::OrderHistoryQuery query;
    query.from_ = date;
    query.to_ = date;
    query.symbol_ = symbol;
    auto page = session.order_history(query);
    if (complete != nullptr && (!page || page.value().next_cursor_)) {
      *complete = false;
    }
    if (page && !page.value().next_cursor_) {
      for (auto& order : page.value().orders_) {
        out.push_back(std::move(order));
      }
    }
  }
  return out;
}

/**
 * @brief What a run's boundary says of a listing's rows, from the account's journal as it stands: `OWNED` when
 *   `inherited_orders` owns the row; else `UNSURE` when the journal is not this account's or not intact (every row),
 *   the row's number is empty, a placement the journal still owes names it, the journal owes a placement no number
 *   names yet on the row's symbol, a placement line written today names the number (the journal may have settled it
 *   from the holdings while it still rests), a placement sent today that no acknowledgement named could be the row
 *   (the same instrument, side and quantity, and the same limit where both show one; a lost reply, even once a sweep
 *   settled it), or two rows carry the number; else `NOT_OURS`.
 *
 * Reads the journal file afresh (its own read, never the run's `FileJournal`) and appends nothing.
 * @tparam Tag The broker's tag.
 * @tparam Session The account's session (its type restores the journal; nothing is asked of the broker).
 * @param session The session.
 * @param journal_path The account's journal.
 * @param scope The journal's scope.
 * @param market The account's market.
 * @param at Now, whose market day is today.
 * @param ids The run's instruments.
 * @param rows The listing.
 * @return One answer per row.
 */
template <typename Tag, typename Session>
Claims order_claims(
  Session& session, const std::string& journal_path, const std::string& scope, const AccountMarket& market,
  std::chrono::system_clock::time_point at, const std::vector<atl::InstrumentId>& ids,
  const std::vector<atl::WorkingOrder<Tag>>& rows
) {
  Claims out;
  out.rows_.assign(rows.size(), Claim::UNSURE);
  const auto replay = atl::runner::read_journal_file(journal_path);
  const auto today = market_day(market, at);
  const auto view = journal_view(session, replay, scope, market, today);
  const auto accepted =
    read_accepted<Tag>((std::filesystem::path(journal_path).parent_path() / "accepted.jsonl").string(), scope);
  if (!view.owned_ || !view.intact_ || !accepted.ok_) {
    return out;
  }
  out.verified_ = true;
  // Kiwoom's undated rows are dated from the day's history, read only for the rows a placement on the run's
  // instruments still owes (none read when nothing is owed).
  std::vector<atl::WorkingOrder<Tag>> claimed;
  for (const auto& row : rows) {
    for (const auto& owed : view.owed_) {
      const bool on_run = std::any_of(ids.begin(), ids.end(), [&owed](const atl::InstrumentId& id) {
        return id.symbol_ == owed.symbol_;
      });
      if (on_run && !owed.order_id_.empty() && owed.order_id_ == row.order_.order_id_) {
        claimed.push_back(row);
        break;
      }
    }
  }
  const auto dated = dated_orders(session, claimed, market.window_.local_date(at), &out.cacheable_);
  const auto owners = inherited_orders<Tag>(replay, view.owed_, ids, market, today, rows, accepted.orders_, dated);
  std::set<std::string> named;
  // A placement whose number the journal never learned could be any order on its symbol.
  std::set<std::string> unnamed;
  for (const auto& owed : view.owed_) {
    if (owed.order_id_.empty()) {
      unnamed.insert(owed.symbol_);
    } else {
      named.insert(owed.order_id_);
    }
  }
  // Every number a placement line written today names: such an order is the account's own or of unknown owner, even
  // once the journal no longer owes it.
  std::set<std::string> today_named;
  for (const auto& entry : replay.entries_) {
    if (
      entry.action_ == atl::runner::JournalAction::PLACE && !entry.order_id_.empty() &&
      in_interval(entry.recorded_at_) && market_day(market, entry.recorded_at_) == today
    ) {
      today_named.insert(entry.order_id_);
    }
  }
  // Placements sent today that nothing settles yet: their first line, by journal id. Only the broker's number, an
  // answer that nothing went out or the broker refused it, or the operator's release settles one; a sweep's match or a
  // confirmation from a lookalike does not (it may have been another order).
  std::map<std::string, const atl::runner::JournalEntry*> first_line;
  std::set<std::string> answered;
  for (const auto& entry : replay.entries_) {
    if (entry.action_ != atl::runner::JournalAction::PLACE) {
      continue;
    }
    auto& first = first_line[entry.id_];
    if (first == nullptr || entry.recorded_at_ < first->recorded_at_) {
      first = &entry;
    }
    const bool released = entry.outcome_ == atl::runner::JournalOutcome::CONFIRMED &&
      entry.detail_.rfind("released by an operator: ", 0) == 0;
    if (
      !entry.requires_operator_ &&
      ((entry.outcome_ == atl::runner::JournalOutcome::ACCEPTED && !entry.order_id_.empty()) ||
        entry.outcome_ == atl::runner::JournalOutcome::REJECTED || released)
    ) {
      answered.insert(entry.id_);
    }
  }
  const auto same = [](const atl::Decimal64& a, const atl::Decimal64& b) {
    return !atl::decimal_less(a, b) && !atl::decimal_less(b, a);
  };
  for (const auto& [id, first] : first_line) {
    if (
      answered.count(id) == 0 && in_interval(first->recorded_at_) && market_day(market, first->recorded_at_) == today
    ) {
      out.unresolved_today_ = true;
    }
  }
  const auto lost_reply_could_be = [&](const atl::OrderSnapshot& order) {
    for (const auto& [id, first] : first_line) {
      if (
        answered.count(id) != 0 || !in_interval(first->recorded_at_) || market_day(market, first->recorded_at_) != today
      ) {
        continue;
      }
      const bool price_agrees = !order.price_ || !first->price_ || same(*order.price_, *first->price_);
      if (
        order.instrument_ == first->instrument_ && order.side_ == first->side_ &&
        same(order.quantity_, first->quantity_) && price_agrees
      ) {
        return true;
      }
    }
    return false;
  };
  for (std::size_t at_row = 0; at_row < rows.size(); ++at_row) {
    const auto& row = rows[at_row];
    const auto listed = std::count_if(rows.begin(), rows.end(), [&row](const atl::WorkingOrder<Tag>& other) {
      return other.ref_ == row.ref_;
    });
    if (!owners[at_row].empty()) {
      out.rows_[at_row] = Claim::OWNED;
    } else if (
      !row.ref_.primary_.empty() && listed == 1 && named.count(row.ref_.primary_) == 0 &&
      named.count(row.order_.order_id_) == 0 && unnamed.count(row.order_.instrument_.symbol_) == 0 &&
      today_named.count(row.ref_.primary_) == 0 && today_named.count(row.order_.order_id_) == 0 &&
      !lost_reply_could_be(row.order_)
    ) {
      out.rows_[at_row] = Claim::NOT_OURS;
    }
  }
  return out;
}

} // namespace cmdatl
