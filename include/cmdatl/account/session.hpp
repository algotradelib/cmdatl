#pragma once

// The placement boundary runs trade through: a session that forwards every call to the broker's session and, before
// forwarding a placement, checks the operator's ceilings once more, as the last thing between the runner and the broker.
//
// The runner's own guard stays on; this repeats what the operator's file decides, at the final boundary, because the
// library's guard admits an order closing toward flat outside the permitted phases, and a broker (the mock among them)
// accepts orders at any instant. A cancellation is checked for the lock, so withdrawals stay available while disarmed
// or outside a permitted phase, and on a run's account for ownership: only an order the run can show it placed goes.
// It counts what it sends, so a caller can tell a call that sent nothing from one whose outcome may be at the broker.

#include "../system/lock.hpp"
#include "../system/process.hpp"
#include "./accepted.hpp"
#include "./market.hpp"
#include "./operator.hpp"

#include <algotradelib/broker>
#include <algotradelib/strategy>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace cmdatl {

namespace atl = algotradelib;

/** @brief What the operator's file permits at a placement, fixed for the run's life. */
struct PlacementPolicy {
  /** @brief The operator's armed file: without it nothing is placed. */
  std::string armed_;
  /** @brief The run's lock: once it is no longer at its path, nothing is placed or cancelled. */
  const OwnerLock* lock_{nullptr};
  /** @brief Whether only limit orders may be placed. */
  bool limit_only_{true};
  /** @brief How far a limit may sit from the last price, as a fraction. */
  double collar_{0.05};
  /** @brief The phases in which anything may be placed. */
  std::vector<atl::strategy::MarketPhase> phases_;
  /** @brief The account's market: the calendar's country, and the window phases are computed in where the broker
   *   states no session hours. */
  AccountMarket market_;
  /** @brief The record each acknowledged placement is appended to (`accepted.jsonl`); empty on the mock account. */
  std::string accepted_;
  /** @brief The account's journal scope, written on each record line. */
  std::string scope_;
};

/**
 * @brief An account's placement policy, as the operator's file sets it: its armed file, the held lock, limit orders
 *   only unless `limits.order_type` says otherwise, the collar and the permitted phases, in the account's market.
 * @param config The operator's file.
 * @param lock The account's lock, held; it must outlive the policy.
 * @return The policy.
 */
inline PlacementPolicy placement_policy(const OperatorConfig& config, const OwnerLock& lock) {
  PlacementPolicy policy;
  policy.armed_ = config.armed_path();
  policy.lock_ = &lock;
  policy.limit_only_ = config.limits_.order_type_ == "limit";
  policy.collar_ = config.limits_.collar_;
  policy.market_ = account_market(config);
  if (config.broker_ != "mock") {
    policy.accepted_ = lock.dir() + "/accepted.jsonl";
    policy.scope_ = config.scope();
  }
  for (const auto& name : config.limits_.phases_) {
    for (const auto phase : atl::strategy::all_market_phases) {
      if (atl::strategy::market_phase_name(phase) == name) {
        policy.phases_.push_back(phase);
      }
    }
  }
  return policy;
}

/** @brief Whether a run can show a listed working order is its own. */
enum class Claim {
  /** @brief The account's journal owns it (`inherited_orders`). */
  OWNED,
  /** @brief Not owned, and not shown to be another's: the journal could not be read whole, a placement it still owes
   *  names the order's number, or two listed rows carry it. */
  UNSURE,
  /** @brief Another's: the journal is intact and nothing it owes names the number. */
  NOT_OURS,
};

/** @brief What a listing's rows are, as a run's ownership rule answers. */
struct Claims {
  /** @brief Whether the journal and the record of acknowledgements were read whole; when false every row is `UNSURE`. */
  bool verified_{false};
  /** @brief Whether a placement sent today has no answer that settles it: the run cannot end clean meanwhile. */
  bool unresolved_today_{false};
  /** @brief Whether the answer may be kept for the listing (false when a broker's history read was incomplete). */
  bool cacheable_{true};
  /** @brief One answer per listed row, in the listing's order. */
  std::vector<Claim> rows_;
};

