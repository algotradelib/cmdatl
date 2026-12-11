#pragma once

// The market an account trades, from its broker's row of the facts (`core/builtins.hpp`): `kr` for KIS, the mock and
// broker folders, `us` for Alpaca, `crypto` for Upbit, `crypto-usdt` for Binance. Every account path takes its
// instruments, the calendar's country, the currency, the account's day and the phase from here, never from a KRX
// constant.

#include "../brokers/derive.hpp"
#include "../core/builtins.hpp"
#include "../core/time.hpp"
#include "./operator.hpp"

#include <algotradelib/broker>
#include <algotradelib/strategy>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace cmdatl {

/** @brief The market an account trades. */
struct AccountMarket {
  /** @brief `kr`, `us`, `crypto` or `crypto-usdt`. */
  std::string word_;
  /** @brief The calendar's country and the instruments'. */
  algotradelib::Country country_{algotradelib::Country::KR};
  /** @brief The instruments' venue: KRX and NXT combined in `kr`, unspecified in `us` (the broker routes). */
  algotradelib::Venue venue_{algotradelib::Venue::COMBINED};
  /** @brief Every amount's currency. */
  algotradelib::Currency currency_{algotradelib::Currency::krw()};
  /**
   * @brief The regular session at a fixed offset: it dates the account's day, and phases only where the broker states
   *   no session hours (`market_phase`).
   */
  algotradelib::strategy::SessionWindow window_{algotradelib::strategy::SessionWindow::krx()};
};

/**
 * @brief A market by its word.
 * @param word `kr`, `us`, `crypto`, `crypto-usdt`; any other word is `kr`.
 * @return The market: KRX's for `kr`; for `us` the US regular session, 09:30-16:00 at a fixed UTC-5, as replay's `us`
 *   preset; for `crypto` the whole UTC day, in won, with no venue (the broker is the market); `crypto-usdt` the same in
 *   USDT.
 */
inline AccountMarket market_of_word(const std::string& word) {
  AccountMarket market;
  if (word == "crypto" || word == "crypto-usdt") {
    market.word_ = word;
    market.venue_ = algotradelib::Venue::UNSPECIFIED;
    if (word == "crypto-usdt") {
      market.currency_ = algotradelib::Currency{"USDT"};
    }
    market.window_.open_ = std::chrono::minutes(0);
    market.window_.close_ = std::chrono::hours(24);
    market.window_.utc_offset_ = std::chrono::minutes(0);
    market.window_.source_ = "continuous trading, days counted in UTC (cmdatl's crypto market)";
    return market;
  }
  if (word != "us") {
    market.word_ = "kr";
    return market;
  }
  market.word_ = "us";
  market.country_ = algotradelib::Country::US;
  market.venue_ = algotradelib::Venue::UNSPECIFIED;
  market.currency_ = algotradelib::Currency::usd();
  market.window_.open_ = std::chrono::hours(9) + std::chrono::minutes(30);
  market.window_.close_ = std::chrono::hours(16);
  market.window_.utc_offset_ = std::chrono::hours(-5);
  market.window_.source_ =
    "US regular session, 09:30-16:00 at UTC-5 (cmdatl's us market; daylight saving is not modelled)";
  return market;
}

/**
 * @brief The market of an operator file's account: its built-in broker's row, `kr` for the mock and a broker folder.
 * @param config The operator's file.
 * @return The market.
 */
inline AccountMarket account_market(const OperatorConfig& config) {
  return market_of_word(std::string(builtin::account_market_word(config.broker_)));
}

/**
 * @brief An instrument of the market.
 * @param market The market.
 * @param symbol The symbol.
 * @return The instrument.
 */
inline algotradelib::InstrumentId instrument_of(const AccountMarket& market, const std::string& symbol) {
  return {market.country_, market.venue_, symbol};
}

/**
 * @brief The account's date of an instant, at the window's offset: the KST date in `kr`; in `us` a day that starts at
 *   05:00 UTC (00:00 EST, 01:00 EDT), outside every US session in both seasons.
 * @param market The market.
 * @param at The instant.
 * @return Days from 1970-01-01.
 */
