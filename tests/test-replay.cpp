// The replay module (include/cmdatl/replay/): the settings' rules against hand-written strategies with a generated
// strategy's interface, the loaders' rules on files written here, the replay through `cmdatl::replay::main` with the
// hand-written program of run-strategy.hpp, and a generated sweep of hostile settings and files.
// replay.hpp is included first and alone, so the module is shown to need nothing of cmdatl's or a generated strategy's.
#include <cmdatl/replay/replay.hpp>

#include <cmdatl/replay/fetch.hpp>

#include "./run-strategy.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

namespace replay = cmdatl::replay;
namespace atl = algotradelib;

/**
 * @brief Settings from `key=value` arguments, as a driver's command line gives them.
 * @param args The arguments.
 * @return The settings.
 */
replay::Settings settings(std::vector<std::string> args) {
  std::vector<char*> argv{const_cast<char*>("run")};
  for (auto& arg : args) {
    argv.push_back(arg.data());
  }
  return replay::Settings::from_args(static_cast<int>(argv.size()), argv.data());
}

/** @brief A directory of its own for a test's files, removed with everything in it. */
class Scratch {
public:
  /** @brief Makes it under the system's temporary directory. */
  Scratch() {
    static std::atomic<int> count{0};
    path_ = std::filesystem::temp_directory_path() /
      ("cmdatl-replay-" + std::to_string(::getpid()) + "-" + std::to_string(count++));
    std::filesystem::remove_all(path_);
    std::filesystem::create_directories(path_);
  }

  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;

  /** @brief Removes it. */
  ~Scratch() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  /**
   * @brief Writes a file in it.
   * @param name The file's name.
   * @param text The contents.
   * @return Its path.
   */
  std::string write(const std::string& name, const std::string& text) const {
    const auto path = path_ / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return path.string();
  }

  /**
   * @brief A path in it.
   * @param name The name.
   * @return The path.
   */
  std::string at(const std::string& name) const {
    return (path_ / name).string();
  }

private:
  std::filesystem::path path_;
};

/**
 * @brief Reads a whole file.
 * @param path The file.
 * @return Its contents, or empty.
 */
std::string slurp(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

/** @brief What `cmdatl::replay::main` gave. */
struct Replayed {
  /** @brief Its return. */
  int exit_{-1};
  /** @brief What it printed on standard output. */
  std::string out_;
  /** @brief What it printed on standard error. */
  std::string err_;
};

/**
 * @brief Runs `cmdatl::replay::main` with arguments, a fill model's maker and maybe the measures' maker, its standard
 *   output and error captured.
 * @tparam Strategy The program.
 * @tparam Fills The fill model's maker.
 * @tparam Measures The measures' maker, or nothing.
 * @param args The arguments.
 * @param fills Gives the fill model the replay uses.
 * @param measures Gives the measures, or nothing.
 * @return What it gave.
 */
template <typename Strategy, typename Fills, typename... Measures>
Replayed replay_main(std::vector<std::string> args, Fills fills, Measures... measures) {
  std::vector<char*> argv{const_cast<char*>("driver")};
  for (auto& arg : args) {
    argv.push_back(arg.data());
  }
  std::ostringstream out;
  std::ostringstream err;
  auto* const saved_out = std::cout.rdbuf(out.rdbuf());
  auto* const saved_err = std::cerr.rdbuf(err.rdbuf());
  Replayed replayed;
  replayed.exit_ = replay::main<Strategy>(static_cast<int>(argv.size()), argv.data(), fills, measures...);
  std::cout.rdbuf(saved_out);
  std::cerr.rdbuf(saved_err);
  replayed.out_ = out.str();
  replayed.err_ = err.str();
  return replayed;
}

/**
 * @brief Runs `cmdatl::replay::main` with arguments, its standard output and error captured.
 * @tparam Strategy The program.
 * @param args The arguments.
 * @return What it gave.
 */
template <typename Strategy>
Replayed replay_main(std::vector<std::string> args) {
  return replay_main<Strategy>(std::move(args), [](atl::backtest::NextBarFillModel model) {
    return model;
  });
}

/**
 * @brief A field of a report, as written (a string keeps its quotes).
 * @param json The report.
 * @param name The field.
 * @return Its text, or empty when it is not there.
 */
std::string field(const std::string& json, const std::string& name) {
  const auto key = "\"" + name + "\": ";
  const auto at = json.find(key);
  if (at == std::string::npos) {
    return {};
  }
  const auto from = at + key.size();
  return json.substr(from, json.find_first_of(",\n", from) - from);
}

/**
 * @brief An OHLCV CSV with Unix times, one bar a day from 2020-01-01, each bar's four prices one value.
 * @param prices Each day's price.
 * @return The file's text.
 */
std::string flat_bars(const std::vector<int>& prices) {
  std::string text = "ts,open,high,low,close,volume\n";
  for (std::size_t day = 0; day < prices.size(); ++day) {
    const auto p = std::to_string(prices[day]);
    text += std::to_string(1577836800 + 86400 * static_cast<long long>(day)) + "," + p + "," + p + "," + p + "," + p +
      ",1000\n";
  }
  return text;
}

/** @brief A table of measures, as a driver's `program_measures()` gives it. */
using Measures = std::vector<std::pair<const char*, double (*)(const atl::backtest::MeasureInput&)>>;

/**
 * @brief Gives a table of measures, as `program_measures` does.
 * @param table The table.
 * @return The maker.
 */
auto measures_of(Measures table) {
  return [table]() {
    return table;
  };
}

/**
 * @brief A measure: the curve's points plus the total return.
 * @param in The replay.
 * @return The sum.
 */
double points(const atl::backtest::MeasureInput& in) {
  return static_cast<double>(in.levels_.size()) + in.report_.total_return_;
}

/** @brief A measure never defined. @return NaN. */
double not_a_number(const atl::backtest::MeasureInput&) {
  return std::nan("");
}

/** @brief A measure below every number. @return Minus infinity. */
double minus_infinity(const atl::backtest::MeasureInput&) {
  return -std::numeric_limits<double>::infinity();
}

/** @brief A measure of negative zero. @return -0. */
double minus_zero(const atl::backtest::MeasureInput&) {
  return -0.0;
}

/** @brief A measure of the periods per year. @param in The replay. @return Them. */
double periods(const atl::backtest::MeasureInput& in) {
  return in.periods_per_year_;
}

/** @brief A measure throwing a std::exception. @return Nothing. */
double broken(const atl::backtest::MeasureInput&) {
  throw std::out_of_range("index 3");
}

/** @brief A measure throwing std::bad_alloc. @return Nothing. */
double hungry(const atl::backtest::MeasureInput&) {
  throw std::bad_alloc();
}

/** @brief A measure throwing what is not a std::exception. @return Nothing. */
double odd(const atl::backtest::MeasureInput&) {
  throw 7;
}

/**
 * @brief The same fill model.
 * @param model The model.
 * @return It.
 */
atl::backtest::NextBarFillModel same_fills(atl::backtest::NextBarFillModel model) {
  return model;
}

/** @brief Clears the hand-written program's script before a test, and after it. */
struct FreshScript {
  FreshScript() {
    runtest::script() = runtest::Script{};
  }
  FreshScript(const FreshScript&) = delete;
  FreshScript& operator=(const FreshScript&) = delete;
  ~FreshScript() {
    runtest::script() = runtest::Script{};
  }
};

struct Named {
  static constexpr const char* atls_mode = "named";
  static std::vector<std::string> atls_instruments() {
    return {"long", "short"};
  }
};

struct Single {
  static constexpr const char* atls_mode = "single";
  static std::vector<std::string> atls_instruments() {
    return {};
  }
};

struct Universe {
  static constexpr const char* atls_mode = "universe";
  static std::vector<std::string> atls_instruments() {
    return {};
  }
};

// Two parameters with a generated strategy's `set`: the value is stored, then every bound is checked against the
// values so far (`exit` at most `entry`, both in [0, 100]); every call is recorded, refused or not.
struct Bounded {
  double entry_ = 50;
  double exit_ = 10;
  std::vector<std::pair<std::string, double>> calls_;
  std::vector<std::pair<atl::OrderType, std::string>> pricing_;
  bool refuse_pricing_ = false;

  void set(std::string_view name, double value) {
    calls_.emplace_back(std::string(name), value);
    if (name == "entry") {
      entry_ = value;
    } else if (name == "exit") {
      exit_ = value;
    } else {
      throw std::invalid_argument("the program has no parameter '" + std::string(name) + "'");
    }
    if (entry_ < 0 || entry_ > 100 || exit_ < 0 || exit_ > entry_) {
      throw std::invalid_argument("a bound is broken");
    }
  }

  void set_order_pricing(atl::OrderType type, const atl::Decimal64& offset) {
    if (refuse_pricing_) {
      throw std::invalid_argument("the pricing is refused");
    }
    pricing_.emplace_back(type, offset.str());
  }
};

} // namespace