/** @brief One placement the boundary saw: forwarded and accepted, refused by the broker, or refused here. */
struct PlacementEvent {
  /** @brief `placed`, or `refused`. */
  std::string kind_;
  /** @brief When, on the market's clock. */
  std::chrono::system_clock::time_point at_;
  /** @brief The order as the runner built it. */
  atl::OrderRequest order_;
  /** @brief The broker's order id, for a placed order. */
  std::string order_id_;
  /** @brief Why it was refused: one of this boundary's reasons, or the broker's code. */
  std::string reason_;
};

/**
 * @brief The policy's own refusal of a placement, or nothing: the reason, in the order checked.
 * @param policy The policy.
 * @param closed Whether the run has stopped placing altogether.
 * @param order The order.
 * @param mark The last price, when one could be read.
 * @param phase The market's phase now.
 * @return `closed`, `not_armed`, `lock_lost`, `order_type`, `no_price`, `collar` or `phase`, or nothing.
 */
inline std::optional<std::string> placement_refusal(
  const PlacementPolicy& policy, bool closed, const atl::OrderRequest& order, std::optional<atl::Decimal64> mark,
  atl::strategy::MarketPhase phase
) {
  if (closed) {
    return std::string("closed");
  }
  std::error_code ec;
  if (!std::filesystem::exists(policy.armed_, ec)) {
    return std::string("not_armed");
  }
  if (policy.lock_ == nullptr || !policy.lock_->still_at_path()) {
    return std::string("lock_lost");
  }
  if (policy.limit_only_ && (order.type_ != atl::OrderType::LIMIT || !order.price_)) {
    return std::string("order_type");
  }
  if (!mark || !atl::decimal_less(atl::Decimal64::parse("0"), *mark)) {
    return std::string("no_price");
  }
  if (order.price_ && outside_collar(std::stod(order.price_->str()), std::stod(mark->str()), policy.collar_)) {
    return std::string("collar");
  }
  bool permitted = false;
  for (const auto allowed : policy.phases_) {
    permitted = permitted || allowed == phase;
  }
  if (!permitted) {
    return std::string("phase");
  }
  return std::nullopt;
}

/**
 * @brief A session that forwards to another and checks the operator's ceilings before every placement, and the lock
 *   before every cancellation.
 *
 * It exposes the inner session's `Caps`, `BrokerTag` and `Traits` and its call signatures, so the library's binding,
 * executor and source take it as they take the inner session.
 * @tparam Inner The broker's session type, such as `BlockingSession<mock::MockClient>`.
 * @tparam Market The session the boundary's own phase and price reads go to: the inner one, or one that cannot trade
 *   (a KIS demo account reads market data with the real login, since its host refuses the calendar).
 */
template <typename Inner, typename Market = Inner>
class GuardedSession {
public:
  /** @brief The broker's capabilities. */
  using Caps = typename Inner::Caps;
  /** @brief The broker's tag. */
  using BrokerTag = typename Inner::BrokerTag;
  /** @brief The broker's traits, so the executor keeps its route selection. */
  using Traits = typename Inner::Traits;
  /** @brief An order reference. */
  using Ref = typename Inner::Ref;

  /**
   * @brief Builds the boundary.
   * @param inner The broker's session; borrowed, and must outlive this.
   * @param policy The operator's ceilings.
   * @param now The market's clock.
   * @param observer Told of every placement, forwarded or refused; may be empty.
   */
  GuardedSession(
    Inner& inner, PlacementPolicy policy, std::function<std::chrono::system_clock::time_point()> now,
    std::function<void(const PlacementEvent&)> observer
  )
  : inner_(&inner), market_(&inner), policy_(std::move(policy)), now_(std::move(now)), observer_(std::move(observer)) {}

  /**
   * @brief Builds the boundary with its phase and price reads going to another session.
   * @param inner The broker's session, which places and cancels; borrowed, and must outlive this.
   * @param market The session read for the calendar and the last price; borrowed, and must outlive this.
   * @param policy The operator's ceilings.
   * @param now The market's clock.
   * @param observer Told of every placement, forwarded or refused; may be empty.
   */
  GuardedSession(
    Inner& inner, Market& market, PlacementPolicy policy, std::function<std::chrono::system_clock::time_point()> now,
    std::function<void(const PlacementEvent&)> observer
  )
  : inner_(&inner),
    market_(&market),
    policy_(std::move(policy)),
    now_(std::move(now)),
    observer_(std::move(observer)) {}

