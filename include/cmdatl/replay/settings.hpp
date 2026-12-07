#pragma once

#include <algotradelib/core>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

/**
 * @file
 * @brief The rules that turn a run's `key=value` arguments into a strategy: the settings, the symbols by the
 *   program's mode, the parameters and the order pricing.
 *
 * `cmdatl::replay::main` (`replay.hpp`) uses them; a project that drives a generated strategy itself includes this
 * header and passes the same arguments. Nothing here loads data or replays.
 */

namespace cmdatl {
namespace replay {

namespace atl = algotradelib;

/**
 * @brief Whether `Strategy` reads the book fields (`reads_top_of_book`, which atlc states for every program once the
 *   library has them); a strategy that does not state it reads none (an older atlc cannot compile a book field).
 */
template <typename Strategy, typename = void>
struct reads_books : std::false_type {};

/** @brief A strategy that states `reads_top_of_book`. */
template <typename Strategy>
struct reads_books<Strategy, std::void_t<decltype(Strategy::reads_top_of_book)>>
: std::bool_constant<Strategy::reads_top_of_book> {};

/**
 * @brief Lets a replay start without books (`ReplayConfig::undefined_book_`), where the library has the setting; an
 *   older library has no book fields and refuses nothing.
 * @param config The configuration.
 */
template <typename Config>
auto allow_undefined_book(Config& config, int) -> decltype(config.undefined_book_ = true, void()) {
  config.undefined_book_ = true;
}

/** @brief A library without the setting: nothing to allow. */
template <typename Config>
void allow_undefined_book(Config&, long) {}

/** @brief The run settings: `key=value` pairs in the order given (later ones win). */
class Settings {
public:
  /**
   * @brief Reads `key=value` arguments.
   * @param argc The argument count.
   * @param argv The arguments; the first is the program.
   * @return The settings.
   */
  static Settings from_args(int argc, char** argv) {
    Settings s;
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      const auto eq = arg.find('=');
      if (eq == std::string::npos) {
        throw std::invalid_argument("expected key=value, got '" + arg + "'");
      }
      const auto key = arg.substr(0, eq);
      if (moved_to_bars(key)) {
        throw std::invalid_argument("`" + key + "` moved to `bars." + key.substr(5) + "`: [data] is now [bars]");
      }
      s.items_.emplace_back(key, arg.substr(eq + 1));
    }
    return s;
  }

  /**
   * @brief Whether `key` is a bar key under its old name, `data.*`, from before `[data]` became `[bars]`.
   * @param key The key.
   * @return Whether it is one; `data.NAME.KEY` of a program's data is not.
   */
  static bool moved_to_bars(const std::string& key) {
    static const std::vector<std::string> old{
      "source",
      "file",
      "close",
      "open",
      "high",
      "low",
      "names",
      "files",
      "symbol",
      "symbols",
      "symbol_column",
      "layout",
      "time",
      "time_format",
      "timezone",
      "stamp",
      "interval",
      "store",
      "store_root",
      "as_of",
      "open_point",
      "columns.open",
      "columns.high",
      "columns.low",
      "columns.close",
      "columns.volume",
    };
    return key.rfind("data.", 0) == 0 && std::find(old.begin(), old.end(), key.substr(5)) != old.end();
  }

  /**
   * @brief Adds `key=value` after the others, so it wins over an earlier value of the key.
   * @param key The key.
   * @param value The value.
   */
  void add(std::string key, std::string value) {
    items_.emplace_back(std::move(key), std::move(value));
  }

  /**
   * @brief The last value of a key.
   * @param key The key.
   * @return Its value, if given.
   */
  std::optional<std::string> get(const std::string& key) const {
    for (auto it = items_.rbegin(); it != items_.rend(); ++it) {
      if (it->first == key) {
        return it->second;
      }
    }
    return std::nullopt;
  }

  /**
   * @brief The last value of a key, or a fallback.
   * @param key The key.
   * @param fallback The value when the key is not given.
   * @return The value.
   */
  std::string get_or(const std::string& key, const std::string& fallback) const {
    return get(key).value_or(fallback);
  }

  /**
   * @brief The value of a key that must be given.
   * @param key The key.
   * @return Its value; throws `std::invalid_argument` when it is not given.
   */
  std::string need(const std::string& key) const {
    const auto v = get(key);
    if (!v) {
      throw std::invalid_argument("missing setting " + key);
    }
    return *v;
  }

  /**
   * @brief Every `prefix.name=value`, as (name, value), in order of first appearance, with the last value.
   * @param prefix The prefix, with its dot.
   * @return The pairs.
   */
  std::vector<std::pair<std::string, std::string>> with_prefix(const std::string& prefix) const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& item : items_) {
      if (item.first.rfind(prefix, 0) != 0) {
        continue;
      }
      const auto name = item.first.substr(prefix.size());
      const auto found = std::find_if(out.begin(), out.end(), [&name](const auto& p) {
        return p.first == name;
      });
      if (found == out.end()) {
        out.emplace_back(name, item.second);
      } else {
        found->second = item.second;
      }
    }
    return out;
  }