TEST_CASE("replay settings: a named program takes each declared instrument in declaration order") {
  CHECK(
    replay::symbols_of<Named>(settings({"instrument.short=B", "instrument.long=A", "instrument.extra=C"})) ==
    std::vector<std::string>{"A", "B"}
  );
  CHECK(
    replay::symbols_of<Named>(settings({"instrument.long=A", "instrument.short=B", "instrument.long=Z"})) ==
    std::vector<std::string>{"Z", "B"}
  );
  try {
    replay::symbols_of<Named>(settings({"instrument.long=A"}));
    FAIL("a missing instrument was accepted");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()) == "the run gives no symbol for instrument 'short' (instruments.short = \"...\")");
  }
}

TEST_CASE("replay settings: a single program takes at most one instrument and none means the data's") {
  CHECK(replay::symbols_of<Single>(settings({})).empty());
  CHECK(replay::symbols_of<Single>(settings({"instrument.x=A"})) == std::vector<std::string>{"A"});
  CHECK(replay::symbols_of<Single>(settings({"instrument.x=A", "instrument.x=B"})) == std::vector<std::string>{"B"});
  try {
    replay::symbols_of<Single>(settings({"instrument.x=A", "instrument.y=B"}));
    FAIL("two instruments were accepted");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()) == "a single-instrument program takes one entry in [instruments]");
  }
}

TEST_CASE("replay settings: a universe takes every instrument in order of first appearance") {
  CHECK(
    replay::symbols_of<Universe>(settings({"instrument.b=B", "instrument.a=A", "instrument.b=C"})) ==
    std::vector<std::string>{"C", "A"}
  );
  CHECK(replay::symbols_of<Universe>(settings({"other=1"})).empty());
}

TEST_CASE("replay settings: parameters are set twice in argument order and the second pass checks the final values") {
  // Raising both: exit=80 alone breaks `exit <= entry` (entry is 50) until entry=90 is set.
  Bounded strategy;
  replay::set_params(strategy, settings({"param.exit=80", "param.entry=90"}));
  CHECK(strategy.entry_ == 90);
  CHECK(strategy.exit_ == 80);
  const std::vector<std::pair<std::string, double>> expected{{"exit", 80}, {"entry", 90}, {"exit", 80}, {"entry", 90}};
  CHECK(strategy.calls_ == expected);
}

TEST_CASE("replay settings: a bound still broken after both passes or an unknown name is refused by the second pass") {
  Bounded broken;
  CHECK_THROWS_AS(replay::set_params(broken, settings({"param.entry=200"})), std::invalid_argument);
  CHECK(broken.calls_.size() == 2);
  Bounded unknown;
  try {
    replay::set_params(unknown, settings({"param.nope=1"}));
    FAIL("an unknown parameter was accepted");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()) == "the program has no parameter 'nope'");
  }
  CHECK(unknown.calls_.size() == 2);
}

TEST_CASE("replay settings: a value that does not parse is refused before any parameter is set") {
  Bounded junk;
  try {
    replay::set_params(junk, settings({"param.entry=60", "param.exit=1x"}));
    FAIL("a value with trailing text was accepted");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()) == "param.exit: '1x' is not a number");
  }
  CHECK(junk.calls_.empty());
  // std::stod's own exceptions, as before: not a number at all, and too large for a double.
  Bounded empty;
  CHECK_THROWS_AS(replay::set_params(empty, settings({"param.entry=60", "param.exit="})), std::invalid_argument);
  CHECK(empty.calls_.empty());
  Bounded huge;
  CHECK_THROWS_AS(replay::set_params(huge, settings({"param.entry=1e999"})), std::out_of_range);
  CHECK(huge.calls_.empty());
}

TEST_CASE("replay settings: the pricing defaults to market at zero and is set as given") {
  Bounded plain;
  replay::set_pricing(plain, settings({}));
  REQUIRE(plain.pricing_.size() == 1);
  CHECK(plain.pricing_[0].first == atl::OrderType::MARKET);
  CHECK(plain.pricing_[0].second == atl::Decimal64::parse("0").str());
  Bounded limit;
  replay::set_pricing(limit, settings({"orders.type=limit", "orders.offset=0.01"}));
  REQUIRE(limit.pricing_.size() == 1);
  CHECK(limit.pricing_[0].first == atl::OrderType::LIMIT);
  CHECK(limit.pricing_[0].second == atl::Decimal64::parse("0.01").str());
}

TEST_CASE("replay settings: a pricing that does not parse or that the strategy refuses is an error") {
  Bounded type;
  try {
    replay::set_pricing(type, settings({"orders.type=stop"}));
    FAIL("an unknown order type was accepted");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()) == "orders.type is market or limit, not 'stop'");
  }
  Bounded offset;
  try {
    replay::set_pricing(offset, settings({"orders.type=limit", "orders.offset=abc"}));
    FAIL("a bad offset was accepted");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()).rfind("orders.offset: 'abc' is not a decimal", 0) == 0);
  }
  Bounded refused;
  refused.refuse_pricing_ = true;
  try {
    replay::set_pricing(refused, settings({}));
    FAIL("a refused pricing was accepted");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()) == "the pricing is refused");
  }
}

TEST_CASE("replay decimals: plain decimals read exactly and an offset of 19 digits read whole") {
  // The run spec writes a number given with an exponent out as a plain decimal; the replay reads only that.
  CHECK(replay::decimal_of("100000", "x") == atl::Decimal64::parse("100000"));
  CHECK(replay::decimal_of("0.00015", "x").str() == "0.00015");
  CHECK_THROWS_AS(replay::decimal_of("1e5", "replay.cash"), std::invalid_argument);
  // Eighteen fractional digits, nineteen with the leading zero: read exactly, never through a binary number.
  CHECK(replay::decimal_of("0.299999999999999999", "orders.offset").str() == "0.299999999999999999");
  try {
    replay::decimal_of("abc", "f.csv:3");
    FAIL("a word was read as a decimal");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()).rfind("f.csv:3: 'abc' is not a decimal (", 0) == 0);
  }
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({1}));
  const auto s = settings(
    {"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "replay.cash=100000", "replay.commission=0.00015"}
  );
  const auto data = replay::load(s, {});
  CHECK(replay::replay_config(s, data).cash_ == atl::Decimal64::parse("100000"));
}

TEST_CASE("replay CSV: times are read as written or refused and never read differently") {
  Scratch dir;
  const std::string long_header = "ts,open,high,low,close,volume\n";
  const auto load = [&dir](const std::string& csv, std::vector<std::string> args) {
    args.push_back("bars.source=csv");
    args.push_back("bars.file=" + dir.write("bars.csv", csv));
    return replay::load(settings(args), {});
  };
  const std::vector<std::string> iso{"bars.symbol=AAA", "bars.time_format=iso"};
  {
    const auto data =
      load(long_header + "2020-01-01T09:00:00+09:00,1,1,1,1,1\n2020-01-02T09:00+09:00,1,1,1,1,1\n", iso);
    REQUIRE(data.series_.size() == 1);
    REQUIRE(data.series_[0].bars_.size() == 2);
    CHECK(replay::iso(data.series_[0].bars_[0].timestamp_) == "2020-01-01T00:00:00Z");
    CHECK(replay::iso(data.series_[0].bars_[1].timestamp_) == "2020-01-02T00:00:00Z");
  }
  // A year past what a nanosecond clock holds: read on this platform, or refused, never wrapped.
  try {
    const auto data = load(long_header + "2500-01-01,1,1,1,1,1\n", iso);
    CHECK(replay::iso(data.series_.at(0).bars_.at(0).timestamp_) == "2500-01-01T00:00:00Z");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()).find("this platform's clock") != std::string::npos);
  }
  const std::vector<std::string> symbol{"bars.symbol=AAA"};
  const std::vector<std::string> wide{"bars.layout=wide"};
  const std::vector<std::tuple<std::string, std::vector<std::string>, std::string, std::string>> refused{
    {"no-day", iso, long_header + "2020-02-30,1,1,1,1,1\n", "bars.csv:2: not a date"},
    {"year", iso, long_header + "999999-01-01,1,1,1,1,1\n", "bars.csv:2: not a date"},
    {"junk", iso, long_header + "2020-01-01junk,1,1,1,1,1\n", "bars.csv:2: not an ISO time"},
    {"hour", iso, long_header + "2020-01-01T24:00,1,1,1,1,1\n", "bars.csv:2: not an ISO time"},
    {"far", symbol, long_header + "9223372036854775807,1,1,1,1,1\n", "outside the years 1 to 9999"},
    {"short", wide, "ts,AAA,stamp\n1577836800,100\n", "bars.csv:2: expected 3 cells, found 2"},
    {"stamps", symbol, "ts,stamp,open,high,low,close,volume\n1577836800,close,1,1,1,1,1\n1577923200,open,1,1,1,1,1\n",
      "bars.csv:3: the stamp of AAA changes; a symbol's bars share one stamp"},
    {"spelling", symbol, "ts,stamp,open,high,low,close,volume\n1577836800,clsoe,1,1,1,1,1\n",
      "bars.csv:2: a stamp is 'open' or 'close', not 'clsoe'"},
    {"order", symbol, long_header + "1577923200,1,1,1,1,1\n1577836800,1,1,1,1,1\n",
      "bars.csv:3: times must increase within a symbol"},
    {"price", symbol, long_header + "1577836800,1,1,0,1,1\n", "bars.csv:2: prices must be positive, got 0"},
  };
  for (const auto& [name, args, csv, says] : refused) {
    INFO(name);
    try {
      load(csv, args);
      FAIL("refused data was read");
    } catch (const std::invalid_argument& e) {
      CHECK(std::string(e.what()).find(says) != std::string::npos);
    }
  }
}