  /**
   * @brief Stops every later placement: called when the loop has returned, so nothing the closing reads trigger sends.
   */
  void close() noexcept {
    closed_ = true;
  }

  /**
   * @brief Names the run's latched stop: once it says a stop was asked for (a disarm, a lost lock, a closed output, the
   *   end), every later placement is refused here, even one the runner sends before it takes the stop up.
   * @param stopping Whether a stop is latched.
   */
  void set_stopping(std::function<bool()> stopping) {
    stopping_ = std::move(stopping);
  }

  /**
   * @brief Names the session each placement was decided in and the session now: a placement whose session has ended
   *   by the end of this boundary's reads is refused, whatever phase the operator allows.
   * @param decided The session the placement being sent was decided in (`Runner::batch_session`).
   * @param now The session now (`Runner::session_now`).
   */
  void set_session(
    std::function<std::optional<atl::strategy::MarketSession>()> decided,
    std::function<std::optional<atl::strategy::MarketSession>()> now
  ) {
    decided_in_ = std::move(decided);
    session_now_ = std::move(now);
  }

  /**
   * @brief Turns on the ownership rule: from now on a cancellation goes out only for an order the rule owns in the last
   *   listing read through this boundary, or one the broker accepted from this boundary on the market's day (unlisted,
   *   or listed once as the same order); every other is refused `not_owned`. A run's account sets it; nothing else
   *   does.
   * @param rule Answers a listing's rows.
   */
  void set_ownership(std::function<Claims(const std::vector<atl::WorkingOrder<BrokerTag>>&)> rule) {
    rule_ = std::move(rule);
  }

  /**
   * @brief How many cancellations the ownership rule refused.
   * @return The count.
   */
  std::size_t not_owned() const noexcept {
    return not_owned_;
  }

  /**
   * @brief Whether an order's last cancellation was refused as another's (`NOT_OURS`); a later refusal of another kind,
   *   or a forwarded cancellation, clears it.
   * @param order_id The broker's order id.
   * @param secondary The rest of its reference (KIS's branch), empty where the broker has none.
   * @return Whether it was.
   */
  bool withheld(const std::string& order_id, const std::string& secondary) const {
    const auto found = withheld_.find({order_id, secondary});
    return found != withheld_.end() && found->second;
  }

  /**
   * @brief Whether an acknowledged placement could not be added to the record of acknowledgements: the account's
   *   state no longer shows every order cmdatl placed.
   * @return Whether one could not.
   */
  bool accepted_write_failed() const noexcept {
    return accepted_write_failed_;
  }

  /**
   * @brief Whether the order ids this boundary cancelled include one.
   * @param order_id The broker's order id.
   * @return Whether it cancelled it.
   */
  bool cancelled(const std::string& order_id) const {
    return cancelled_.count(order_id) != 0;
  }

  /**
   * @brief How many placements and cancellations were sent towards the broker: each counted before it is forwarded, and
   *   given back only for an answer that says it did not reach the broker; a call that throws stays counted.
   * @return The count.
   */
  std::uint64_t sends() const noexcept {
    return sends_;
  }

  /**
   * @brief The market's phase now, from the calendar read through the market session (its stated hours where the
   *   broker states them): `UNKNOWN` when it cannot be read.
   * @return The phase, at the instant after the calendar read returned.
   */
  atl::strategy::MarketPhase phase_now() {
    const auto calendar = market_->calendar(policy_.market_.country_, std::nullopt);
    if (!calendar) {
      return atl::strategy::MarketPhase::UNKNOWN;
    }
    // Read after the calendar: the phase just before the order is forwarded.
    return market_phase<typename Market::Caps>(policy_.market_, &calendar.value(), now_());
  }