inline std::int64_t market_day(const AccountMarket& market, Clock::time_point at) {
  return utc_day(at + market.window_.utc_offset_);
}

/**
 * @brief The market's phase at an instant: from the session hours the calendar states where the broker states them
 *   (`Caps::has_calendar_sessions`), else the window's on the calendar's trading days.
 * @tparam Caps The market session's capabilities.
 * @param market The market.
 * @param calendar The calendar read, or null when none could be read.
 * @param at The instant.
 * @return The phase; `UNKNOWN` without a calendar where the broker states session hours.
 */
template <typename Caps>
algotradelib::strategy::MarketPhase market_phase(
  const AccountMarket& market, const algotradelib::TradingCalendar* calendar, Clock::time_point at
) {
  if constexpr (Caps::has_calendar_sessions) {
    return calendar != nullptr ?
      algotradelib::strategy::stated_session_phase(*calendar, at) :
      algotradelib::strategy::MarketPhase::UNKNOWN;
  } else {
    const auto trading =
      calendar != nullptr ? calendar->is_trading_day(market.window_.local_date(at)) : std::optional<bool>();
    return market.window_.phase(at, trading);
  }
}

/**
 * @brief A market-data session for a broker that publishes no trading calendar (Kiwoom), stating one of its own: today,
 *   open, once one of the account's first symbols has a daily bar dated today with volume, and no day before that.
 *
 * So the phase is the market's window on a day the broker's own trades show, and `UNKNOWN` (every placement refused)
 * before the window opens or the day's first trade, on a holiday and at a weekend; it never assumes a day trades, and
 * a trade before the open (an off-hours session) proves nothing, so `PRE_OPEN` is never reached. A proof is kept for the
 * rest of the day, so later answers make no request; until then each answer reads up to `PROBES` daily bars, and a
 * failed read proves nothing. Every other call is forwarded.
 * @tparam Session The broker's session.
 */
template <typename Session>
class TradedToday {
public:
  /** @brief The broker's capabilities, with a calendar of one day and no session hours (the window phases it). */
  struct Caps : Session::Caps {
    static constexpr bool has_calendar = true;
    static constexpr bool has_calendar_range = false;
    static constexpr bool has_calendar_sessions = false;
  };
  /** @brief The broker's tag, traits and order reference, as the run's recording session names them. */
  using BrokerTag = typename Session::BrokerTag;
  using Traits = typename Session::Traits;
  using Ref = typename Session::Ref;
  /** @brief How many of the account's symbols are read, in order, for the proof. */
  static constexpr std::size_t PROBES = 3;

  /** @brief The broker, as its messages name it. */
  static constexpr std::string_view broker_name() {
    return Session::broker_name();
  }

  /**
   * @brief Borrows the session.
   * @param session The broker's session; it must outlive this.
   * @param market The account's market: the calendar's country, the instruments and the local date.
   * @param symbols The operator file's `limits.symbols`; the first `PROBES` are read.
   * @param now The clock.
   */
  TradedToday(
    Session& session, AccountMarket market, std::vector<std::string> symbols,
    std::function<Clock::time_point()> now =
      [] {
        return Clock::now();
      }
  )
  : session_(&session), market_(std::move(market)), symbols_(std::move(symbols)), now_(std::move(now)) {}