TEST_CASE("replay settings: an old data.* bar key is refused with its new name and a data value's key is not") {
  CHECK_THROWS_WITH(
    settings({"bars.file=a.csv", "data.timezone=+09:00"}),
    "`data.timezone` moved to `bars.timezone`: [data] is now [bars]"
  );
  CHECK_THROWS_WITH(
    settings({"data.columns.open=Open"}), "`data.columns.open` moved to `bars.columns.open`: [data] is now [bars]"
  );
  CHECK(
    settings({"data.file.file=a.csv", "data.vix.time=Date"}).get("data.file.file") ==
    std::optional<std::string>("a.csv")
  );
}

TEST_CASE("replay data: long and wide files in time order per instrument or for every one") {
  Scratch dir;
  const auto at = [](const replay::DataRow& r) {
    return replay::iso(r.known_at_);
  };
  SECTION("a long file, market-wide; an empty cell or NaN is undefined") {
    const auto file = dir.write("vix.csv", "Date,vix\n20200103,14\n20200102,\n20200106,NaN\n");
    const auto rows = replay::load_data(
      settings({"data.vix.file=" + file, "data.vix.time=Date", "data.vix.time_format=yyyymmdd"}), {"vix"}, {"A"}
    );
    REQUIRE(rows.size() == 3);
    CHECK(at(rows[0]) == "2020-01-02T00:00:00Z");
    CHECK(std::isnan(rows[0].value_));
    CHECK(rows[1].value_ == 14);
    CHECK(!rows[1].symbol_);
    CHECK(std::isnan(rows[2].value_));
  }
  SECTION("a wide file: one value per traded symbol, others skipped; a traded symbol missing is refused") {
    const auto file = dir.write("flags.csv", "Date,A,B,C\n20200102,0,1,1\n");
    const auto rows = replay::load_data(
      settings({"data.f.file=" + file, "data.f.layout=wide", "data.f.time=Date", "data.f.time_format=yyyymmdd"}), {"f"},
      {"A", "B"}
    );
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].symbol_ == std::optional<std::string>("A"));
    CHECK(rows[1].symbol_ == std::optional<std::string>("B"));
    CHECK(rows[1].value_ == 1);
    CHECK_THROWS_WITH(
      replay::load_data(
        settings({"data.f.file=" + file, "data.f.layout=wide", "data.f.time=Date", "data.f.time_format=yyyymmdd"}),
        {"f"}, {"A", "D"}
      ),
      Catch::Matchers::ContainsSubstring("has no value for D")
    );
  }
  SECTION("a symbol column; a blank symbol or a cell that is not a number is refused") {
    const auto file = dir.write("s.csv", "ts,symbol,score\n10,A,1\n20,B,2\n30,Z,3\n");
    const auto rows = replay::load_data(
      settings({"data.score.file=" + file, "data.score.symbol_column=symbol"}), {"score"}, {"A", "B"}
    );
    REQUIRE(rows.size() == 2);
    CHECK(rows[1].symbol_ == std::optional<std::string>("B"));
    const auto blank = dir.write("b.csv", "ts,symbol,score\n10,,1\n");
    CHECK_THROWS_WITH(
      replay::load_data(settings({"data.score.file=" + blank, "data.score.symbol_column=symbol"}), {"score"}, {"A"}),
      Catch::Matchers::ContainsSubstring("no symbol")
    );
    const auto text = dir.write("t.csv", "ts,score\n10,high\n");
    CHECK_THROWS_WITH(
      replay::load_data(settings({"data.score.file=" + text}), {"score"}, {"A"}),
      Catch::Matchers::ContainsSubstring("'high' is not a number")
    );
  }
  SECTION("values through replay.to's day are kept, later ones dropped; earlier ones are kept") {
    const auto file = dir.write("r.csv", "Date,r\n20191231,1\n20200102,2\n20200103,3\n");
    const auto rows = replay::load_data(
      settings(
        {"data.r.file=" + file, "data.r.time=Date", "data.r.time_format=yyyymmdd", "replay.from=20200102",
          "replay.to=20200102"}
      ),
      {"r"}, {"A"}
    );
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].value_ == 1);
    CHECK(rows[1].value_ == 2);
  }
}

TEST_CASE("replay wide tables: dates must increase and the fill reads them") {
  Scratch dir;
  const auto s =
    settings({"bars.source=wide", "bars.file=" + dir.write("close.csv", "date,A\n20200102,1\n20200101,2\n")});
  try {
    replay::load(s, {});
    FAIL("decreasing dates were read");
  } catch (const std::invalid_argument& e) {
    CHECK(std::string(e.what()) == dir.at("close.csv") + ":3: dates must increase");
  }
  const auto ok =
    settings({"bars.file=" + dir.write("ok.csv", "date,A,B\n20200101,1,\n20200102,2,NaN\n20200103,4,5\n")});
  const auto data = replay::load(ok, {});
  CHECK(data.symbols_ == std::vector<std::string>{"A", "B"});
  // A row is a bar with open = high = low = close; a missing cell is no bar.
  const auto feed = replay::events(data, "us", false);
  REQUIRE(feed.size() == 4);
  CHECK(feed[1].bar_.open_->str() == "2");
  CHECK(feed[1].bar_.close_.str() == "2");
  // An open point needs the opens, highs and lows.
  CHECK_THROWS_AS(replay::events(data, "us", true), std::invalid_argument);
  auto full = data;
  full.open_ = full.close_;
  full.high_ = full.close_;
  full.low_ = full.close_;
  // Each day as a point at the open (09:30 at UTC-5, 14:30 UTC) and the day's bar at the close (21:00 UTC): every
  // instrument's point before any day's bar.
  const auto split = replay::events(full, "us", true);
  REQUIRE(split.size() == 8);
  CHECK(split[0].bar_.timestamp_ == replay::day_of(20200101) + std::chrono::hours(14) + std::chrono::minutes(30));
  CHECK(split[0].interval_ == algotradelib::BarInterval{1, algotradelib::BarUnit::DAY});
  CHECK(split[0].stamp_ == algotradelib::BarStamp::CLOSE);
  CHECK(split[1].bar_.timestamp_ == replay::day_of(20200101) + std::chrono::hours(21));
  CHECK(split[4].bar_.timestamp_ == replay::day_of(20200103) + std::chrono::hours(14) + std::chrono::minutes(30));
  CHECK(split[5].bar_.timestamp_ == split[4].bar_.timestamp_);
  CHECK(split[6].bar_.timestamp_ == replay::day_of(20200103) + std::chrono::hours(21));
}

TEST_CASE("replay main: shorts go through only with replay.shorts true") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 100, 100, 100, 100}));
  runtest::script().decisions_[1] = runtest::Decision{-1, "1", true};
  const std::vector<std::string> base{"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA"};
  auto shorts = base;
  shorts.push_back("replay.shorts=true");
  shorts.push_back("output.fills=" + dir.at("fills.csv"));
  const auto sold = replay_main<runtest::Program>(shorts);
  INFO(sold.err_);
  REQUIRE(sold.exit_ == 0);
  CHECK(field(sold.out_, "executions") == "1");
  CHECK(field(sold.out_, "refused") == "0");
  CHECK(
    slurp(dir.at("fills.csv")) ==
    "at,symbol,side,quantity,price,commission,tax\n2020-01-02T00:00:00Z,AAA,sell,1,100,0,0\n"
  );
  auto long_only = base;
  long_only.push_back("replay.shorts=false");
  const auto refused = replay_main<runtest::Program>(long_only);
  REQUIRE(refused.exit_ == 0);
  CHECK(field(refused.out_, "executions") == "0");
  CHECK(field(refused.out_, "refused") != "0");
  CHECK(refused.out_.find("\"guard:") != std::string::npos);
}