  /**
   * @brief Places an order after the policy's checks; a refusal here reaches no broker.
   * @param order The order.
   * @return The broker's answer, or a local refusal.
   */
  auto place(atl::OrderRequest order) {
    using Answer = decltype(inner_->place(order));
    sys::kill_point("send.before_forward");
    const auto decided_in = decided_in_ && !closed_ ? decided_in_() : std::nullopt;
    std::optional<atl::Decimal64> mark;
    if (!closed_) {
      const auto quote = market_->quote(order.instrument_);
      // A price in another currency than the account's is no mark: the order is refused `no_price`.
      if (quote && quote.value().currency_ == policy_.market_.currency_) {
        mark = quote.value().last_price_;
      }
    }
    const auto phase = closed_ ? atl::strategy::MarketPhase::UNKNOWN : phase_now();
    // A stop noted since the last step refuses at once: the guard withdraws at the next step, and nothing new goes out
    // meanwhile.
    auto reason = interrupted() ?
      std::optional<std::string>("signal") :
      stopping_ && stopping_() ?
      std::optional<std::string>("stopping") :
      placement_refusal(policy_, closed_, order, mark, phase);
    // A decision of one session is not sent in the next.
    if (!reason && decided_in) {
      const auto now_in = session_now_ ? session_now_() : std::nullopt;
      if (!now_in || *now_in != *decided_in) {
        reason = "session";
      }
    }
    if (reason) {
      tell("refused", order, "", *reason);
      atl::BrokerError error;
      error.category_ = atl::ErrorCategory::INVALID_ARGUMENT;
      error.reached_broker_ = false;
      error.broker_code_ = *reason;
      error.message_ = "refused by the operator's limits before sending: " + *reason;
      return Answer(std::move(error));
    }
    ++sends_;
    auto answer = inner_->place(order);
    sys::kill_point("send.after_result");
    if (answer) {
      const auto day = market_day(policy_.market_, now_());
      if (!policy_.accepted_.empty()) {
        AcceptedOrder<BrokerTag> line;
        line.day_ = day;
        line.ref_ = answer.value().ref_;
        line.symbol_ = order.instrument_.symbol_;
        line.side_ = order.side_;
        line.quantity_ = order.quantity_;
        line.price_ = order.price_;
        if (!append_accepted(policy_.accepted_, policy_.scope_, *policy_.lock_, line)) {
          accepted_write_failed_ = true;
        }
      }
      if (rule_) {
        // A second acknowledgement of one number today leaves neither the run's by this record.
        const auto known = accepted_.find(answer.value().ref_.primary_);
        const bool twice = known != accepted_.end() && known->second.day_ == day;
        accepted_[answer.value().ref_.primary_] = Accepted{day, order, answer.value().ref_, twice};
      }
      tell("placed", order, answer.value().ref_.primary_, "");
    } else {
      give_back(answer.error());
      tell("refused", order, "", answer.error().broker_code_.empty() ? "broker" : answer.error().broker_code_);
    }
    return answer;
  }

  /**
   * @brief Cancels an order once the lock is checked, whether armed or not and in any phase; with the ownership rule on
   *   (a run), only an order the run owns, and otherwise not one a listing through this session showed in another market
   *   than the account's; an accepted cancellation is remembered.
   * @param ref The order.
   * @param instruction What to cancel.
   * @return The broker's answer, or the refusal `lock_lost`, `not_owned` or `other_market`, which reaches no broker.
   */
  auto cancel(const Ref& ref, const atl::AmendInstruction& instruction) {
    using Answer = decltype(inner_->cancel(ref, instruction));
    sys::kill_point("send.before_forward");
    // A refusal that reaches no broker: `lock_lost`, or `other_market` for an order listed in another market than the
    // account's (a US order on a Toss account), never this account's to withdraw.
    const auto refusal = [this, &ref](bool lost) {
      // Not another's order: neither refusal is one the closing pass may leave behind.
      withheld_.erase({ref.primary_, ref.secondary_});
      atl::BrokerError error;
      error.category_ = atl::ErrorCategory::INVALID_ARGUMENT;
      error.reached_broker_ = false;
      error.broker_code_ = lost ? "lock_lost" : "other_market";
      error.message_ = lost ?
        "refused before sending: the lock file was replaced" :
        "refused before sending: the order is listed in another market than the account's";
      return Answer(std::move(error));
    };
    if (policy_.lock_ == nullptr || !policy_.lock_->still_at_path()) {
      return refusal(true);
    }
    // On a run the ownership rule below decides an order of another market, as any order the run did not place.
    if (!rule_ && foreign_.count(ref.primary_) != 0) {
      return refusal(false);
    }
    if (rule_) {
      const auto claim = claim_of(ref);
      if (claim != Claim::OWNED) {
        ++not_owned_;
        withheld_[{ref.primary_, ref.secondary_}] = claim == Claim::NOT_OURS;
        atl::BrokerError error;
        error.category_ = atl::ErrorCategory::INVALID_ARGUMENT;
        error.reached_broker_ = false;
        error.broker_code_ = "not_owned";
        error.message_ = "refused before sending: the run cannot show it placed this order";
        return Answer(std::move(error));
      }
      withheld_.erase({ref.primary_, ref.secondary_});
      // The ownership reads (the journal, a broker's history) can take a while: the lock is checked again last.
      if (!policy_.lock_->still_at_path()) {
        return refusal(true);
      }
    }
    ++sends_;
    auto answer = inner_->cancel(ref, instruction);
    sys::kill_point("send.after_result");
    if (answer) {
      cancelled_.insert(ref.primary_);
    } else {
      give_back(answer.error());
    }
    return answer;
  }

