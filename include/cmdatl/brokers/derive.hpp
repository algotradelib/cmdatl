#pragma once

// What the library states about a built-in broker, read from its traits at compile time, beside cmdatl's own facts
// (`core/builtins.hpp`): demo or not, the tape setting and the login's loader; and the binary's catalog of them, defined
// in `src/catalog.cpp` (the one unit that reads the library's list; a driver never calls it).
// Includes only the facts and the library, so the catalog links no inline function a test builds with its hooks.

#include "../core/builtins.hpp"

#include <algotradelib/broker>
#include <algotradelib/live>
#include <algotradelib/src/network/login_variables.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace cmdatl {
namespace brokers {

/**
 * @brief The venue cmdatl names on an order: KRX for a built-in that requires one named (checked against the client in
 *   `facts_of`), else `UNSPECIFIED`, as for the mock and a broker folder's client.
 * @tparam Traits The session's traits.
 * @return The venue.
 */
template <typename Traits>
constexpr algotradelib::Venue order_route_of() {
  return builtin::find(Traits::name) != nullptr && algotradelib::BrokerSetup<Traits>::requires_order_venue ?
    algotradelib::Venue::KRX :
    algotradelib::Venue::UNSPECIFIED;
}

/**
 * @brief Whether a row asks for the login and names the market the library states for the broker.
 * @tparam Traits The client's traits.
 * @param row The row.
 * @return True when they agree.
 */
template <typename Traits>
constexpr bool agrees_with_library(const builtin::Facts& row) {
  using Setup = algotradelib::BrokerSetup<Traits>;
  if (row.field_count_ != Setup::login_fields.size() || !Setup::market) {
    return false;
  }
  for (const auto& stated : Setup::login_fields) {
    std::size_t found = 0;
    for (std::size_t i = 0; i < row.field_count_; ++i) {
      const auto& field = row.fields_[i];
      const bool same = field.json_ == stated.name_ && field.default_ == stated.default_ &&
        (field.optional_ || !field.default_.empty()) == stated.optional_;
      found += same ? 1 : 0;
    }
    if (found != 1) {
      return false;
    }
  }
  return builtin::market_row(row.market_).currency_ == Setup::market->currency_ &&
    (row.market_ == "kr") == (Setup::market->venue_ == algotradelib::Venue::COMBINED) &&
    (!Setup::requires_order_venue || order_route_of<Traits>() == Setup::market->order_venue_);
}

/**
 * @brief The row of `builtin::FACTS` for a client, found at compile time; a client without one does not compile.
 * @tparam Client A blocking client.
 * @return The row.
 */
template <typename Client>
constexpr const builtin::Facts& facts_of() {
  using Traits = algotradelib::BrokerTraits<Client>;
  constexpr auto unnamed = algotradelib::Venue::UNSPECIFIED;
  constexpr const builtin::Facts* row = builtin::find(Traits::name);
  static_assert(row != nullptr, "the client has no row in cmdatl's builtin::FACTS (core/builtins.hpp)");
  static_assert(
    agrees_with_library<Traits>(*row), "a builtin::FACTS row's login fields or market are not the library's"
  );
  static_assert(
    row->fractional_quantity_ == builtin::fractional_quantity<algotradelib::BrokerCaps<Client>> &&
      row->fractional_asked_ == builtin::fractional_asked<Traits>,
    "a builtin::FACTS row and the client disagree on fractions of a share or coin"
  );
  // A fixed window phases only KRX: any other market's phase comes from the broker's stated session hours.
  static_assert(
    row->market_ == "kr" || algotradelib::BrokerCaps<Client>::has_calendar_sessions,
    "a builtin::FACTS row outside the kr market needs a client that states its session hours (has_calendar_sessions)"
  );
  // cmdatl names no venue where the broker sends an unnamed order where it sends a named one (KIS: KRX; Toss: nowhere
  // in particular); a broker that needs one named gets KRX, which it must route to.
  constexpr auto route = order_route_of<Traits>();
  static_assert(
    route == unnamed ?
      Traits::effective_route(unnamed) == Traits::effective_route(algotradelib::Venue::KRX) :
      Traits::effective_route(route) == route,
    "the venue cmdatl names does not match where the client sends an order"
  );
  return *row;
}

/**
 * @brief Whether a client has a row of `builtin::FACTS`: a listed client without one is not offered, and nothing but
 *   its traits name is compiled for it.
 * @tparam Client A client.
 */
template <typename Client>
inline constexpr bool has_facts = builtin::find(algotradelib::BrokerTraits<Client>::name) != nullptr;

/** @brief C++17 detection of a config's `token_identity()`: a broker that saves an access token (Alpaca has none). */
template <typename Config, typename = void>
struct HasTokenIdentity : std::false_type {};
template <typename Config>
struct HasTokenIdentity<Config, std::void_t<decltype(std::declval<const Config&>().token_identity())>>
: std::true_type {};
/**
 * @brief The lane rule of a client's depth stream (`BrokerTraits<Client>::DepthStream::accepts`, the rule its
 *   `set_books` applies), or null for a client whose traits declare no depth stream or one without the rule.
 */
template <typename Traits, typename = void>
struct DepthLanes {
  /** @brief None. */
  static constexpr bool (*accepts)(const algotradelib::InstrumentId&) = nullptr;
};
template <typename Traits>
struct DepthLanes<
  Traits, std::void_t<decltype(Traits::DepthStream::accepts(std::declval<const algotradelib::InstrumentId&>()))>
> {
  /** @brief The stream's own. */
  static constexpr bool (*accepts)(const algotradelib::InstrumentId&) = &Traits::DepthStream::accepts;
};

/**
 * @brief Reads a stored login with the library's loaders, as a run will: the config, and the account where the login
 *   carries it (a broker that lists no accounts).
 * @tparam Client The client.
 * @param text The login.
 * @param origin Where it came from, for the loaders' messages.
 * @return The library's identity of the login's key, which names its saved access token; empty for a broker that
 *   saves none.
 * @throws std::runtime_error with the library's message (the field, never its value).
 */
template <typename Client>
std::string read_login(const std::string& text, const std::string& origin) {
  using Traits = algotradelib::BrokerTraits<Client>;
  typename Traits::Config config;
  config.from_json_text(text, origin);
  if constexpr (!algotradelib::BrokerCaps<Client>::has_account_discovery) {
    typename Traits::Account account;
    account.from_json_text(text, origin);
  }
  if constexpr (HasTokenIdentity<typename Traits::Config>::value) {
    return config.token_identity();
  } else {
    return std::string();
  }
}

/**
 * @brief The key a login document of a broker that lists its accounts carries the account's number under, learned
 *   from the broker by `auth login` (KIS's login carries it as one of its fields, under the same name).
 */
inline constexpr std::string_view ACCOUNT_NUMBER_KEY = "account_number";

/**
 * @brief Whether a client is an account whose login names no account: it lists none (`has_account_discovery`) and no
 *   field of its login is the number (`ACCOUNT_NUMBER_KEY`). The operator names the account at `auth login`, and the
 *   name is stored under `ACCOUNT_NUMBER_KEY` as a learned number is.
 * @tparam Client The client.
 * @return Whether it is.
 */
template <typename Client>
constexpr bool names_account() {
  constexpr const auto& facts = facts_of<Client>();
  if (!facts.account_ || algotradelib::BrokerCaps<Client>::has_account_discovery) {
    return false;
  }
  for (std::size_t i = 0; i < facts.field_count_; ++i) {
    if (facts.fields_[i].json_ == ACCOUNT_NUMBER_KEY) {
      return false;
    }
  }
  return true;
}

/**
 * @brief The variables of a client's login (`network::login_variables`).
 * @tparam Client The client.
 * @param demo Whether the demo login's.
 * @return Them; none for the demo of a broker without one.
 */
template <typename Client>
std::vector<algotradelib::network::LoginVariable> login_variables(bool demo) {
  return algotradelib::network::login_variables<Client>(demo);
}

/**
 * @brief A client's login from its variables, where the client's config takes it.
 * @tparam Client The client.
 * @param demo Whether the demo login.
 * @return The document, or none; one without the account number trading needs is given (market data does without).
 */
template <typename Client>
std::optional<std::string> login_from_variables(bool demo) {
  auto text = algotradelib::network::login_from_variables<Client>(demo);
  if (text) {
    try {
      typename algotradelib::BrokerTraits<Client>::Config config;
      config.from_json_text(*text, "the environment's login");
    } catch (const std::exception&) {
      return std::nullopt;
    }
  }
  return text;
}

/**
 * @brief A built-in broker: cmdatl's facts, whether its config has a demo, its login's loader (`read_login`), the
 *   intervals its traits list (`served_intervals`), whether it states buying power, and whether
 *   it saves an access token, whether it lists its accounts and is traded as one (its login then stores the number
 *   `auth login` learns), whether its login names no account (`names_account`), its depth stream's lane rule
 *   (`DepthLanes`), or null, whether a demo account reads market data with the real login, and its login's variables
 *   and their reading.
 */
struct Entry {
  const builtin::Facts* facts_{nullptr};
  bool has_demo_{false};
  std::string (*read_login_)(const std::string& text, const std::string& origin){nullptr};
  std::vector<std::string> intervals_;
  bool buying_power_{false};
  bool saves_token_{false};
  bool discovers_{false};
  bool names_account_{false};
  bool (*accepts_)(const algotradelib::InstrumentId&){nullptr};
  bool real_market_data_on_demo_{false};
  std::vector<algotradelib::network::LoginVariable> (*login_variables_)(bool demo){nullptr};
  std::optional<std::string> (*login_from_variables_)(bool demo){nullptr};
};

/**
 * @brief Why a run on a broker's account refuses its spec's `bars.interval`, or nothing.
 * @param interval The value (default `1d`).
 * @param serves Whether the broker serves an interval.
 * @return Why, or nothing.
 */
template <typename Serves>
std::optional<std::string> interval_refusal(const std::string& interval, Serves serves) {
  const auto named = algotradelib::bar_interval_named(interval);
  if (!named || !algotradelib::live::trades_interval(*named)) {
    return "bars.interval = \"" + interval + "\": a run trades bars of " +
      std::string(algotradelib::live::traded_intervals);
  }
  if (!serves(*named)) {
    return "bars.interval = \"" + interval + "\": this account's broker does not serve it";
  }
  return std::nullopt;
}

/**
 * @brief A client's entry, from its traits.
 * @tparam Client The client.
 * @return The entry.
 */
template <typename Client>
Entry entry() {
  Entry out{
    &facts_of<Client>(), algotradelib::BrokerSetup<algotradelib::BrokerTraits<Client>>::has_demo, &read_login<Client>,
    {}, algotradelib::BrokerCaps<Client>::has_buying_power,
    HasTokenIdentity<typename algotradelib::BrokerTraits<Client>::Config>::value
  };
  // Only an account cmdatl trades needs its number: a bar source's login (Kiwoom, Toss) is stored as typed.
  out.discovers_ = algotradelib::BrokerCaps<Client>::has_account_discovery && facts_of<Client>().account_;
  out.names_account_ = names_account<Client>();
  for (const auto interval : algotradelib::BrokerTraits<Client>::served_intervals) {
    out.intervals_.push_back(algotradelib::bar_interval_name(interval));
  }
  out.accepts_ = DepthLanes<algotradelib::BrokerTraits<Client>>::accepts;
  out.real_market_data_on_demo_ =
    algotradelib::BrokerSetup<algotradelib::BrokerTraits<Client>>::demo_needs_real_market_data;
  out.login_variables_ = &login_variables<Client>;
  out.login_from_variables_ = &login_from_variables<Client>;
  return out;
}

/** @brief A client list's positions by traits name (`List` is an `algotradelib::type_list`). */
template <typename List>
struct ListedClients;
template <typename... Clients>
struct ListedClients<algotradelib::type_list<Clients...>> {
  /**
   * @brief The position of the client a name belongs to.
   * @param name A traits name.
   * @return Its position, or the list's size where no client has it.
   */
  static constexpr std::size_t position(std::string_view name) {
    const std::array<std::string_view, sizeof...(Clients)> names{algotradelib::BrokerTraits<Clients>::name...};
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (names[i] == name) {
        return i;
      }
    }
    return names.size();
  }
  /** @brief The client at a position. */
  template <std::size_t I>
  using At = std::tuple_element_t<I, std::tuple<Clients...>>;
};