TEST_CASE("replay main: replay.price_rule puts a us replay on the US equity grid, and us is free decimals without it") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 100, 100, 100, 100}));
  const std::vector<std::string> base{"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA"};
  const auto rule_of = [](std::vector<std::string> args) {
    const auto s = settings(args);
    return replay::replay_config(s, replay::load(s, {})).instruments_.front().price_rule_;
  };
  const auto at = [](const atl::PriceRule& rule, const char* price) {
    return rule.on_tick(atl::Decimal64::parse(price)).value_or(false);
  };
  CHECK(at(rule_of(base), "10.005"));
  auto grid = base;
  grid.push_back("replay.price_rule=us-equity");
  CHECK(!at(rule_of(grid), "10.005"));
  CHECK(at(rule_of(grid), "10.01"));
  CHECK(at(rule_of(grid), "0.5001"));
  auto kr = grid;
  kr.push_back("replay.market=kr");
  CHECK_THROWS_AS(rule_of(kr), std::invalid_argument);
  // Two ticks of slippage on a market buy at 100: none without a grid, two cents on it.
  runtest::script().decisions_[1] = runtest::Decision{1, "1", true};
  const auto fills = [&](std::vector<std::string> args) {
    args.insert(args.end(), {"replay.slippage_ticks=2", "output.fills=" + dir.at("fills.csv")});
    const auto ran = replay_main<runtest::Program>(args);
    INFO(ran.err_);
    REQUIRE(ran.exit_ == 0);
    return slurp(dir.at("fills.csv"));
  };
  CHECK(fills(base).find(",AAA,buy,1,100,") != std::string::npos);
  CHECK(fills(grid).find(",AAA,buy,1,100.02,") != std::string::npos);
}

TEST_CASE("replay main: the periods a year are counted from the replay's own curve and a given count wins") {
  const FreshScript fresh;
  Scratch dir;
  // Bars a fixed number of seconds apart whose returns vary, so a Sharpe ratio is defined.
  const auto spaced = [&dir](long long seconds, int count) {
    std::string text = "ts,open,high,low,close,volume\n";
    for (int k = 0; k < count; ++k) {
      const auto close = 100 + 2 * k + (k % 2 == 0 ? 0 : 4);
      text += std::to_string(1577836800 + seconds * k) + "," + std::to_string(close - 1) + "," +
        std::to_string(close + 2) + "," + std::to_string(close - 3) + "," + std::to_string(close) + ",1000\n";
    }
    return dir.write("bars-" + std::to_string(seconds) + "-" + std::to_string(count) + ".csv", text);
  };
  // A buy limit far above the next bar's high: it fills there, its price moved inside the bar.
  runtest::script().decisions_[1] = runtest::Decision{1, "1.5", false};
  const auto on = [](const std::string& file, const std::string& interval) {
    return std::vector<std::string>{
      "bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA", "bars.interval=" + interval
    };
  };
  const auto measured = [](const std::vector<std::string>& args) {
    return replay_main<runtest::Program>(args, same_fills, measures_of({{"periods", periods}}));
  };
  // A figure the report prints as a finite number.
  const auto number_of = [](const std::string& text) {
    std::size_t used = 0;
    const double value = text.empty() || text == "null" ? std::nan("") : std::stod(text, &used);
    REQUIRE((std::isfinite(value) && used == text.size()));
    return value;
  };
  // Eight bars a day apart: seven periods over seven days, 365.25 a year, reported and given to the measures.
  const auto daily = measured(on(spaced(86400, 8), "1d"));
  INFO(daily.err_);
  REQUIRE(daily.exit_ == 0);
  CHECK(field(daily.out_, "periods_per_year") == "365.25");
  CHECK(daily.out_.find("\"measures\": {\"periods\": 365.25}") != std::string::npos);
  // Weekly bars: 365.25 / 7 a year, the annualized ratio the per-period one times its square root.
  const auto weeks = spaced(7LL * 86400, 8);
  const auto weekly = replay_main<runtest::Program>(on(weeks, "1w"));
  INFO(weekly.out_);
  REQUIRE(weekly.exit_ == 0);
  const auto per_period = number_of(field(weekly.out_, "sharpe_per_period"));
  CHECK(field(weekly.out_, "periods_per_year") == replay::number(365.25 / 7));
  const auto counted = number_of(field(weekly.out_, "sharpe_annualized"));
  CHECK(std::abs(counted - per_period * std::sqrt(365.25 / 7)) <= 1e-8 * std::abs(counted));
  CHECK(field(weekly.out_, "executions") == "1");
  CHECK(
    weekly.out_.find(
      "\"shorts_borrow_nothing\": true, \"bar_tape_unverified\": true, \"sellable_is_whole_holding\": true, "
      "\"buying_power_is_ledger_cash\": true, \"unchecked_fill_causality\": "
    ) != std::string::npos
  );
  CHECK(field(weekly.out_, "unchecked_fill_causality") != "0");
  CHECK(weekly.out_.find("\"limit_fills_bounded\": 1}") != std::string::npos);
  // A given count wins.
  auto given = on(weeks, "1w");
  given.push_back("replay.periods_per_year=52");
  const auto fixed = replay_main<runtest::Program>(given);
  REQUIRE(fixed.exit_ == 0);
  CHECK(field(fixed.out_, "periods_per_year") == "52");
  const auto annualized = number_of(field(fixed.out_, "sharpe_annualized"));
  CHECK(std::abs(annualized - per_period * std::sqrt(52.0)) <= 1e-8 * std::abs(annualized));
  CHECK(measured(given).out_.find("\"measures\": {\"periods\": 52}") != std::string::npos);
  // One bar is one point: no count, no annualized ratio.
  const auto one = measured(on(spaced(86400, 1), "1d"));
  REQUIRE(one.exit_ == 0);
  CHECK(field(one.out_, "periods_per_year") == "null");
  CHECK(field(one.out_, "sharpe_annualized") == "null");
  CHECK(one.out_.find("\"measures\": {\"periods\": null}") != std::string::npos);
  // A replay with no bar has no count: wide closes all before replay.from, and wide closes with no usable close for
  // the symbol traded; a given count still wins.
  const auto closes = dir.write("closes.csv", "date,AAA\n20200101,100\n20200102,101\n");
  const auto none = measured({"bars.source=wide", "bars.file=" + closes, "instrument.x=AAA", "replay.from=20210101"});
  INFO(none.err_);
  REQUIRE(none.exit_ == 0);
  CHECK(none.out_.find("\"measures\": {\"periods\": null}") != std::string::npos);
  const auto holes = dir.write("holes.csv", "date,AAA,BBB\n20200101,NaN,100\n20200102,,101\n");
  std::vector<std::string> unusable{"bars.source=wide", "bars.file=" + holes, "instrument.x=AAA"};
  const auto empty = measured(unusable);
  INFO(empty.err_);
  REQUIRE(empty.exit_ == 0);
  CHECK(field(empty.out_, "bars") == "0");
  CHECK(empty.out_.find("\"measures\": {\"periods\": null}") != std::string::npos);
  unusable.push_back("replay.periods_per_year=52");
  CHECK(measured(unusable).out_.find("\"measures\": {\"periods\": 52}") != std::string::npos);
  // The count of a curve: two points a day (open points) give their intervals over their exact span, about twice one
  // a day, and an hour apart 8,766 a year (a span floored to whole days would fail both); no point, one point, or two at
  // one instant give none.
  const auto curve = [](const std::vector<long long>& seconds) {
    atl::backtest::ReplayResult result;
    for (const auto s : seconds) {
      atl::backtest::EquityPoint point;
      point.at_ = std::chrono::system_clock::time_point(std::chrono::seconds(1577836800 + s));
      result.equity_.push_back(point);
    }
    return replay::counted_periods_per_year(result);
  };
  std::vector<long long> days;
  std::vector<long long> halves;
  for (long long d = 0; d < 8; ++d) {
    days.push_back(86400 * d + 75600);
    halves.push_back(86400 * d + 52200);
    halves.push_back(86400 * d + 75600);
  }
  const auto daily_count = curve(days);
  REQUIRE(daily_count);
  CHECK(std::abs(*daily_count - 365.25) < 1e-9);
  const auto twice = curve(halves);
  REQUIRE(twice);
  const double exact = 15 * 31557600.0 / (7 * 86400 + 23400);
  CHECK(std::abs(*twice - exact) < 1e-9 * exact);
  CHECK((*twice > 1.9 * 365.25 && *twice < 2.2 * 365.25));
  const auto hourly = curve({0, 3600});
  REQUIRE(hourly);
  CHECK(std::abs(*hourly - 8766) < 1e-9);
  CHECK(!curve({}));
  CHECK(!curve({0}));
  CHECK(!curve({0, 0}));
}