  /** @brief Forwarded. @param query The query. @return The answer. */
  auto bars(atl::BarQuery query) {
    return inner_->bars(std::move(query));
  }
  /** @brief Forwarded. @param instrument The instrument. @return The answer. */
  auto quote(atl::InstrumentId instrument) {
    return inner_->quote(std::move(instrument));
  }
  /** @brief Forwarded. @param subject The instrument. @return The answer. */
  auto instrument(atl::InstrumentId subject) {
    return inner_->instrument(std::move(subject));
  }
  /** @brief Forwarded. @param country The country. @param from The first date. @return The answer. */
  auto calendar(atl::Country country, std::optional<atl::Date> from = std::nullopt) {
    return inner_->calendar(country, std::move(from));
  }
  /** @brief Forwarded. @return The answer. */
  auto holdings() {
    return inner_->holdings();
  }
  /** @brief Forwarded. @param currency The currency. @return The answer. */
  auto buying_power(atl::Currency currency) {
    return inner_->buying_power(std::move(currency));
  }
  /**
   * @brief Forwarded; the orders listed in another market than the account's are noted, never to be cancelled, and with
   *   the ownership rule on, the listing is kept for the cancellations that follow.
   * @return The answer.
   */
  auto working_orders() {
    auto answer = inner_->working_orders();
    if (answer) {
      for (const auto& row : answer.value().orders_) {
        if (row.order_.instrument_.country_ != policy_.market_.country_) {
          foreign_.insert(row.ref_.primary_);
        }
      }
      if (rule_) {
        listing_ = answer.value().orders_;
        claims_.reset();
      }
    }
    return answer;
  }
  /** @brief Forwarded. @param query The query. @return The answer. */
  auto order_history(const atl::OrderHistoryQuery& query) {
    return inner_->order_history(query);
  }
  /** @brief Forwarded. @param instrument The instrument. @return The answer. */
  auto sellable_quantity(atl::InstrumentId instrument) {
    return inner_->sellable_quantity(std::move(instrument));
  }
  /** @brief Forwarded. @param instrument The instrument. @return The answer. */
  auto price_limits(atl::InstrumentId instrument) {
    return inner_->price_limits(std::move(instrument));
  }

private:
  /**
   * @brief Takes a send back off the count when its answer says it did not reach the broker.
   * @param error The answer.
   */
  void give_back(const atl::BrokerError& error) noexcept {
    if (!error.reached_broker_) {
      --sends_;
    }
  }

