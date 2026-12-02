#pragma once

// Which working orders an account's journal owns, by positive evidence only.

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
 * @brief Which of the account's working orders are its own.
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
  // Another placement naming the number contests it while that placement is owed or dated today.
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
 * @brief The placements nothing settles: those sent today, and any placed across a market day. Only the broker's number
 *   (on a broker's account with its one matching record line), a refusal or the operator's release settles one.
 * @tparam Tag The broker's tag.
 * @param replay The journal.
 * @param market The account's market.
 * @param today The account's date.
 * @param accepted The record of acknowledgements on a broker's account; null on the mock account.
 * @return Each such placement's first line, in journal order.
 */
template <typename Tag>
std::vector<const atl::runner::JournalEntry*> unsettled_today(
  const atl::runner::JournalReplay& replay, const AccountMarket& market, std::int64_t today,
  const std::vector<AcceptedOrder<Tag>>* accepted
) {
  const auto same = [](const atl::Decimal64& a, const atl::Decimal64& b) {
    return !atl::decimal_less(a, b) && !atl::decimal_less(b, a);
  };
  const auto recorded = [&](const atl::runner::JournalEntry& ack, const atl::runner::JournalEntry& sent) {
    if (accepted == nullptr) {
      return true;
    }
    const auto day = market_day(market, sent.recorded_at_);
    std::size_t lines = 0;
    for (const auto& line : *accepted) {
      const bool price_agrees =
        line.price_.has_value() == ack.price_.has_value() && (!line.price_ || same(*line.price_, *ack.price_));
      const bool matches = line.day_ == day && line.ref_.primary_ == ack.order_id_ &&
        line.symbol_ == ack.instrument_.symbol_ && line.side_ == ack.side_ && same(line.quantity_, ack.quantity_);
      if (matches && price_agrees) {
        ++lines;
      }
    }
    return lines == 1;
  };
  std::vector<const atl::runner::JournalEntry*> first;
  for (const auto& entry : replay.entries_) {
    if (entry.action_ != atl::runner::JournalAction::PLACE) {
      continue;
    }
    const auto known = std::find_if(first.begin(), first.end(), [&entry](const atl::runner::JournalEntry* line) {
      return line->id_ == entry.id_;
    });
    if (known == first.end()) {
      first.push_back(&entry);
    } else if (entry.recorded_at_ < (*known)->recorded_at_) {
      *known = &entry;
    }
  }
  std::vector<const atl::runner::JournalEntry*> out;
  for (const auto* sent : first) {
    bool settled = false;
    bool across = false;
    for (const auto& entry : replay.entries_) {
      if (entry.action_ != atl::runner::JournalAction::PLACE || entry.id_ != sent->id_) {
        continue;
      }
      across = across || entry.detail_ == PLACED_ACROSS_DAYS;
      const bool released = entry.outcome_ == atl::runner::JournalOutcome::CONFIRMED &&
        entry.detail_.rfind("released by an operator: ", 0) == 0;
      const bool acknowledged = entry.outcome_ == atl::runner::JournalOutcome::ACCEPTED && !entry.order_id_.empty() &&
        in_interval(sent->recorded_at_) && recorded(entry, *sent);
      settled = settled ||
        (!entry.requires_operator_ &&
          (acknowledged || entry.outcome_ == atl::runner::JournalOutcome::REJECTED || released));
    }
    const bool today_sent = in_interval(sent->recorded_at_) && market_day(market, sent->recorded_at_) == today;
    if (!settled && (today_sent || across)) {
      out.push_back(sent);
    }
  }
  return out;
}

/**
 * @brief What a run's boundary says of a listing's rows: `OWNED` when `inherited_orders` owns the row; `NOT_OURS` when
 *   the records are intact and nothing in them could be the row; else `UNSURE`. Reads the journal and `accepted.jsonl`
 *   afresh and appends nothing.
 * @tparam Tag The broker's tag.
 * @tparam Session The account's session.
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
  // The history is read only for rows a placement on the run's instruments still owes.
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
  std::set<std::string> unnamed;
  for (const auto& owed : view.owed_) {
    if (owed.order_id_.empty()) {
      unnamed.insert(owed.symbol_);
    } else {
      named.insert(owed.order_id_);
    }
  }
  std::set<std::string> today_named;
  for (const auto& entry : replay.entries_) {
    if (
      entry.action_ == atl::runner::JournalAction::PLACE && !entry.order_id_.empty() &&
      in_interval(entry.recorded_at_) && market_day(market, entry.recorded_at_) == today
    ) {
      today_named.insert(entry.order_id_);
    }
  }
  const auto unsettled = unsettled_today<Tag>(replay, market, today, &accepted.orders_);
  for (const auto* first : unsettled) {
    out.unresolved_.push_back(first->id_);
  }
  const auto same = [](const atl::Decimal64& a, const atl::Decimal64& b) {
    return !atl::decimal_less(a, b) && !atl::decimal_less(b, a);
  };
  const auto lost_reply_could_be = [&](const atl::OrderSnapshot& order) {
    for (const auto* first : unsettled) {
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