TEST_CASE("replay main: a market-price rule prices market orders and the report names it") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 110, 120}));
  runtest::script().decisions_[2] = runtest::Decision{1, "1", true};
  const std::vector<std::string> args{
    "bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA", "output.fills=" + dir.at("f.csv")
  };
  const auto plain = replay_main<runtest::Program>(args);
  REQUIRE(plain.exit_ == 0);
  CHECK(slurp(dir.at("f.csv")).find("AAA,buy,1,120,") != std::string::npos);
  CHECK(plain.out_.find("market_price_rule") == std::string::npos);
  const auto ruled = replay_main<runtest::Program>(args, [](atl::backtest::NextBarFillModel model) {
    return model.with_market_price("decision_close", [](const atl::backtest::MarketPriceInput& in) {
      return in.decision_price_ ? in.decision_price_ : in.next_.bar_.open_;
    });
  });
  INFO(ruled.err_);
  REQUIRE(ruled.exit_ == 0);
  // Decided on the second bar, filled against the third at the second's close.
  CHECK(slurp(dir.at("f.csv")).find("AAA,buy,1,110,") != std::string::npos);
  CHECK(
    ruled.out_.find(", \"market_price_rule\": \"decision_close\", \"market_fills_by_rule\": 1}") != std::string::npos
  );
}

TEST_CASE("replay main: replay.fill names the library's decision-close rule, and nothing else") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 110, 120}));
  runtest::script().decisions_[2] = runtest::Decision{1, "1", true};
  std::vector<std::string> args{
    "bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA", "output.fills=" + dir.at("f.csv"),
    "replay.fill=decision-close"
  };
  const auto ruled = replay_main<runtest::Program>(args);
  INFO(ruled.err_);
  REQUIRE(ruled.exit_ == 0);
  // Decided on the second bar, filled against the third at the second's close.
  CHECK(slurp(dir.at("f.csv")).find("AAA,buy,1,110,") != std::string::npos);
  CHECK(
    ruled.out_.find(", \"market_price_rule\": \"decision-close\", \"market_fills_by_rule\": 1}") != std::string::npos
  );
  args.back() = "replay.fill=close";
  const auto unknown = replay_main<runtest::Program>(args);
  CHECK(unknown.exit_ == 1);
  CHECK(unknown.err_ == "error: replay.fill: 'close' is not next-open, decision-close or next-close\n");
}

/**
 * @brief An OHLCV CSV like `flat_bars`, each day's open 100 + 10 d and its close 105 + 10 d.
 * @param days How many days.
 * @return The file's text.
 */
std::string rising_bars(int days) {
  std::string text = "ts,open,high,low,close,volume\n";
  for (int day = 0; day < days; ++day) {
    const auto open = std::to_string(100 + 10 * day);
    const auto close = std::to_string(105 + 10 * day);
    text += std::to_string(1577836800 + 86400 * static_cast<long long>(day)) + "," + open + "," + close + "," + open +
      "," + close + ",1000\n";
  }
  return text;
}

TEST_CASE(
  "replay main: output.fills and output.equity naming one file are refused and a failed equity keeps the fills"
) {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 101, 102}));
  const auto kept = dir.write("kept.csv", "kept\n");
  const std::vector<std::string> base{"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA"};
  auto same = base;
  same.push_back("output.fills=" + kept);
  same.push_back("output.equity=" + dir.at("no/../kept.csv"));
  const auto refused = replay_main<runtest::Program>(same);
  CHECK(refused.exit_ == 1);
  CHECK(refused.err_ == "error: output.fills and output.equity name the same file: " + kept + "\n");
  CHECK(slurp(kept) == "kept\n");
  // Written one after the other: an equity file that cannot be written fails the replay after the fills are written.
  auto partial = base;
  partial.push_back("output.fills=" + dir.at("fills.csv"));
  partial.push_back("output.equity=" + dir.at("no/such/equity.csv"));
  const auto failed = replay_main<runtest::Program>(partial);
  CHECK(failed.exit_ == 1);
  CHECK(failed.err_ == "error: cannot write " + dir.at("no/such/equity.csv") + "\n");
  CHECK(slurp(dir.at("fills.csv")) == "at,symbol,side,quantity,price,commission,tax\n");
}

/** @brief The report's warning when the two outputs turned out to be one file. */
const std::string ONE_FILE =
  "\"output.fills and output.equity are one file (a case variant or a link): the equity curve "
  "replaced the fills\"";

TEST_CASE("replay main: the measures' values end the report, null when not finite, and nothing else changes") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", rising_bars(4));
  runtest::script().decisions_[2] = runtest::Decision{5, "1", true};
  const std::vector<std::string> args{
    "bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA", "replay.cash=1000"
  };
  const auto plain = replay_main<runtest::Program>(args);
  REQUIRE(plain.exit_ == 0);
  const Measures table{{"points", points}, {"nan", not_a_number}, {"inf", minus_infinity}, {"zero", minus_zero}};
  const auto with = replay_main<runtest::Program>(args, same_fills, measures_of(table));
  INFO(with.err_);
  REQUIRE(with.exit_ == 0);
  // The report is the one without measures, field for field: one summary, the input's.
  REQUIRE(plain.out_.size() > 3);
  REQUIRE(plain.out_.substr(plain.out_.size() - 3) == "\n}\n");
  CHECK(
    with.out_ ==
    plain.out_.substr(0, plain.out_.size() - 3) + ",\n  \"measures\": {\"points\": " + replay::number(4 + 0.075) +
      ", \"nan\": null, \"inf\": null, \"zero\": -0}\n}\n"
  );
  CHECK(field(plain.out_, "total_return") == "0.075");
  // Before the warning, when the report has one.
  std::filesystem::create_symlink("target.csv", dir.at("alias.csv"));
  auto both = args;
  both.push_back("output.fills=" + dir.at("target.csv"));
  both.push_back("output.equity=" + dir.at("alias.csv"));
  const auto warned = replay_main<runtest::Program>(both, same_fills, measures_of({table[1]}));
  REQUIRE(warned.exit_ == 0);
  const auto at = warned.out_.find(",\n  \"measures\": {\"nan\": null},\n  \"warning\": " + ONE_FILE + "\n}\n");
  CHECK(at != std::string::npos);
}

TEST_CASE("replay main: a measure's throw fails the replay before any file, with its name only for a std::exception") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", rising_bars(4));
  const std::vector<std::string> args{
    "bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA", "output.fills=" + dir.at("f.csv"),
    "output.equity=" + dir.at("e.csv")
  };
  const std::vector<std::pair<Measures, std::string>> cases{
    {{{"fine", periods}, {"broken", broken}}, "error: the measure broken threw: index 3\n"},
    {{{"hungry", hungry}}, "error: " + std::string(std::bad_alloc().what()) + "\n"},
    {{{"odd", odd}}, "error: the replay threw something that is not a std::exception\n"},
  };
  for (const auto& [table, message] : cases) {
    const auto ran = replay_main<runtest::Program>(args, same_fills, measures_of(table));
    CHECK(ran.exit_ == 1);
    CHECK(ran.err_ == message);
    CHECK(ran.out_.empty());
    CHECK_FALSE(std::filesystem::exists(dir.at("f.csv")));
    CHECK_FALSE(std::filesystem::exists(dir.at("e.csv")));
  }
}

TEST_CASE("replay main: two names of one file on a case-insensitive volume are written and the report warns") {
  const FreshScript fresh;
  Scratch dir;
  dir.write("Probe", "");
  if (!std::filesystem::exists(dir.at("probe"))) {
    SKIP("the scratch volume is case-sensitive");
  }
  const auto file = dir.write("bars.csv", flat_bars({100, 101, 102}));
  const auto ran = replay_main<runtest::Program>(
    {"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA",
      "output.fills=" + dir.at("Result.csv"), "output.equity=" + dir.at("result.csv")}
  );
  INFO(ran.err_);
  REQUIRE(ran.exit_ == 0);
  CHECK(field(ran.out_, "warning") == ONE_FILE);
}

/** @brief The session program, having met both session edges, as one whose on_open and on_close ran. */
struct EdgeProgram : runtest::SessionProgram {
  using SessionProgram::SessionProgram;
  std::size_t session_opens() const {
    return 1;
  }
  std::size_t session_closes() const {
    return 1;
  }
};

