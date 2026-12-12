// The built-in brokers' catalog: cmdatl's facts (`core/builtins.hpp`) checked against the library's compile-time list
// (every row names a listed client; a listed client without a row is not offered), and what the library states about
// each, read from its traits. Includes nothing of cmdatl's but the facts and
// `brokers/derive.hpp`, so no inline function a test builds with its hooks is linked from here.

#include <algotradelib/builtin_brokers>
#include <cmdatl/brokers/derive.hpp>

#include <string_view>
#include <vector>

namespace cmdatl {
namespace brokers {

// A renamed or removed client fails the build, never a command.
static_assert(
  lists_every_row<algotradelib::builtin_brokers>(),
  "a row of builtin::FACTS (core/builtins.hpp) names no client in algotradelib::builtin_brokers"
);

/** @brief Whether a client's row holds what its traits state. */
template <typename Client>
constexpr bool row_matches_library() {
  using Setup = algotradelib::BrokerSetup<algotradelib::BrokerTraits<Client>>;
  constexpr const auto& row = facts_of<Client>();
  constexpr auto route = Setup::requires_order_venue ? algotradelib::Venue::KRX : algotradelib::Venue::UNSPECIFIED;
  return row.real_market_data_on_demo_ == Setup::demo_needs_real_market_data &&
    row.token_minute_code_ == Setup::token_minute_code && venue_named(row.order_route_) == route;
}
template <typename... Clients>
constexpr bool rows_match_library(algotradelib::type_list<Clients...>) {
  return sizeof...(Clients) == builtin::FACTS.size() && (row_matches_library<Clients>() && ...);
}
static_assert(rows_match_library(algotradelib::builtin_brokers{}), "a row of builtin::FACTS differs from the library");

const std::vector<Entry>& catalog() {
  static const std::vector<Entry> list = catalog_of<algotradelib::builtin_brokers>();
  return list;
}

const Entry* find_entry(std::string_view word) {
  const auto* facts = builtin::from_word(word);
  for (const auto& one : catalog()) {
    if (facts != nullptr && one.facts_ == facts) {
      return &one;
    }
  }
  return nullptr;
}

} // namespace brokers
} // namespace cmdatl