private:
  std::vector<std::pair<std::string, std::string>> items_;
};

/**
 * @brief A decimal read from text, or an error naming where it was read.
 * @param text The text.
 * @param where The file and line, for the error.
 * @return The decimal.
 */
inline atl::Decimal64 decimal_of(const std::string& text, const std::string& where) {
  try {
    return atl::Decimal64::parse(text);
  } catch (const std::exception& e) {
    throw std::invalid_argument(where + ": '" + text + "' is not a decimal (" + e.what() + ")");
  }
}

/**
 * @brief The order type `orders.type` names.
 * @param text `market` or `limit`.
 * @return The type.
 */
inline atl::OrderType order_type_of(const std::string& text) {
  if (text == "market") {
    return atl::OrderType::MARKET;
  }
  if (text == "limit") {
    return atl::OrderType::LIMIT;
  }
  throw std::invalid_argument("orders.type is market or limit, not '" + text + "'");
}

/**
 * @brief The symbols a run gives a program, by its mode: for `named`, `instrument.NAME` for each declared
 *   instrument, in declaration order; for `single`, at most one `instrument.*` (none: the data names it); otherwise
 *   every `instrument.*`, in order of first appearance.
 * @tparam Strategy A strategy generated by `atlc`.
 * @param s The settings.
 * @return The symbols, empty for a `single` program given none.
 * @throws std::invalid_argument When a declared instrument has no symbol, or a `single` program is given more than one.
 */
template <typename Strategy>
std::vector<std::string> symbols_of(const Settings& s) {
  const std::string mode = Strategy::atls_mode;
  std::vector<std::string> symbols;
  const auto named = s.with_prefix("instrument.");
  if (mode == "named") {
    for (const auto& name : Strategy::atls_instruments()) {
      const auto found = std::find_if(named.begin(), named.end(), [&name](const auto& p) {
        return p.first == name;
      });
      if (found == named.end()) {
        throw std::invalid_argument(
          "the run gives no symbol for instrument '" + name + "' (instruments." + name + " = \"...\")"
        );
      }
      symbols.push_back(found->second);
    }
  } else if (mode == "single") {
    if (named.size() > 1) {
      throw std::invalid_argument("a single-instrument program takes one entry in [instruments]");
    }
    if (named.size() == 1) {
      symbols.push_back(named.front().second);
    }
  } else {
    for (const auto& entry : named) {
      symbols.push_back(entry.second);
    }
  }
  return symbols;
}

/**
 * @brief Sets every `param.NAME` on a strategy: each value parsed first, then set once whatever its bound says, then
 *   set again, checking every bound against the final values.
 * @tparam Strategy A strategy generated by `atlc`.
 * @param strategy The strategy.
 * @param s The settings.
 * @throws std::invalid_argument When a value is not a number, or the second pass refuses a name or a bound.
 * @throws std::out_of_range When a value does not fit a `double`.
 */
template <typename Strategy>
void set_params(Strategy& strategy, const Settings& s) {
  std::vector<std::pair<std::string, double>> params;
  for (const auto& param : s.with_prefix("param.")) {
    std::size_t used = 0;
    const double value = std::stod(param.second, &used);
    if (used != param.second.size()) {
      throw std::invalid_argument("param." + param.first + ": '" + param.second + "' is not a number");
    }
    params.emplace_back(param.first, value);
  }
  // A generated `set` stores the value, then checks every bound with the values so far, so a bound on another
  // parameter (`real<upper=entry> exit`) could refuse a value the next one makes valid. Every value is set first,
  // whatever the checks say, then set again: the second pass checks every bound against the final values.
  for (const auto& param : params) {
    try {
      strategy.set(param.first, param.second);
    } catch (const std::exception&) {
    }
  }
  for (const auto& param : params) {
    strategy.set(param.first, param.second);
  }
}

/**
 * @brief Sets a strategy's order pricing from `orders.type` (`market` by default) and `orders.offset` (`0`).
 *   Called after the parameters.
 * @tparam Strategy A strategy generated by `atlc`.
 * @param strategy The strategy.
 * @param s The settings.
 * @throws std::invalid_argument When either setting does not parse, or the strategy refuses the pricing.
 */
template <typename Strategy>
void set_pricing(Strategy& strategy, const Settings& s) {
  strategy.set_order_pricing(
    order_type_of(s.get_or("orders.type", "market")), decimal_of(s.get_or("orders.offset", "0"), "orders.offset")
  );
}

} // namespace replay
} // namespace cmdatl