TEST_CASE("replay main: next-close on open points fills a close's order at the next open and an open's at its close") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", rising_bars(3));
  // Bars in order: the first day's open point and day, then the second's: decided at the first day's close (bar 2),
  // then at the second day's open point (bar 3).
  runtest::script().decisions_[2] = runtest::Decision{1, "1", true};
  runtest::script().decisions_[3] = runtest::Decision{2, "1", true};
  const std::vector<std::string> base{
    "bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA", "output.fills=" + dir.at("f.csv"),
    "bars.open_point=true"
  };
  auto args = base;
  args.push_back("replay.fill=next-close");
  const auto ruled = replay_main<EdgeProgram>(args);
  INFO(ruled.err_);
  REQUIRE(ruled.exit_ == 0);
  // The open point's close is its open; the day's close is the session's (21:00 UTC under the default US window).
  CHECK(
    slurp(dir.at("f.csv")) ==
    "at,symbol,side,quantity,price,commission,tax\n2020-01-02T14:30:00Z,AAA,buy,1,110,0,0\n"
    "2020-01-02T21:00:00Z,AAA,buy,1,115,0,0\n"
  );
  CHECK(ruled.out_.find(", \"market_price_rule\": \"next-close\", \"market_fills_by_rule\": 2,") != std::string::npos);
  // At the next open, the open's order fills at the day's open.
  const auto plain = replay_main<EdgeProgram>(base);
  INFO(plain.err_);
  REQUIRE(plain.exit_ == 0);
  CHECK(
    slurp(dir.at("f.csv")) ==
    "at,symbol,side,quantity,price,commission,tax\n2020-01-02T14:30:00Z,AAA,buy,1,110,0,0\n"
    "2020-01-02T21:00:00Z,AAA,buy,1,110,0,0\n"
  );
}

TEST_CASE("replay main: a limit never reached expires with its session and the last is still queued") {
  const FreshScript fresh;
  Scratch dir;
  // Prices that gap up every day: each day's buy limit at its close is never reached.
  const auto file = dir.write("gaps.csv", flat_bars({100, 200, 300, 400}));
  for (std::size_t bar = 1; bar <= 4; ++bar) {
    runtest::script().decisions_[bar] = runtest::Decision{1, "1", false};
  }
  const auto gaps = replay_main<runtest::Program>(
    {"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA", "orders.type=limit"}
  );
  INFO(gaps.err_);
  REQUIRE(gaps.exit_ == 0);
  CHECK(field(gaps.out_, "executions") == "0");
  CHECK(
    gaps.out_.find(
      "  \"caveats\": {\"gaps\": 0, \"unfilled\": 1, \"expired\": 3, \"unvalued_bars\": 0, \"multiple_instruments\": false"
    ) != std::string::npos
  );
  REQUIRE(runtest::script().pricing_.size() == 1);
  CHECK(runtest::script().pricing_[0].first == atl::OrderType::LIMIT);
}

TEST_CASE("replay main: parameter bounds are checked against the final values and a broken one stops the replay") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 101, 102}));
  const std::vector<std::string> base{"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA"};
  auto raised = base;
  raised.push_back("param.exit=80");
  raised.push_back("param.entry=90");
  const auto ok = replay_main<runtest::Program>(raised);
  INFO(ok.err_);
  CHECK(ok.exit_ == 0);
  CHECK(ok.err_.empty());
  for (
    const auto& [param, says] : std::vector<std::pair<std::string, std::string>>{
      {"param.entry=200", "error: entry is outside [0, 100]\n"},
      {"param.exit=60", "error: exit is outside [0, entry]\n"},
      {"param.nope=1", "error: the program has no parameter 'nope'\n"},
      {"param.entry=1x", "error: param.entry: '1x' is not a number\n"},
    }
  ) {
    auto args = base;
    args.push_back(param);
    const auto refused = replay_main<runtest::Program>(args);
    CHECK(refused.exit_ == 1);
    CHECK(refused.out_.empty());
    CHECK(refused.err_ == says);
  }
}

/** @brief The script's program reading one `data {}` value, which it ignores. */
struct DataProgram : runtest::Program {
  using Program::Program;
  static constexpr bool atls_reads_data = true;
  static std::vector<std::string> atls_data() {
    return {"signal"};
  }
  struct data_type {
    std::size_t name_{0};
    std::optional<atl::InstrumentId> instrument_;
    double value_{0};
  };
  template <class Ctx>
  void on_data(Ctx&, const atl::strategy::DataEvent<data_type>&) {}
};

TEST_CASE("replay main: with a bad data file and a refused bound the data file's error is the one reported") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 101, 102}));
  const auto ran = replay_main<DataProgram>(
    {"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA",
      "data.signal.file=" + dir.at("missing.csv"), "param.entry=200"}
  );
  CHECK(ran.exit_ == 1);
  CHECK(ran.err_ == "error: cannot open " + dir.at("missing.csv") + "\n");
}

/** @brief The script's program stating that it reads the book fields, which it does not. */
struct BookProgram : runtest::Program {
  using Program::Program;
  static constexpr bool reads_top_of_book = true;
};

/** @brief The script's program stating that it reads none. */
struct NoBookProgram : runtest::Program {
  using Program::Program;
  static constexpr bool reads_top_of_book = false;
};

static_assert(cmdatl::replay::reads_books<BookProgram>::value, "a stated book read");
static_assert(!cmdatl::replay::reads_books<NoBookProgram>::value, "a stated none");
static_assert(!cmdatl::replay::reads_books<runtest::Program>::value, "a program from an atlc before the fields");

TEST_CASE("replay: a compiled book-reading program is refused without replay.undefined_book, and replays with it") {
  const auto refusal = [](const std::vector<std::string>& args) {
    std::vector<std::string> owned{"driver"};
    owned.insert(owned.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& arg : owned) {
      argv.push_back(arg.data());
    }
    return cmdatl::replay::book_refusal<BookProgram>(static_cast<int>(argv.size()), argv.data());
  };
  CHECK(refusal({}) == cmdatl::replay::BOOK_REFUSED);
  CHECK(refusal({"replay.undefined_book=false"}) == cmdatl::replay::BOOK_REFUSED);
  CHECK(refusal({"replay.undefined_book=true"}) == 0);
  // Unreadable settings are main's to report.
  CHECK(refusal({"no-equals"}) == 0);
  char name[] = "driver";
  char* bare[] = {name};
  CHECK(cmdatl::replay::book_refusal<NoBookProgram>(1, bare) == 0);
  CHECK(cmdatl::replay::book_refusal<runtest::Program>(1, bare) == 0);
  // With the setting the library lets the replay start without books (a library before the fields has nothing to
  // refuse).
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 101, 102}));
  const auto ran = replay_main<BookProgram>(
    {"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA", "replay.undefined_book=true"}
  );
  CHECK(ran.exit_ == 0);
}

TEST_CASE("replay main: the pricing refusals by reason and the refusals before any replay") {
  const FreshScript fresh;
  Scratch dir;
  const auto file = dir.write("bars.csv", flat_bars({100, 101, 102}));
  const std::vector<std::string> base{"bars.source=csv", "bars.file=" + file, "bars.symbol=AAA", "instrument.x=AAA"};
  runtest::script().refusals_.price_not_representable_ = 4;
  runtest::script().refusals_.no_basis_price_ = 1;
  const auto counted = replay_main<runtest::Program>(base);
  REQUIRE(counted.exit_ == 0);
  CHECK(counted.out_.find("  \"pricing_refused\": 5,\n") != std::string::npos);
  CHECK(
    counted.out_.find("  \"pricing_refusal_reasons\": {\"no_basis_price\": 1, \"price_not_representable\": 4},\n") !=
    std::string::npos
  );
  runtest::script().refusals_ = runtest::Refusals{};
  const auto none = replay_main<runtest::Program>(base);
  CHECK(none.out_.find("  \"pricing_refused\": 0,\n  \"pricing_refusal_reasons\": {},\n") != std::string::npos);
  const auto with = [&base](std::vector<std::string> more) {
    auto args = base;
    args.insert(args.end(), more.begin(), more.end());
    return args;
  };
  const std::vector<std::pair<std::vector<std::string>, std::string>> refused{
    {{"orders.type=market", "orders.offset=0.001"}, "error: an offset prices a limit\n"},
    {{"bars.open_point=true"}, "error: bars.open_point is for a program with on_open/on_close\n"},
    {{"bars.source=store", "bars.store=test/1d/AAA"},
      "error: this binary was built without DuckDB (cmdatl builds with it when a spec reads a store)\n"},
    {{"output.fills=" + dir.at("no/such/dir/fills.csv")},
      "error: cannot write " + dir.at("no/such/dir/fills.csv") + "\n"},
    {{"output.equity=" + dir.at("no/such/dir/equity.csv")},
      "error: cannot write " + dir.at("no/such/dir/equity.csv") + "\n"},
    {{"noequals"}, "error: expected key=value, got 'noequals'\n"},
  };
  for (const auto& [more, says] : refused) {
    const auto ran = replay_main<runtest::Program>(with(more));
    CHECK(ran.exit_ == 1);
    CHECK(ran.err_ == says);
  }
  const auto session = replay_main<runtest::SessionProgram>(base);
  CHECK(session.exit_ == 1);
  CHECK(
    session.err_ ==
    "error: the program has on_open/on_close and a daily bar is a whole session: set bars.open_point = true, or give "
    "intraday bars\n"
  );
  // With open points but no session edge met, the replay fails instead of reporting a run that traded on nothing.
  auto open_points = base;
  open_points.push_back("bars.open_point=true");
  open_points.push_back("output.fills=" + dir.at("missed-fills.csv"));
  open_points.push_back("output.equity=" + dir.at("missed-equity.csv"));
  const auto missed = replay_main<runtest::SessionProgram>(open_points);
  CHECK(missed.exit_ == 1);
  CHECK(missed.err_.find("on_open never ran") != std::string::npos);
  // The session check comes before the files are written: a failed replay leaves neither behind.
  CHECK(!std::filesystem::exists(dir.at("missed-fills.csv")));
  CHECK(!std::filesystem::exists(dir.at("missed-equity.csv")));
  // And before any measure: a measure that would throw is never called.
  const auto checked_first =
    replay_main<runtest::SessionProgram>(open_points, same_fills, measures_of({{"broken", broken}}));
  CHECK(checked_first.exit_ == 1);
  CHECK(checked_first.err_.find("on_open never ran") != std::string::npos);
  CHECK(checked_first.err_.find("the measure") == std::string::npos);
  CHECK(!std::filesystem::exists(dir.at("missed-fills.csv")));
}