  /**
   * @brief Today, open, once proven; else a calendar of no day, as for another country than the account's.
   * @param country The market.
   * @return The calendar.
   */
  algotradelib::Result<algotradelib::TradingCalendar> calendar(
    algotradelib::Country country, std::optional<algotradelib::Date> /*from: always today*/ = std::nullopt
  ) {
    namespace atl = algotradelib;
    atl::TradingCalendar calendar;
    calendar.country_ = country;
    calendar.received_at_ = now_();
    if (country != market_.country_) {
      return atl::Result<atl::TradingCalendar>(std::move(calendar));
    }
    const auto at = calendar.received_at_;
    const auto today = market_.window_.local_date(at);
    if (at < market_.window_.opens_at(at)) {
      return atl::Result<atl::TradingCalendar>(std::move(calendar));
    }
    if (!proven_ || !(*proven_ == today)) {
      proven_.reset();
      for (std::size_t i = 0; i < symbols_.size() && i < PROBES && !proven_; ++i) {
        atl::BarQuery query;
        query.instrument_ = instrument_of(market_, symbols_[i]);
        query.interval_ = atl::BarInterval::ONE_DAY;
        query.count_ = 1;
        const auto series = session_->bars(std::move(query));
        if (series && traded_on(series.value(), today)) {
          proven_ = today;
        }
      }
    }
    if (proven_) {
      atl::TradingDay day;
      day.date_ = today;
      day.open_ = true;
      calendar.days_.push_back(day);
    }
    return atl::Result<atl::TradingCalendar>(std::move(calendar));
  }

  /** @brief Forwarded. @param instrument The instrument. @return The answer. */
  auto quote(algotradelib::InstrumentId instrument) {
    return session_->quote(std::move(instrument));
  }
  /** @brief Forwarded: the instrument's reference data. @param subject The instrument. @return The answer. */
  auto instrument(algotradelib::InstrumentId subject) {
    return session_->instrument(std::move(subject));
  }
  /** @brief Forwarded. @param instrument The instrument. @return The answer. */
  auto price_limits(algotradelib::InstrumentId instrument) {
    return session_->price_limits(std::move(instrument));
  }
  /** @brief Forwarded. @param query The query. @return The answer. */
  auto bars(algotradelib::BarQuery query) {
    return session_->bars(std::move(query));
  }

private:
  /**
   * @brief Whether a daily series' newest bar is dated today, at the market's offset, with volume.
   * @param series The series.
   * @param today The market's date.
   * @return Whether it is.
   */
  bool traded_on(const algotradelib::BarSeries& series, const algotradelib::Date& today) const {
    namespace atl = algotradelib;
    if (series.bars_.empty() || !atl::decimal_less(atl::Decimal64(0, 0), series.bars_.back().volume_)) {
      return false;
    }
    // A bar stamped at its end belongs to the instant before.
    const auto stamp = series.stamp_ == atl::BarStamp::OPEN ?
      series.bars_.back().timestamp_ :
      series.bars_.back().timestamp_ - std::chrono::system_clock::duration(1);
    return market_.window_.local_date(stamp) == today;
  }

  Session* session_;
  AccountMarket market_;
  std::vector<std::string> symbols_;
  std::function<Clock::time_point()> now_;
  std::optional<algotradelib::Date> proven_;
};

/** @brief Whether a market-data session states its trading day itself (`TradedToday`), so a run reads it often. */
template <typename Market>
struct ProvesTradingDay : std::false_type {};
template <typename Session>
struct ProvesTradingDay<TradedToday<Session>> : std::true_type {};

/**
 * @brief The operator file's run budget as the library's limits: `run_budget_` in the account's currency and
 *   `run_fees_`; both empty without `limits.budget`. Nothing else is set.
 * @param config The operator's file.
 * @return The limits.
 */
inline algotradelib::strategy::RiskLimits run_budget_limits(const OperatorConfig& config) {
  namespace atl = algotradelib;
  atl::strategy::RiskLimits limits;
  if (config.limits_.budget_.empty()) {
    return limits;
  }
  limits.run_budget_ = atl::Money{atl::Decimal64::parse(config.limits_.budget_), account_market(config).currency_};
  const auto& f = *config.limits_.fees_;
  atl::strategy::RunFees fees;
  fees.commission_rate_ = atl::Decimal64::parse(f.commission_rate_);
  fees.commission_minimum_ = atl::Decimal64::parse(f.commission_minimum_);
  if (!f.institution_rate_.empty()) {
    fees.institution_rate_ = atl::Decimal64::parse(f.institution_rate_);
  }
  if (!f.sell_tax_rate_.empty()) {
    fees.sell_tax_rate_ = atl::Decimal64::parse(f.sell_tax_rate_);
  }
  limits.run_fees_ = fees;
  return limits;
}

} // namespace cmdatl
