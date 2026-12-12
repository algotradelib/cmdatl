#pragma once

// What the library states about a built-in broker, read from its traits at compile time, beside cmdatl's own facts
// (`core/builtins.hpp`): demo or not, the tape setting and the login's loader; and the binary's catalog of them, defined
// in `src/catalog.cpp` (the one unit that reads the library's list; a driver never calls it).
// Includes only the facts and the library, so the catalog links no inline function a test builds with its hooks.

#include "../core/builtins.hpp"

#include <algotradelib/broker>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace cmdatl {
namespace brokers {

/** @brief cmdatl's interval words (`spec::INTERVALS`), of which a built-in's served intervals are taken. */
inline constexpr std::array<std::string_view, 11> INTERVAL_WORDS{
  "1m", "3m", "5m", "10m", "15m", "30m", "1h", "4h", "1d", "1w", "1mo"
};

/**
 * @brief A venue by its name (`algotradelib::venue_name`).
 * @param name The name, such as `KRX`.
 * @return The venue; `UNSPECIFIED` for an empty or unknown name.
 */
constexpr algotradelib::Venue venue_named(std::string_view name) {
  for (const auto venue : algotradelib::all_venues) {
    if (!name.empty() && algotradelib::venue_name(venue) == name) {
      return venue;
    }
  }
  return algotradelib::Venue::UNSPECIFIED;
}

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

/** @brief C++17 detection of a config's members `is_demo_` (`HasDemo`) and `market_tape_` (`HasTape`). */
template <typename Config, typename = void>
struct HasDemo : std::false_type {};
template <typename Config>
struct HasDemo<Config, std::void_t<decltype(std::declval<Config&>().is_demo_)>> : std::true_type {};
template <typename Config, typename = void>
struct HasTape : std::false_type {};
template <typename Config>
struct HasTape<Config, std::void_t<decltype(std::declval<Config&>().market_tape_)>> : std::true_type {};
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

/** @brief C++17 detection of a config's holdings settings (`holdings_venue_` and both scopes: Kiwoom). */
template <typename Config, typename = void>
struct HasHoldingsScope : std::false_type {};
template <typename Config>
struct HasHoldingsScope<
  Config,
  std::void_t<
    decltype(std::declval<Config&>().holdings_venue_), decltype(std::declval<Config&>().holdings_position_scope_),
    decltype(std::declval<Config&>().holdings_sellable_scope_)
  >
> : std::true_type {};

/**
 * @brief Whether a config is a demo login's.
 * @param config The config.
 * @return Its `is_demo_` where it has one, else false (a broker without a demo).
 */
template <typename Config>
bool is_demo(const Config& config) {
  if constexpr (HasDemo<Config>::value) {
    return config.is_demo_;
  } else {
    static_cast<void>(config);
    return false;
  }
}

/**
 * @brief Reads KRX's tape alone wherever a config chooses one (KIS, Kiwoom; the library's default is KRX and NXT
 *   combined), so a daily bar closes at 15:30 and bars never come from another book than the quotes.
 * @param config The config.
 */
template <typename Config>
void set_tape(Config& config) {
  if constexpr (HasTape<Config>::value) {
    config.market_tape_ = decltype(config.market_tape_)::KRX;
  } else {
    static_cast<void>(config);
  }
}

/**
 * @brief States, where a config has the settings, what the broker leaves undocumented (Kiwoom): the KRX holdings request
 *   lists every position, the venue only pricing it, and a row's tradable quantity covers the whole holding; asserted
 *   on one demo share (2026-10-06), and checked on the real account before its first order.
 * @param config The config.
 */
template <typename Config>
void set_holdings_scope(Config& config) {
  if constexpr (HasHoldingsScope<Config>::value) {
    config.holdings_venue_ = algotradelib::Venue::KRX;
    config.holdings_position_scope_ = decltype(config.holdings_position_scope_)::VALUATION_ONLY;
    config.holdings_sellable_scope_ = decltype(config.holdings_sellable_scope_)::WHOLE_HOLDING;
  } else {
    static_cast<void>(config);
  }
}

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
 * @brief The variable a build with `CMDATL_AUTH_ENV` reads the account's name from, for a broker whose login names no
 *   account (`names_account`).
 * @param word The broker's word (`upbit`).
 * @return The variable (`UPBIT_ACCOUNT_NAME`).
 */
inline std::string account_name_variable(std::string_view word) {
  std::string out;
  for (const char c : word) {
    out += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c == '-' ? '_' : c;
  }
  return out + "_ACCOUNT_NAME";
}

/**
 * @brief A built-in broker: cmdatl's facts, whether its config has a demo, its login's loader (`read_login`), of
 *   cmdatl's interval words those its traits serve (`supports_interval`), whether it states buying power, and whether
 *   it saves an access token, whether it lists its accounts and is traded as one (its login then stores the number
 *   `auth login` learns), whether its login names no account (`names_account`), its depth stream's lane rule
 *   (`DepthLanes`), or null, and whether a demo account reads market data with the real login.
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
};

/**
 * @brief Of cmdatl's interval words, those a client serves (`supports_interval`).
 * @tparam Caps The client's `algotradelib::BrokerCaps`.
 * @return The words, in `INTERVAL_WORDS` order.
 */
template <typename Caps>
std::vector<std::string> served_intervals() {
  std::vector<std::string> out;
  for (const auto word : INTERVAL_WORDS) {
    for (const auto interval : algotradelib::all_bar_intervals) {
      if (algotradelib::bar_interval_name(interval) == word && Caps::supports_interval(interval)) {
        out.emplace_back(word);
      }
    }
  }
  return out;
}

/**
 * @brief A client's entry, from its traits.
 * @tparam Client The client.
 * @return The entry.
 */
template <typename Client>
Entry entry() {
  Entry out{
    &facts_of<Client>(), HasDemo<typename algotradelib::BrokerTraits<Client>::Config>::value, &read_login<Client>, {},
    algotradelib::BrokerCaps<Client>::has_buying_power,
    HasTokenIdentity<typename algotradelib::BrokerTraits<Client>::Config>::value
  };
  // Only an account cmdatl trades needs its number: a bar source's login (Kiwoom, Toss) is stored as typed.
  out.discovers_ = algotradelib::BrokerCaps<Client>::has_account_discovery && facts_of<Client>().account_;
  out.names_account_ = names_account<Client>();
  out.intervals_ = served_intervals<algotradelib::BrokerCaps<Client>>();
  out.accepts_ = DepthLanes<algotradelib::BrokerTraits<Client>>::accepts;
  out.real_market_data_on_demo_ =
    algotradelib::BrokerSetup<algotradelib::BrokerTraits<Client>>::demo_needs_real_market_data;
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