  // What the ownership rule says of the order a cancellation names: its one row in the last listing, or this
  // boundary's own placement today. The broker gave this boundary that number today for that order, which is the proof
  // the journal's acknowledgement records; it also decides where the journal cannot, for an order no listing shows yet
  // and for a number an earlier placement's line also names (one reused on another day).
  Claim claim_of(const Ref& ref) {
    if (ref.primary_.empty()) {
      return Claim::UNSURE;
    }
    const auto today = market_day(policy_.market_, now_());
    const Accepted* own = nullptr;
    const auto found = accepted_.find(ref.primary_);
    if (found != accepted_.end() && found->second.day_ == today && !found->second.twice_) {
      own = &found->second;
    }
    std::size_t matches = 0;
    std::size_t numbered = 0;
    std::size_t at = 0;
    if (listing_) {
      for (std::size_t i = 0; i < listing_->size(); ++i) {
        numbered += (*listing_)[i].ref_.primary_ == ref.primary_ ? 1 : 0;
        if ((*listing_)[i].ref_ == ref) {
          ++matches;
          at = i;
        }
      }
    }
    if (matches == 0) {
      // Unlisted: the reference this boundary was given, and no listed row carrying its number under another one.
      return own != nullptr && numbered == 0 && own->ref_ == ref ? Claim::OWNED : Claim::UNSURE;
    }
    if (matches > 1) {
      return Claim::UNSURE;
    }
    if (own != nullptr) {
      const auto& row = (*listing_)[at];
      // Another listed row under the run's number: which one is the run's is not shown.
      if (numbered > 1) {
        return Claim::UNSURE;
      }
      // The row carries the run's number today but not the reference or the order the broker gave it: whichever it
      // is, the journal's rule, which matches by number, cannot make it the run's.
      if (!(row.ref_ == own->ref_) || !same_order(row.order_, own->order_, today)) {
        return Claim::UNSURE;
      }
      // Only a date the broker stated today: none, or one it did not state (Kiwoom lists an earlier day's order with
      // one), leaves it to the rule's evidence.
      if (row.order_.ordered_at_ && !row.order_.ordered_date_assumed_) {
        return Claim::OWNED;
      }
    }
    auto claims = claims_ ? *claims_ : rule_(*listing_);
    if (claims.rows_.size() != listing_->size()) {
      return Claim::UNSURE;
    }
    // An answer from records that could not be read whole, or from an incomplete history, is asked again next time.
    if (claims.verified_ && claims.cacheable_) {
      claims_ = claims;
    }
    return claims.rows_[at];
  }

  // Whether a listed row is the order placed today: the same instrument, side and quantity, the same limit when the row
  // shows one, and not dated another day when it states a date (a date the broker did not state proves nothing).
  bool same_order(const atl::OrderSnapshot& row, const atl::OrderRequest& placed, std::int64_t today) const {
    if (
      row.ordered_at_ && !row.ordered_date_assumed_ &&
      (!in_interval(*row.ordered_at_) || market_day(policy_.market_, *row.ordered_at_) != today)
    ) {
      return false;
    }
    const auto same = [](const atl::Decimal64& a, const atl::Decimal64& b) {
      return !atl::decimal_less(a, b) && !atl::decimal_less(b, a);
    };
    return row.instrument_ == placed.instrument_ && row.side_ == placed.side_ &&
      same(row.quantity_, placed.quantity_) && (!row.price_ || (placed.price_ && same(*row.price_, *placed.price_)));
  }

  void tell(const char* kind, const atl::OrderRequest& order, std::string order_id, std::string reason) {
    if (!observer_) {
      return;
    }
    PlacementEvent event;
    event.kind_ = kind;
    event.at_ = now_();
    event.order_ = order;
    event.order_id_ = std::move(order_id);
    event.reason_ = std::move(reason);
    observer_(event);
  }

  Inner* inner_;
  Market* market_;
  PlacementPolicy policy_;
  std::function<std::chrono::system_clock::time_point()> now_;
  std::function<void(const PlacementEvent&)> observer_;
  std::set<std::string> cancelled_;
  std::set<std::string> foreign_;
  std::function<Claims(const std::vector<atl::WorkingOrder<BrokerTag>>&)> rule_;
  std::optional<std::vector<atl::WorkingOrder<BrokerTag>>> listing_;
  std::optional<Claims> claims_;
  // A placement the broker accepted from this boundary: its market day, the order and the reference it was given.
  struct Accepted {
    std::int64_t day_{0};
    atl::OrderRequest order_;
    Ref ref_;
    // Whether the broker gave that number twice today.
    bool twice_{false};
  };
  std::map<std::string, Accepted> accepted_;
  std::map<std::pair<std::string, std::string>, bool> withheld_;
  bool accepted_write_failed_{false};
  std::size_t not_owned_{0};
  std::function<bool()> stopping_;
  std::function<std::optional<atl::strategy::MarketSession>()> decided_in_;
  std::function<std::optional<atl::strategy::MarketSession>()> session_now_;
  std::uint64_t sends_{0};
  bool closed_{false};
};

} // namespace cmdatl