TEST_CASE("replay sweep: generated settings and files are read or refused with an exception and nothing else") {
  const FreshScript fresh;
  Scratch dir;
  std::mt19937_64 random(20261102);
  const auto pick = [&random](const std::vector<std::string>& from) {
    return from[std::uniform_int_distribution<std::size_t>(0, from.size() - 1)(random)];
  };
  const auto chance = [&random](int percent) {
    return std::uniform_int_distribution<int>(0, 99)(random) < percent;
  };
  const std::vector<std::string> columns{
    "ts", "date", "open", "high", "low", "close", "volume", "stamp", "symbol", "AAA", "BBB", "", " ", "close\r"
  };
  const std::vector<std::string> cells{
    "1", "-1", "0", "100", "100.5", "1e5", "1e400", "1e-400", "-0", "nan", "NaN", "", " ", "9223372036854775807",
    "-9223372036854775808", "99999999999999999999", "1577836800", "1577836800000", "-62135596801", "253402300800",
    "2020-01-01", "2020-02-30", "2020-01-01T09:00:00+09:00", "2020-01-01T23:59:59Z", "2020-01-01T09:00-14:59",
    "2020-01-01 09:00", "20200101", "00000000", "99991231", "open", "close", "clsoe", "AAA", "BBB", "\"", "\x01",
    "\xff\xfe", "0.299999999999999999", "123456789012345678901234567890"
  };
  const std::vector<std::pair<std::string, std::vector<std::string>>> keys{
    {"bars.source", {"csv", "wide", "store", "junk"}},
    {"bars.layout", {"long", "wide", "x"}},
    {"bars.time", {"ts", "date", "nope"}},
    {"bars.time_format", {"unix", "unix_ms", "unix_us", "yyyymmdd", "iso", "x"}},
    {"bars.timezone", {"UTC", "Z", "+09:00", "-05:30", "+9:00", "", "+-1:00", "+99:99", "x"}},
    {"bars.interval", {"1m", "45m", "2h", "1d", "1w", "1mo", "2d", "2x"}},
    {"bars.stamp", {"open", "close", "stamp", "date", "nope"}},
    {"bars.symbol", {"AAA", "BBB", ""}},
    {"bars.symbols", {"AAA", "AAA,BBB", ""}},
    {"bars.symbol_column", {"symbol", "nope"}},
    {"bars.columns.close", {"close", "AAA", "nope"}},
    {"replay.from", {"2020-01-01", "20200102", "2020-13-01", "x", "00010101"}},
    {"replay.to", {"2020-01-03", "99991231", "2019-12-31", ""}},
    {"replay.fill", {"next-open", "next-close", "close", "legs", "x"}},
    {"bars.open_point", {"true", "false", "x"}},
    {"replay.market", {"us", "kr", "x"}},
    {"replay.cash", {"100000", "1e5", "0", "-1", "x", "1e400"}},
    {"replay.commission", {"0", "0.001", "-1", "x"}},
    {"replay.min_commission", {"0", "1", "x"}},
    {"replay.sell_tax", {"0", "0.0018", "x"}},
    {"replay.slippage_ticks", {"0", "1", "-1", "99999999999", "x"}},
    {"replay.shorts", {"true", "false", "x"}},
    {"instrument.x", {"AAA", "BBB", "ZZZ"}},
  };
  // A program's data value `x`, read from the same file.
  const std::vector<std::pair<std::string, std::vector<std::string>>> data_keys{
    {"data.x.layout", {"long", "wide", "x"}},
    {"data.x.column", {"close", "x", "AAA", "nope"}},
    {"data.x.symbol_column", {"symbol", "AAA", "nope"}},
    {"data.x.time", {"ts", "date", "nope"}},
    {"data.x.time_format", {"unix", "unix_ms", "unix_us", "yyyymmdd", "iso", "x"}},
    {"data.x.timezone", {"UTC", "+09:00", "+99:99", "x"}},
  };
  std::size_t read = 0;
  std::size_t data_read = 0;
  std::size_t refused = 0;
  std::size_t replayed = 0;
  // CMDATL_TEST_SWEEP names a longer sweep, as the sanitizer runs take; never a shorter one.
  const char* const asked = std::getenv("CMDATL_TEST_SWEEP");
  const int count = std::max(asked ? std::atoi(asked) : 0, 3000);
  for (int k = 0; k < count; ++k) {
    // A third each: a long CSV, a wide table, or columns at random; then cells and settings changed at random.
    const auto shape = k % 3;
    const auto mutate = shape == 2 ? 100 : 8;
    std::vector<std::string> header;
    if (shape == 0) {
      header = {"ts", "open", "high", "low", "close", "volume"};
      if (chance(30)) {
        header.push_back("stamp");
      }
    } else if (shape == 1) {
      header = {"date", "AAA", "BBB"};
    } else {
      const auto width = std::uniform_int_distribution<int>(0, 8)(random);
      for (int c = 0; c < width; ++c) {
        header.push_back(chance(80) ? columns[static_cast<std::size_t>(c) % 8] : pick(columns));
      }
    }
    std::string text;
    for (std::size_t c = 0; c < header.size(); ++c) {
      text += (c == 0 ? "" : ",") + (chance(3) ? pick(columns) : header[c]);
    }
    text += chance(10) ? "\r\n" : "\n";
    const auto rows = std::uniform_int_distribution<int>(0, 8)(random);
    for (int r = 0; r < rows; ++r) {
      const auto n = chance(95) ? header.size() : std::uniform_int_distribution<std::size_t>(0, 9)(random);
      for (std::size_t c = 0; c < n; ++c) {
        std::string cell;
        if (chance(mutate)) {
          cell = pick(cells);
        } else if (c == 0) {
          cell = shape == 1 ? std::to_string(20200101 + r) : std::to_string(1577836800 + 86400 * r);
        } else if (c < header.size() && header[c] == "stamp") {
          cell = "close";
        } else {
          cell = std::to_string(100 + r + static_cast<int>(c));
        }
        text += (c == 0 ? "" : ",") + cell;
      }
      text += chance(3) ? "," : "";
      text += chance(5) ? "" : "\n";
    }
    const auto file = dir.write("f" + std::to_string(k % 4) + ".csv", text);
    std::vector<std::string> args;
    if (shape == 0) {
      args = {"bars.source=csv", "bars.symbol=AAA"};
    } else if (shape == 1) {
      args = {"bars.source=wide"};
    }
    args.push_back("bars.file=" + file);
    for (const auto& [key, values] : keys) {
      if (chance(shape == 2 ? 25 : 6)) {
        args.push_back(key + "=" + pick(values));
      }
    }
    if (chance(10)) {
      args.push_back("bars.open=" + file);
      args.push_back("bars.high=" + file);
      args.push_back("bars.low=" + file);
    }
    if (chance(5)) {
      args.push_back("bars.names=" + file);
    }
    if (chance(3)) {
      args.push_back(pick(cells));
    }
    INFO(k << ": " << text);
    try {
      const auto s = settings(args);
      const auto data = replay::load(s, chance(30) ? std::vector<std::string>{"AAA"} : std::vector<std::string>{});
      const bool wide = data.series_.empty() && !data.close_.names_.empty();
      const auto market = replay::market_of(s);
      const bool open_point = s.get_or("bars.open_point", "false") == "true";
      const auto feed = wide ? replay::events(data, market, open_point) : replay::bar_events(data, market, open_point);
      (void)replay::replay_config(s, data);
      (void)replay::fill_model(s);
      (void)feed;
      ++read;
      if (chance(40)) {
        args.push_back("instrument.x=AAA");
        const auto ran = replay_main<runtest::Program>(args);
        CHECK((ran.exit_ == 0 || ran.err_.rfind("error: ", 0) == 0));
        replayed += ran.exit_ == 0 ? 1 : 0;
      }
    } catch (const std::exception&) {
      ++refused;
    }
    try {
      // Settings that fit the file's shape, then changed at random.
      std::vector<std::string> with{"data.x.file=" + file};
      if (shape == 0) {
        with.push_back("data.x.column=close");
      } else if (shape == 1) {
        with.insert(with.end(), {"data.x.layout=wide", "data.x.time=date", "data.x.time_format=yyyymmdd"});
      }
      for (const auto& [key, values] : data_keys) {
        if (chance(shape == 2 ? 30 : 8)) {
          with.push_back(key + "=" + pick(values));
        }
      }
      (void)replay::load_data(
        settings(with), {"x"}, chance(50) ? std::vector<std::string>{"AAA"} : std::vector<std::string>{"AAA", "BBB"}
      );
      ++data_read;
    } catch (const std::exception&) {
    }
  }
  INFO("read " << read << ", refused " << refused << ", replayed " << replayed << ", data read " << data_read);
  CHECK(data_read > static_cast<std::size_t>(count / 30));
  CHECK(read > static_cast<std::size_t>(count / 20));
  CHECK(refused > static_cast<std::size_t>(count / 20));
  CHECK(replayed > static_cast<std::size_t>(count / 30));
}

