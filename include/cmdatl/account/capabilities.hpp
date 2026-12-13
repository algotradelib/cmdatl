#pragma once

#include "../brokers/derive.hpp"

#include <algotradelib/broker>
#include <algotradelib/krx>

#include <boost/json.hpp>

namespace cmdatl {

/**
 * @brief What an account's broker offers, by cmdatl's own names, from the library's compile-time constants a command
 *   reads.
 * @tparam Caps The broker's capabilities (`algotradelib::BrokerCaps`), as a session names them.
 * @param clock Whether the account's time moves by command (`clock advance`): a simulated broker only.
 * @return `working_orders`, `price_limits`, `buying_power`, `calendar`, `trigger_price` and `clock`.
 */
template <typename Caps>
boost::json::object account_capabilities(bool clock) {
  return boost::json::object{
    {"working_orders", Caps::has_working_orders},
    {"price_limits", Caps::has_price_limits},
    {"buying_power", Caps::has_buying_power},
    {"calendar", Caps::has_calendar},
    {"trigger_price", Caps::has_trigger_price},
    {"clock", clock},
  };
}

/**
 * @brief What cmdatl assumes about an account where its broker does not say: `trading_day_from_bars` where the broker
 *   publishes no calendar (today trades once the operator file's first symbols have traded today, `TradedToday`), and
 *   `holdings_valuation_only` where cmdatl states the holdings read's scope (`krx::assume_whole_holdings`).
 * @tparam Session The account's trading session.
 * @return The words; empty for a broker that states both.
 */
template <typename Session>
boost::json::array account_assumptions() {
  boost::json::array out;
  if constexpr (!Session::Caps::has_calendar) {
    out.emplace_back("trading_day_from_bars");
  }
  if constexpr (algotradelib::krx::needs_holdings_scope<typename Session::Traits::Config>) {
    out.emplace_back("holdings_valuation_only");
  }
  return out;
}

} // namespace cmdatl