/**
 * @brief Whether a client list holds the client of every row of `builtin::FACTS` (a row naming no listed client is a
 *   typo or a broker the library removed).
 * @tparam List An `algotradelib::type_list`.
 * @return True when it does.
 */
template <typename List>
constexpr bool lists_every_row() {
  for (const auto& facts : builtin::FACTS) {
    if (ListedClients<List>::position(facts.name_) == List::size) {
      return false;
    }
  }
  return true;
}

/**
 * @brief The entries of the rows whose client a list holds, in `builtin::FACTS`' order; a listed client without a row
 *   has none.
 * @tparam List An `algotradelib::type_list`.
 * @tparam I The rows' positions.
 * @return The entries.
 */
template <typename List, std::size_t... I>
std::vector<Entry> catalog_of(std::index_sequence<I...>) {
  std::vector<Entry> out;
  const auto add = [&](auto row) {
    constexpr std::size_t at = ListedClients<List>::position(builtin::FACTS[decltype(row)::value].name_);
    if constexpr (at < List::size) {
      out.push_back(entry<typename ListedClients<List>::template At<at>>());
    }
  };
  (add(std::integral_constant<std::size_t, I>{}), ...);
  return out;
}

/**
 * @brief The entries of the rows whose client a list holds, in `builtin::FACTS`' order.
 * @tparam List An `algotradelib::type_list`.
 * @return The entries.
 */
template <typename List>
std::vector<Entry> catalog_of() {
  return catalog_of<List>(std::make_index_sequence<builtin::FACTS.size()>{});
}

/**
 * @brief The binary's built-in brokers (`src/catalog.cpp`, the static library `cmdatl_builtins`).
 * @return Them, in `builtin::FACTS`' order.
 */
const std::vector<Entry>& catalog();

/**
 * @brief A built-in broker by the user's word, mapped with `builtin::from_word`.
 * @param word The word, such as `toss`.
 * @return Its entry, or null.
 */
const Entry* find_entry(std::string_view word);

} // namespace brokers
} // namespace cmdatl