TEST_CASE("a daily bar's date is its midnight's or the market's date of a session-time stamp") {
  const auto us = replay::session_of("us");
  const auto day = replay::day_of(20200102);
  // Noon at UTC-5 on 2020-01-02 is 17:00 UTC that day.
  const auto noon = day + std::chrono::hours(17);
  // A UTC midnight, a midnight at UTC-5, a bar stamped at the 09:30 open (14:30 UTC) and at the 16:00 close (21:00 UTC).
  CHECK(replay::market_noon(day, us) == noon);
  CHECK(replay::market_noon(day + std::chrono::hours(5), us) == noon);
  CHECK(replay::market_noon(day + std::chrono::hours(14) + std::chrono::minutes(30), us) == noon);
  CHECK(replay::market_noon(day + std::chrono::hours(21), us) == noon);
  // An Eastern Daylight midnight (04:00 UTC, 23:00 the day before at UTC-5) and a summer open (13:30 UTC).
  CHECK(replay::market_noon(day + std::chrono::hours(4), us) == noon);
  CHECK(replay::market_noon(day + std::chrono::hours(13) + std::chrono::minutes(30), us) == noon);
  // Under the KRX window: a KST midnight (15:00 UTC the day before), 00:00 UTC (09:00 KST, the open) and 15:30 KST.
  const auto krx = replay::session_of("kr");
  const auto krx_noon = day + std::chrono::hours(3);
  CHECK(replay::market_noon(day - std::chrono::hours(9), krx) == krx_noon);
  CHECK(replay::market_noon(day, krx) == krx_noon);
  CHECK(replay::market_noon(day + std::chrono::hours(6) + std::chrono::minutes(30), krx) == krx_noon);
  // Crypto: an Upbit daily candle opens at 00:00 UTC and dates that UTC day; its identity is KRW crypto, no venue.
  CHECK(replay::market_noon(day, replay::session_of("crypto")) == day + std::chrono::hours(12));
  const auto eth = replay::instrument_of("KRW-ETH", replay::store_market("upbit/1d/KRW-ETH"));
  CHECK(eth.id_ == atl::InstrumentId{atl::Country::KR, atl::Venue::UNSPECIFIED, "KRW-ETH"});
  CHECK(eth.type_ == atl::SecurityType::CRYPTO);
  CHECK(eth.currency_ == atl::Currency::krw());
  // Binance's testnet store, exactly, is USDT crypto on the same UTC day; a source that only starts so is not.
  CHECK(replay::market_noon(day, replay::session_of("crypto-usdt")) == day + std::chrono::hours(12));
  const auto btc = replay::instrument_of("BTCUSDT", replay::store_market("binance-testnet/1h/BTCUSDT"));
  CHECK(btc.id_ == atl::InstrumentId{atl::Country::KR, atl::Venue::UNSPECIFIED, "BTCUSDT"});
  CHECK(btc.type_ == atl::SecurityType::CRYPTO);
  CHECK(btc.currency_ == atl::Currency{"USDT"});
  CHECK(replay::store_market("binance-other/1h/BTCUSDT") == "us");
}

TEST_CASE("a fetch keeps only the bars finished when it began") {
  namespace rp = cmdatl::replay;
  using atl::BarInterval;
  using atl::BarStamp;
  using atl::BarUnit;
  const auto utc = [](int yyyymmdd, int hour, int minute = 0) {
    return rp::day_of(yyyymmdd) + std::chrono::hours(hour) + std::chrono::minutes(minute);
  };
  // Thursday 2024-03-14, 22:00 KST.
  const auto fetched = utc(20240314, 13);
  const auto kept =
    [&fetched](BarInterval interval, BarStamp stamp, std::vector<std::chrono::system_clock::time_point> at) {
      atl::BarSeries series;
      series.interval_ = interval;
      series.stamp_ = stamp;
      for (const auto& t : at) {
        atl::Bar bar;
        bar.timestamp_ = t;
        series.bars_.push_back(bar);
      }
      return rp::finished_bars(series, fetched, "kr").bars_.size();
    };
  // Minutes: open-stamped, ended by then; close-stamped, stamped by then.
  CHECK(
    kept(BarInterval{1, BarUnit::MINUTE}, BarStamp::OPEN, {utc(20240314, 12, 58), utc(20240314, 12, 59), fetched}) == 2
  );
  CHECK(kept(BarInterval{1, BarUnit::MINUTE}, BarStamp::CLOSE, {fetched, utc(20240314, 13, 1)}) == 1);
  // Days stamped 00:00 KST: the 13th's kept, the 14th's dropped, though its session closed at 15:30.
  CHECK(kept(BarInterval{1, BarUnit::DAY}, BarStamp::OPEN, {utc(20240312, 15), utc(20240313, 15)}) == 1);
  // Weeks from Monday 4 March (ended) and 11 March (not); months December 2023 and February 2024 (leap; ended), March.
  CHECK(kept(BarInterval{1, BarUnit::WEEK}, BarStamp::OPEN, {utc(20240303, 15), utc(20240310, 15)}) == 1);
  CHECK(
    kept(BarInterval{1, BarUnit::MONTH}, BarStamp::OPEN, {utc(20231130, 15), utc(20240131, 15), utc(20240229, 15)}) == 2
  );
  // Three days that closed as the fetch began, and three that had not.
  CHECK(kept(BarInterval{3, atl::BarUnit::DAY}, BarStamp::CLOSE, {fetched, fetched + std::chrono::hours(72)}) == 1);
  // Two weeks stamped at their open are refused before any are kept: only the source knows when they ended.
  atl::BarSeries weeks;
  weeks.interval_ = BarInterval{2, BarUnit::WEEK};
  weeks.stamp_ = BarStamp::OPEN;
  weeks.adjusted_ = false;
  atl::BarQuery asked;
  asked.interval_ = weeks.interval_;
  CHECK(rp::fetched_problem(weeks, asked) == "the adapter's 2w bars are not stamped at their close");
  weeks.stamp_ = BarStamp::CLOSE;
  CHECK(!rp::fetched_problem(weeks, asked));
  // Years 2023 (ended) and 2024 (not).
  CHECK(kept(BarInterval{1, BarUnit::YEAR}, BarStamp::OPEN, {utc(20221231, 15), utc(20231231, 15)}) == 1);
  // The reply dates a bar as the replay does: Monday 2026-10-12's, stamped 00:00 KST, is not Sunday's.
  CHECK(rp::market_date(rp::day_seconds(20261011) + 15 * 3600, "kr") == "2026-10-12");
}
