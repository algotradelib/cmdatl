// `run`: the pure parts (grammars, the cache key, the build's file writes) in process, and the command as a process
// against the real atlc and algotradelib (tagged `[acceptance][runs]`: they build a driver with CMake, and skip,
// reported, without CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX). `run` replaces itself with its driver, so it is never run
// in process.

#include "./broker-folders.hpp"
#include "./paper-support.hpp"
#include "./support.hpp"

#include <cmdatl/account/market.hpp>
#include <cmdatl/cmdatl>
#include <cmdatl/replay/replay.hpp>

#include <catch2/catch_test_macros.hpp>

#include <boost/json.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace support;
namespace json = boost::json;
namespace runs = cmdatl::runs;
namespace build = cmdatl::build;

TEST_CASE("run grammars: run ids, argument keys, structs and offsets") {
  CHECK(cmdatl::valid_run_id("r0123456789ab"));
  CHECK(!cmdatl::valid_run_id("r0123456789aB"));
  CHECK(!cmdatl::valid_run_id("r0123456789a"));
  CHECK(!cmdatl::valid_run_id("x0123456789ab"));
  CHECK(cmdatl::spec::valid_key("param.lookback"));
  CHECK(cmdatl::spec::valid_key(std::string(128, 'a')));
  CHECK(!cmdatl::spec::valid_key(std::string(129, 'a')));
  CHECK(!cmdatl::spec::valid_key("a b"));
  CHECK(!cmdatl::spec::valid_key(""));
  CHECK(cmdatl::spec::valid_struct("MeanReversion"));
  CHECK(cmdatl::spec::valid_struct("M" + std::string(63, 'a')));
  CHECK(!cmdatl::spec::valid_struct("M" + std::string(64, 'a')));
  CHECK(!cmdatl::spec::valid_struct("Params"));
  CHECK(!cmdatl::spec::valid_struct("Lane"));
  CHECK(!cmdatl::spec::valid_struct("meanReversion"));
  CHECK(!cmdatl::spec::valid_struct("Mean_Reversion"));
  CHECK(runs::valid_offset("0.01"));
  CHECK(runs::valid_offset("0"));
  CHECK(!runs::valid_offset("1"));
  CHECK(!runs::valid_offset("1.5"));
  CHECK(!runs::valid_offset("-0.1"));
  CHECK(!runs::valid_offset("0.01x"));
}

TEST_CASE("the market settings a run refuses before anything is built") {
  CHECK(!cmdatl::spec_refusal({"replay.market=kr"}, "kr"));
  CHECK(cmdatl::spec_refusal({}, "kr")->first == "replay.market");
  CHECK(cmdatl::spec_refusal({"replay.market=us"}, "kr")->first == "replay.market");
  CHECK(cmdatl::spec_refusal({"replay.market=kr", "bars.store=kis/krx"}, "kr")->first == "bars.store");
  CHECK(cmdatl::spec_refusal({"replay.market=kr", "bars.source=stdin"}, "kr")->first == "bars.source");
  CHECK(cmdatl::spec_refusal({"replay.market=kr", "replay.shorts=true"}, "kr")->first == "replay.shorts");
  CHECK(cmdatl::spec_refusal({"replay.market=kr", "bars.open_point=true"}, "kr")->first == "bars.open_point");
  CHECK(cmdatl::spec_refusal({"replay.market=kr", "replay.fill=decision-close"}, "kr")->first == "replay.fill");
  CHECK(cmdatl::spec_refusal({"replay.market=kr", "replay.fill=next-close"}, "kr")->first == "replay.fill");
  CHECK(!cmdatl::spec_refusal({"replay.market=kr", "replay.fill=next-open"}, "kr"));
  // The last value wins, as atlc's settings read it.
  CHECK(!cmdatl::spec_refusal({"replay.market=us", "replay.market=kr"}, "kr"));
  // A run on a broker's account trades an interval its broker serves, minutes to 4 hours or a day.
  using cmdatl::brokers::interval_refusal;
  const auto kis = [](algotradelib::BarInterval interval) {
    const auto& served = cmdatl::brokers::find_entry("kis")->intervals_;
    return std::count(served.begin(), served.end(), algotradelib::bar_interval_name(interval)) != 0;
  };
  CHECK(!interval_refusal("1d", kis));
  CHECK(interval_refusal("5m", kis) == "bars.interval = \"5m\": this account's broker does not serve it");
  // Served, but a week cannot be told finished while it is read.
  CHECK(interval_refusal("1w", kis) == "bars.interval = \"1w\": a run trades bars of 1m to 4h and 1d");
  // Flow: the key, then a broker with a signed feed (none yet), one-minute bars, the feed's symbol cap.
  auto feed = *cmdatl::builtin::from_word("kiwoom");
  feed.trade_stream_ = true;
  feed.trade_symbols_ = 1;
  const std::vector<std::string> one{"bars.interval=1m", "instrument.x=005930"};
  const auto key = [&](bool flow, bool asked, const cmdatl::builtin::Facts* facts, std::vector<std::string> args) {
    const auto refused = cmdatl::flow_refusal(flow, asked, facts, args);
    return refused ? refused->first : std::string();
  };
  CHECK(key(false, false, nullptr, one).empty());
  CHECK(key(true, false, &feed, one) == "build.trade_stream");
  CHECK(key(false, true, nullptr, one) == "build.trade_stream");
  for (const auto& facts : cmdatl::builtin::FACTS) {
    CHECK(key(true, true, &facts, one) == "build.trade_stream");
  }
  CHECK(key(true, true, &feed, {"bars.interval=5m", "instrument.x=005930"}) == "bars.interval");
  CHECK(key(true, true, &feed, {"instrument.x=005930"}) == "bars.interval");
  CHECK(key(true, true, &feed, {"bars.interval=1m", "instrument.x=005930", "instrument.y=000660"}) == "instruments");
  CHECK(key(true, true, &feed, one).empty());
  CHECK(key(false, true, &feed, one).empty());
  // Books: the key, a broker with a depth stream (none yet), intraday bars for a program reading them, the symbols,
  // each one the stream takes as the run subscribes it.
  auto depth = *cmdatl::builtin::from_word("kiwoom");
  depth.depth_stream_ = true;
  depth.depth_symbols_ = 1;
  const auto any = [](const std::string&) {
    return true;
  };
  const auto book = [&](bool reads, bool asked, const cmdatl::builtin::Facts* facts, std::vector<std::string> args) {
    const auto refused = cmdatl::book_refusal(reads, asked, facts, args, any);
    return refused ? refused->first : std::string();
  };
  CHECK(book(false, false, nullptr, one).empty());
  CHECK(book(true, false, &depth, one) == "build.depth_stream");
  CHECK(book(false, true, nullptr, one) == "build.depth_stream");
  for (const auto& facts : cmdatl::builtin::FACTS) {
    CHECK(book(true, true, &facts, one) == "build.depth_stream");
    CHECK(book(false, true, &facts, one) == "build.depth_stream");
  }
  CHECK(book(true, true, &depth, {"instrument.x=005930"}) == "bars.interval");
  CHECK(book(true, true, &depth, {"bars.interval=1d", "instrument.x=005930"}) == "bars.interval");
  // Recording alone takes daily bars.
  CHECK(book(false, true, &depth, {"instrument.x=005930"}).empty());
  CHECK(book(true, true, &depth, {"bars.interval=5m"}) == "instruments");
  CHECK(book(true, true, &depth, {"bars.interval=1m", "instrument.x=005930", "instrument.y=000660"}) == "instruments");
  CHECK(book(true, true, &depth, one).empty());
  const auto lane =
    cmdatl::book_refusal(true, true, &depth, {"bars.interval=1m", "instrument.x=00593A"}, [](const std::string& s) {
      return s == "005930";
    });
  REQUIRE(lane);
  CHECK(lane->first == "instruments");
  CHECK(lane->second.find("00593A") != std::string::npos);
  // A library that gives the stream no lane check refuses every lane.
  const auto unchecked = cmdatl::book_refusal(true, true, &depth, one, [](const std::string&) -> std::optional<bool> {
    return std::nullopt;
  });
  REQUIRE(unchecked);
  CHECK(unchecked->first == "build.depth_stream");
  CHECK(unchecked->second.find("DepthStream::accepts") != std::string::npos);
}

namespace {

/** @brief Capabilities of a broker that states its session hours. */
struct States {
  /** @brief It does. */
  static constexpr bool has_calendar_sessions = true;
};

/** @brief Capabilities of a broker that does not. */
struct StatesNone {
  /** @brief It does not. */
  static constexpr bool has_calendar_sessions = false;
};

} // namespace

TEST_CASE("an account's market follows its broker's row and a run on Alpaca is refused before anything is read") {
  namespace atl = algotradelib;
  cmdatl::OperatorConfig config;
  for (const auto* word : {"kis", "mock", "a-folder"}) {
    config.broker_ = word;
    const auto market = cmdatl::account_market(config);
    CHECK(market.country_ == atl::Country::KR);
    CHECK(market.venue_ == atl::Venue::COMBINED);
    CHECK(market.currency_ == atl::Currency::krw());
    CHECK(market.window_.utc_offset_ == atl::strategy::SessionWindow::krx().utc_offset_);
    CHECK(cmdatl::instrument_of(market, "005930") == cmdatl::kr("005930"));
  }
  config.broker_ = "alpaca";
  const auto us = cmdatl::account_market(config);
  CHECK(us.country_ == atl::Country::US);
  CHECK(us.venue_ == atl::Venue::UNSPECIFIED);
  CHECK(us.currency_ == atl::Currency::usd());
  CHECK(cmdatl::instrument_of(us, "SPY") == atl::InstrumentId{atl::Country::US, atl::Venue::UNSPECIFIED, "SPY"});
  const auto preset = cmdatl::replay::session_of("us");
  CHECK(us.window_.open_ == preset.open_);
  CHECK(us.window_.close_ == preset.close_);
  CHECK(us.window_.utc_offset_ == preset.utc_offset_);
  // The account's day starts at 05:00 UTC: 23:30 New York on 11-23 is 11-23, 10:30 on 11-24 is 11-24 (11-25 in KST).
  const auto day = [](const std::string& kst_noon) {
    return cmdatl::kst_day(kst(kst_noon + "T12:00"));
  };
  CHECK(cmdatl::market_day(us, kst("2026-11-24T13:30")) == day("2026-11-23"));
  CHECK(cmdatl::market_day(us, kst("2026-11-25T00:30")) == day("2026-11-24"));
  CHECK(cmdatl::kst_day(kst("2026-11-25T00:30")) == day("2026-11-25"));
  // The fixed offset dates 00:00-01:00 EDT to the day before, when nothing trades: 00:30 EDT on 07-15 is 07-14.
  CHECK(cmdatl::market_day(us, kst("2026-07-15T13:30")) == day("2026-07-14"));
  // The phase: the stated hours where the broker states them, else the window (KRX's, closed by 23:40 KST).
  atl::TradingCalendar calendar;
  calendar.country_ = atl::Country::US;
  const std::vector<std::pair<unsigned, cmdatl::Clock::time_point>> opens{
    {24, kst("2026-11-24T23:30")}, {25, kst("2026-11-25T23:30")}
  };
  for (const auto& [date, open] : opens) {
    atl::TradingDay day_row;
    day_row.date_ = atl::Date{2026, 11, date};
    day_row.open_ = true;
    day_row.regular_ = atl::SessionHours{open, open + std::chrono::hours(6) + std::chrono::minutes(30)};
    calendar.days_.push_back(day_row);
  }
  const auto at = kst("2026-11-24T23:40");
  const auto kr = cmdatl::market_of_word("kr");
  CHECK(cmdatl::market_phase<States>(us, &calendar, at) == atl::strategy::MarketPhase::OPEN);
  CHECK(cmdatl::market_phase<States>(us, nullptr, at) == atl::strategy::MarketPhase::UNKNOWN);
  CHECK(cmdatl::market_phase<StatesNone>(kr, &calendar, at) == atl::strategy::MarketPhase::POST_CLOSE);
  // A run spec on an Alpaca account names the us market.
  CHECK(!cmdatl::spec_refusal({"replay.market=us"}, "us"));
  const auto refused = cmdatl::spec_refusal({"replay.market=kr"}, "us");
  REQUIRE(refused);
  CHECK(refused->second.find("US shares in dollars") != std::string::npos);
  // Alpaca states no buying power: `run` refuses before atlc, the spec, the keychain or the build.
  const support::PaperFixture fixture;
  fixture.write_config(
    "[account]\nbroker = \"alpaca\"\nenv = \"demo\"\nnumber = \"PA0000000001\"\n\n[limits]\nsymbols = [\"SPY\"]\n"
    "position = { SPY = 2 }\norder_value = \"1000\"\ndaily_orders = 3\n"
  );
  const auto ran = fixture.json({"run", (fixture.dir() / "absent.toml").string()});
  INFO(ran.out_);
  CHECK(ran.exit_ == 1);
  CHECK(code_of(ran.out_) == "config.invalid");
  CHECK(ran.out_.find("states no buying power") != std::string::npos);
  CHECK(!std::filesystem::exists(fixture.dir() / "state"));
  // With a run budget the refusal is lifted; transfers fund the current run, so a new run refuses them, and --resume
  // needs a budget.
  const std::string budgeted =
    "[account]\nbroker = \"alpaca\"\nenv = \"demo\"\nnumber = \"PA0000000001\"\n\n[limits]\nsymbols = [\"SPY\"]\n"
    "position = { SPY = 2 }\norder_value = \"1000\"\ndaily_orders = 3\nbudget = \"500\"\n"
    "fees = { commission_rate = 0, commission_minimum = 0 }\n";
  fixture.write_config(budgeted);
  auto lifted = fixture.json({"run", (fixture.dir() / "absent.toml").string()});
  CHECK(lifted.out_.find("states no buying power") == std::string::npos);
  fixture.write_config(budgeted + "[[limits.transfer]]\nid = \"d-1\"\namount = 100\n");
  lifted = fixture.json({"run", (fixture.dir() / "absent.toml").string()});
  CHECK(code_of(lifted.out_) == "config.invalid");
  CHECK(lifted.out_.find("limits.transfer") != std::string::npos);
  fixture.write_config(
    "[account]\nbroker = \"kis\"\nnumber = \"12345678-01\"\n\n[limits]\nsymbols = [\"005930\"]\n"
    "position = { \"005930\" = 1 }\norder_value = 1000\ndaily_orders = 3\n"
  );
  lifted = fixture.json({"run", "--resume", (fixture.dir() / "absent.toml").string()});
  CHECK(code_of(lifted.out_) == "usage.bad_value");
  CHECK(!std::filesystem::exists(fixture.dir() / "state"));
}

TEST_CASE("a run on a broker's account builds its driver before any login is read") {
  const PaperFixture fixture;
  fixture.write_config(
    "[account]\nbroker = \"kiwoom\"\nenv = \"demo\"\nnumber = \"1234567890\"\n\n[limits]\nsymbols = [\"005930\"]\n"
    "position = { \"005930\" = 1 }\norder_value = 1000000\ndaily_orders = 3\n"
  );
  fixture.arm();
  const FakeAtlc fake(
    "check out " + INFO_OK + "\nbuild args\nbuild err error: the library refuses the program\nbuild exit 1\n"
  );
  spit(
    fake.dir() / "k.toml",
    "strategy = 'dip.atls'\n[instruments]\nx = '005930'\n[replay]\nmarket = 'kr'\n[orders]\ntype = 'limit'\noffset = 0.01\n"
  );
  // The store stands in for the system's here, and answers that it was reached.
  const ScopedVariable no_store("CMDATL_TEST_NO_STORE", "1");
  const auto ran = fixture.json({"run", (fake.dir() / "k.toml").string()});
  INFO(ran.out_);
  // The build's refusal, not the store's answer.
  CHECK(code_of(ran.out_) == "program.invalid");
  CHECK(!fake.args("build").empty());
}

TEST_CASE("a build of a run or a fetch on a broker folder sees none of the variables the folder names") {
  const PaperFixture fixture;
  const BrokerFolders project;
  const auto folder = project.folder(
    "acme",
    "display = \"A broker\"\ndemo = true\nvariables = \"ACME\"\n"
    "[[fields]]\nname = \"key\"\nprompt = \"Key: \"\nvariable = \"KEY\"\n"
  );
  fixture.write_config(
    "[account]\nbroker = \"acme\"\nadapter = \"" + folder.string() +
    "\"\nenv = \"demo\"\n\n[limits]\nsymbols = [\"005930\"]\nposition = { \"005930\" = 1 }\n"
    "order_value = 1000000\ndaily_orders = 3\n"
  );
  fixture.arm();
  const FakeAtlc fake("check out " + INFO_OK + "\nbuild exit 1\n");
  const std::string market = "[instruments]\nx = '005930'\n[replay]\nmarket = 'kr'\n";
  spit(fake.dir() / "run.toml", "strategy = 'dip.atls'\n" + market + "[orders]\ntype = 'limit'\noffset = 0.01\n");
  spit(
    fake.dir() / "fetch.toml",
    "strategy = 'dip.atls'\n[bars]\nsource = 'acme'\nadapter = '" + folder.string() +
      "'\ncount = 5\nstore_root = 'store'\n" + market
  );
  const auto file = fake.dir() / "inherited";
  const ScopedVariable names("CMDATL_TEST_NAMES", "CMDATL_TEST_NAMES ACME_KEY ACME_DEMO_KEY");
  const ScopedVariable inherited("CMDATL_TEST_INHERITED", file.string());
  const ScopedVariable no_stand_in("CMDATL_TEST_BACKTEST_DRIVER", std::nullopt);
  for (
    const auto& words : std::vector<std::vector<std::string>>{
      {"run", (fake.dir() / "run.toml").string()}, {"strategy", "backtest", (fake.dir() / "fetch.toml").string()}
    }
  ) {
    const ScopedVariable real("ACME_KEY", "fake");
    const ScopedVariable demo("ACME_DEMO_KEY", "fake");
    const auto ran = fixture.json(words);
    INFO(ran.out_);
    CHECK(code_of(ran.out_) == "program.invalid");
    // Written by the last atlc started, the build's.
    CHECK(slurp(file) == "CMDATL_TEST_NAMES\n");
  }
  cmdatl::auth::env_logins() = {};
}

TEST_CASE("the driver's broker.hpp the build writes for each built-in is the fixture its compile target reads") {
  for (const auto& facts : cmdatl::builtin::FACTS) {
    const auto fixture =
      std::filesystem::path(CMDATL_SOURCE_DIR) / "tests" / "builtin" / std::string(facts.name_) / "broker.hpp";
    CHECK(build::broker_header(facts) == slurp(fixture));
  }
}

TEST_CASE("a broker folder's driver header names the folder it is built from, every byte escaped") {
  build::Request request;
  request.struct_ = "Dip";
  CHECK(build::program_header(request).find("CMDATL_ADAPTER_FOLDER") == std::string::npos);
  // A folder whose path holds a quote, a backslash, a space, a line break, a digit after an escape and UTF-8.
  const std::string folder = "/p/a \"b\\c\n7/\xed\x8f\xb4\xeb\x8d\x94";
  request.adapter_ = cmdatl::auth::AdapterSnapshot{"vendor", folder, {}};
  const auto header = build::program_header(request);
  const std::string define = "#define CMDATL_ADAPTER_FOLDER \"";
  const auto at = header.find(define);
  REQUIRE(at != std::string::npos);
  const auto begin = at + define.size();
  const auto end = header.find('"', begin);
  REQUIRE(end != std::string::npos);
  // The literal is only three-digit octal escapes, which a C++ compiler reads back byte for byte.
  const auto literal = header.substr(begin, end - begin);
  REQUIRE(literal.size() == 4 * folder.size());
  std::string decoded;
  for (std::size_t k = 0; k < literal.size(); k += 4) {
    REQUIRE(literal[k] == '\\');
    for (std::size_t d = 1; d <= 3; ++d) {
      REQUIRE((literal[k + d] >= '0' && literal[k + d] <= '7'));
    }
    decoded.push_back(static_cast<char>(std::stoi(literal.substr(k + 1, 3), nullptr, 8)));
  }
  CHECK(decoded == folder);
}

/**
 * @brief The names in a directory but the cache's tag: the shapes, in the drivers' cache.
 * @param dir The directory; none when it does not exist.
 * @return The names.
 */
static std::set<std::string> files_in(const std::filesystem::path& dir) {
  std::set<std::string> out;
  std::error_code ec;
  for (
    auto it = std::filesystem::directory_iterator(dir, ec); !ec && it != std::filesystem::directory_iterator();
    it.increment(ec)
  ) {
    if (it->path().filename() != build::CACHE_TAG_NAME) {
      out.insert(it->path().filename().string());
    }
  }
  return out;
}

TEST_CASE("a backtest's program header checks each measure in one line and lists them in order, a run's has none") {
  build::Request request;
  request.struct_ = "Dip";
  request.kind_ = build::DriverKind::BACKTEST;
  request.measures_ = {"calmar", "hit_rate"};
  const auto text = build::program_header(request);
  const std::string signature = " must be callable as double(const algotradelib::backtest::MeasureInput&)\"\n";
  CHECK(text.find("    \"measures: calmar" + signature) != std::string::npos);
  CHECK(text.find("    \"measures: hit_rate" + signature) != std::string::npos);
  CHECK(
    text.find("constexpr auto cmdatl_call_1 = [](const auto& cmdatl_input) -> decltype(hit_rate(cmdatl_input)) {\n") !=
    std::string::npos
  );
  const auto first = text.find(
    "    {\"calmar\", [](const algotradelib::backtest::MeasureInput& cmdatl_input) -> double {\n"
    "      return calmar(cmdatl_input);\n    }},\n"
  );
  REQUIRE(first != std::string::npos);
  CHECK(text.find("    {\"hit_rate\", [](", first) != std::string::npos);
  CHECK(text.find("return {};") == std::string::npos);
  request.kind_ = build::DriverKind::RUN;
  const auto run = build::program_header(request);
  request.measures_.clear();
  CHECK(run == build::program_header(request));
  CHECK(run.find("program_measures") == std::string::npos);
  CHECK(run.find("#include <vector>") == std::string::npos);
}

TEST_CASE("a backtest's program header lists the program's measures first, called on Program; a run's none") {
  build::Request request;
  request.struct_ = "Dip";
  request.kind_ = build::DriverKind::BACKTEST;
  request.program_measures_ = {"total", "cmdatl_x"};
  request.measures_ = {"calmar"};
  const auto text = build::program_header(request);
  const auto total = text.find(
    "    {\"total\", [](const algotradelib::backtest::MeasureInput& cmdatl_input) -> double {\n"
    "      return Program::measure_total(cmdatl_input);\n    }},\n"
  );
  REQUIRE(total != std::string::npos);
  const auto other = text.find("    {\"cmdatl_x\", [](", total);
  REQUIRE(other != std::string::npos);
  CHECK(text.find("    {\"calmar\", [](", other) != std::string::npos);
  // Only the spec's measure is checked: atlc writes the program's signature.
  CHECK(
    text.find("cmdatl_call_0 = [](const auto& cmdatl_input) -> decltype(calmar(cmdatl_input))") != std::string::npos
  );
  CHECK(text.find("cmdatl_call_1") == std::string::npos);
  CHECK(text.find("measures: total") == std::string::npos);
  // The program's alone make a table without checks.
  request.measures_.clear();
  const auto alone = build::program_header(request);
  CHECK(alone.find("static_assert") == std::string::npos);
  CHECK(alone.find("Program::measure_cmdatl_x(cmdatl_input)") != std::string::npos);
  request.kind_ = build::DriverKind::RUN;
  const auto run = build::program_header(request);
  request.program_measures_.clear();
  CHECK(run == build::program_header(request));
}

TEST_CASE("the program's header is in the shape's key by its path and bytes, and nothing else changes without it") {
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "cache").string());
  std::filesystem::create_directories(dir.path() / "package");
  spit(dir.path() / "package" / "algotradelibConfig.cmake", "");
  spit(dir.path() / "user.hpp", "#pragma once\n");
  build::Request request;
  request.atlc_ = "/usr/bin/false";
  request.program_ = (dir.path() / "dip.atls").string();
  request.struct_ = "Dip";
  request.indicators_ = "incremental";
  request.package_ = (dir.path() / "package").string();
  request.kind_ = build::DriverKind::BACKTEST;
  const auto drivers = dir.path() / "cache" / "cmdatl" / "drivers";
  // The shape a build takes: its directory is made before atlc runs (here atlc fails at once).
  const auto shape_of = [&request, &dir, &drivers]() {
    const auto before = files_in(drivers);
    const auto failed = build::build_driver(request, dir.path(), [](const std::string&) {});
    REQUIRE(failed);
    auto after = files_in(drivers);
    for (const auto& name : before) {
      after.erase(name);
    }
    return after.empty() ? std::string() : *after.begin();
  };
  const auto lookup = [](const std::string& key) {
    return cmdatl::variable(key.c_str());
  };
  // Without a header, the key a backtest's shape always had.
  const auto plain = shape_of();
  CHECK(
    plain ==
    build::shape_name(request.program_, request.struct_, request.indicators_, lookup, request.package_, {"backtest"})
  );
  request.header_ = (dir.path() / "user.hpp").string();
  const auto with = shape_of();
  CHECK(!with.empty());
  CHECK(with != plain);
  // The same bytes build in the same shape; one byte more is another shape.
  CHECK(shape_of().empty());
  spit(dir.path() / "user.hpp", "#pragma once\n\n");
  const auto edited = shape_of();
  CHECK(!edited.empty());
  CHECK(edited != with);
  // The same bytes under another path are another shape too.
  const auto first = request.header_;
  spit(dir.path() / "other.hpp", slurp(first));
  request.header_ = (dir.path() / "other.hpp").string();
  const auto moved = shape_of();
  CHECK(!moved.empty());
  CHECK(moved != edited);
  request.header_ = first;
  // A header that cannot be read is refused before a shape is made (root reads it anyway: then nothing to check).
  ::chmod(request.header_.c_str(), 0);
  if (::access(request.header_.c_str(), R_OK) != 0) {
    const auto before = files_in(drivers);
    const auto refused = build::build_driver(request, dir.path(), [](const std::string&) {});
    REQUIRE(refused);
    CHECK(refused->body_.at("error").as_object().at("code").as_string() == "spec.invalid");
    CHECK(files_in(drivers) == before);
  }
  ::chmod(request.header_.c_str(), 0600);
}

TEST_CASE("a backtest's measures are in the shape's key by name and order, and a run's are not") {
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "cache").string());
  std::filesystem::create_directories(dir.path() / "package");
  spit(dir.path() / "package" / "algotradelibConfig.cmake", "");
  build::Request request;
  request.atlc_ = "/usr/bin/false";
  request.program_ = (dir.path() / "dip.atls").string();
  request.struct_ = "Dip";
  request.indicators_ = "incremental";
  request.package_ = (dir.path() / "package").string();
  const auto drivers = dir.path() / "cache" / "cmdatl" / "drivers";
  // The shapes made so far, each made before atlc runs (here atlc fails at once).
  const auto shapes = [&request, &dir, &drivers]() {
    REQUIRE(build::build_driver(request, dir.path(), [](const std::string&) {}));
    return files_in(drivers);
  };
  const auto lookup = [](const std::string& key) {
    return cmdatl::variable(key.c_str());
  };
  const auto name = [&request, &lookup](const std::vector<std::string>& extra) {
    return build::shape_name(request.program_, request.struct_, request.indicators_, lookup, request.package_, extra);
  };
  // A run's measures change nothing: its shape is the one without them.
  request.kind_ = build::DriverKind::RUN;
  request.measures_ = {"a", "b"};
  CHECK(shapes() == std::set<std::string>{name({})});
  request.kind_ = build::DriverKind::BACKTEST;
  request.measures_.clear();
  CHECK(shapes().count(name({"backtest"})) == 1);
  request.measures_ = {"a", "b"};
  CHECK(shapes().count(name({"backtest", "measures=|a;b"})) == 1);
  CHECK(shapes().size() == 3);
  request.measures_ = {"b", "a"};
  CHECK(shapes().size() == 4);
  request.measures_ = {"a"};
  CHECK(shapes().size() == 5);
  request.measures_ = {"a", "b"};
  CHECK(shapes().size() == 5);
  // The program's names before the `|`: alone, with the spec's, and never in a run's key.
  request.program_measures_ = {"p"};
  request.measures_.clear();
  CHECK(shapes().count(name({"backtest", "measures=p|"})) == 1);
  request.measures_ = {"a", "b"};
  CHECK(shapes().count(name({"backtest", "measures=p|a;b"})) == 1);
  request.program_measures_ = {"p", "q"};
  CHECK(shapes().count(name({"backtest", "measures=p;q|a;b"})) == 1);
  CHECK(shapes().size() == 8);
  request.kind_ = build::DriverKind::RUN;
  CHECK(shapes().size() == 8);
}

TEST_CASE("a failed driver build's message leads with its first error, colored or not, then the tail as it was") {
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "cache").string());
  std::filesystem::create_directories(dir.path() / "package");
  spit(dir.path() / "package" / "algotradelibConfig.cmake", "");
  // An atlc that writes a strategy and the runtime, and a cmake that configures and then fails as a compiler does.
  std::filesystem::create_directories(dir.path() / "bin");
  const auto atlc = dir.path() / "bin" / "atlc";
  spit(atlc, "#!/bin/sh\nprintf '#pragma once\\n' > \"$4\"\nmkdir -p \"$8/atls\" && : > \"$8/atls/ops.hpp\"\n");
  const auto stderr_text = dir.path() / "stderr.txt";
  spit(
    dir.path() / "bin" / "cmake",
    "#!/bin/sh\nif [ \"$1\" = --build ]; then cat '" + stderr_text.string() + "' >&2; exit 1; fi\nexit 0\n"
  );
  ::chmod(atlc.c_str(), 0700);
  ::chmod((dir.path() / "bin" / "cmake").c_str(), 0700);
  const ScopedVariable path("PATH", (dir.path() / "bin").string() + ":/usr/bin:/bin");
  build::Request request;
  request.atlc_ = atlc.string();
  request.program_ = (dir.path() / "dip.atls").string();
  request.struct_ = "Dip";
  request.indicators_ = "incremental";
  request.package_ = (dir.path() / "package").string();
  request.kind_ = build::DriverKind::BACKTEST;
  // Clang's colors put escapes between the colon and the word; more than a tail of lines follows.
  const std::vector<std::string> firsts{
    "\x1b[1mstrategy.hpp:16:15: \x1b[0m\x1b[0;1;31merror: \x1b[0m\x1b[1mstatic assertion failed: X is not defined\x1b[0m",
    "strategy.hpp:16:15: error: static assertion failed: X is not defined",
    // A hyperlink around the file name, ended by `ESC \` or by BEL, and an escape that is not a color: kept as they are.
    "\x1b]8;;file:///src/strategy.hpp\x1b\\strategy.hpp\x1b]8;;\x1b\\:16:15: error: static assertion failed: X is not defined",
    "\x1b]8;;file:///src/strategy.hpp\x07strategy.hpp\x1b]8;;\x07:16:15: error: static assertion failed: X is not defined",
    "strategy.hpp:16:15\x1b[1@: error: static assertion failed: X is not defined",
  };
  for (const auto& first : firsts) {
    INFO(first);
    std::string text = "In file included from main.cpp:7:\n" + first + "\n";
    std::vector<std::string> later;
    for (int k = 0; k < 25; ++k) {
      later.push_back("note " + std::to_string(k));
      text += later.back() + "\n";
    }
    spit(stderr_text, text);
    const auto failed = build::build_driver(request, dir.path(), [](const std::string&) {});
    REQUIRE(failed);
    const auto& error = failed->body_.at("error").as_object();
    CHECK(error.at("code").as_string() == "build.failed");
    std::string tail;
    for (std::size_t k = later.size() - cmdatl::STDERR_TAIL_LINES; k < later.size(); ++k) {
      tail += (tail.empty() ? "" : "\n") + later[k];
    }
    CHECK(error.at("message").as_string() == "building the driver failed: " + first + "\n" + tail);
    CHECK(failed->body_.at("stderr").as_array().size() == cmdatl::STDERR_TAIL_LINES);
  }
}

TEST_CASE("a shape's key changes with each input it holds, and with nothing else") {
  std::map<std::string, std::string> env;
  const auto lookup = [&env](const std::string& name) -> std::optional<std::string> {
    const auto found = env.find(name);
    return found == env.end() ? std::nullopt : std::optional<std::string>(found->second);
  };
  const auto base = build::shape_name("/p/a.atls", "A", "incremental", lookup, "/pkg");
  CHECK(base.rfind("A-", 0) == 0);
  CHECK(base.size() == 2 + 16);
  CHECK(build::shape_name("/p/a.atls", "A", "incremental", lookup, "/pkg") == base);
  CHECK(build::shape_name("/p/b.atls", "A", "incremental", lookup, "/pkg") != base);
  CHECK(build::shape_name("/p/a.atls", "A", "exact", lookup, "/pkg") != base);
  CHECK(build::shape_name("/p/a.atls", "A", "incremental", lookup, "/other") != base);
  for (const auto& name : build::KEY_VARIABLES) {
    env = {{name, "x"}};
    CHECK(build::shape_name("/p/a.atls", "A", "incremental", lookup, "/pkg") != base);
    // Set and empty differ from unset.
    env = {{name, ""}};
    CHECK(build::shape_name("/p/a.atls", "A", "incremental", lookup, "/pkg") != base);
  }
  env = {{"PATH", "/y"}};
  CHECK(build::shape_name("/p/a.atls", "A", "incremental", lookup, "/pkg") == base);
  // The order stream is its own shape on a broker's account, and changes nothing where it is not built.
  build::Request request{"atlc", "1", "/p/a.atls", "A", "incremental"};
  request.broker_ = "kis";
  const auto polling = build::shape_extras(request);
  request.order_stream_ = true;
  const auto streaming = build::shape_extras(request);
  CHECK(polling == std::vector<std::string>{"broker=kis"});
  CHECK(streaming == std::vector<std::string>{"broker=kis", "order_stream"});
  // So are the trades, which come with the order stream.
  request.trade_stream_ = true;
  CHECK(build::shape_extras(request) == std::vector<std::string>{"broker=kis", "order_stream", "trade_stream"});
  // And the books, which bring their own stream.
  request.order_stream_ = false;
  request.trade_stream_ = false;
  request.depth_stream_ = true;
  CHECK(build::shape_extras(request) == std::vector<std::string>{"broker=kis", "depth_stream"});
  // And a program that trades fractions.
  request.depth_stream_ = false;
  request.fractional_ = true;
  CHECK(build::shape_extras(request) == std::vector<std::string>{"broker=kis", "quantities=fractional"});
  request.fractional_ = false;
  request.broker_.clear();
  CHECK(build::shape_extras(request).empty());
}

TEST_CASE("a build's children run without the locators the key does not hold") {
  const auto out = build::child_environment(
    {"PATH=/bin", "CMAKE_PREFIX_PATH=/x", "algotradelib_DIR=/y", "ALGOTRADELIB_ROOT=/z", "OPENSSL_ROOT_DIR=/o",
      "BOOST_ROOT=/b", "Foo_DIR=/f", "HOME=/h", "CXX=clang++"}
  );
  CHECK(
    out ==
    std::vector<std::string>{
      "PATH=/bin", "CMAKE_PREFIX_PATH=/x", "OPENSSL_ROOT_DIR=/o", "BOOST_ROOT=/b", "HOME=/h", "CXX=clang++"
    }
  );
}

TEST_CASE("the build writes a file only when its bytes change") {
  const ScratchDir dir;
  const auto file = dir.path() / "src" / "deep" / "a.hpp";
  CHECK(build::write_if_changed(file, "one") == build::Written::REPLACED);
  struct stat before{};
  REQUIRE(::stat(file.c_str(), &before) == 0);
  CHECK(build::write_if_changed(file, "one") == build::Written::UNCHANGED);
  struct stat same{};
  REQUIRE(::stat(file.c_str(), &same) == 0);
  CHECK(same.st_ino == before.st_ino);
  CHECK(build::write_if_changed(file, "two") == build::Written::REPLACED);
  CHECK(slurp(file) == "two");
  CHECK(build::files_under(dir.path() / "src") == std::set<std::string>{"deep/a.hpp"});
}

TEST_CASE("the driver's sources are carried inside cmdatl, and only the modules it may include") {
  std::set<std::string> paths;
  for (const auto& file : cmdatl::DRIVER_FILES) {
    paths.insert(file.path_);
    std::size_t size = 0;
    for (std::size_t k = 0; k < file.count_; ++k) {
      CHECK(file.sizes_[k] <= 16u * 1024u);
      size += file.sizes_[k];
    }
    CHECK((size > 0 || std::string(file.path_).find("LICENSE") != std::string::npos));
  }
  CHECK(paths.count("main.cpp") == 1);
  CHECK(paths.count("CMakeLists.txt") == 1);
  CHECK(paths.count("cmdatl/driver/run.hpp") == 1);
  // The replay module, which both drivers include; nothing of atlc's runtime is carried.
  CHECK(paths.count("cmdatl/replay/replay.hpp") == 1);
  CHECK(paths.count("cmdatl/replay/settings.hpp") == 1);
  CHECK(paths.count("third_party/toml++/toml.hpp") == 1);
  for (const auto& path : paths) {
    CHECK(path.find("cmdatl/cli/") == std::string::npos);
    CHECK(path.find("cmdatl/strategy/") == std::string::npos);
    CHECK(path.find("atls/") == std::string::npos);
  }
  // A file's bytes come back whole.
  for (const auto& file : cmdatl::DRIVER_FILES) {
    if (std::string(file.path_) == "cmdatl/core/runs.hpp") {
      std::string text;
      for (std::size_t k = 0; k < file.count_; ++k) {
        text.append(file.chunks_[k], file.sizes_[k]);
      }
      CHECK(text == slurp(std::filesystem::path(CMDATL_SOURCE_DIR) / "include" / "cmdatl" / "core" / "runs.hpp"));
    }
  }
}

TEST_CASE("the table's run command: arguments, codes and the schema version") {
  const cmdatl::Table table(cmdatl::command_list());
  const auto* run = table.resolve({"run"}).command_;
  REQUIRE(run != nullptr);
  REQUIRE(run->options_.size() == 2);
  CHECK(run->options_[0].name_ == "resume");
  CHECK(run->options_[1].name_ == "wait-open-orders");
  REQUIRE(run->args_.size() == 2);
  CHECK(run->args_[0].name_ == "TARGET");
  CHECK(run->args_[0].required_);
  CHECK(!run->args_[0].variadic_);
  CHECK(run->args_[1].name_ == "SETTING");
  CHECK(!run->args_[1].required_);
  CHECK(run->args_[1].variadic_);
  CHECK(cmdatl::usage(*run).rfind("TARGET [SETTING...]", 0) == 0);
  CHECK(run->may_send_);
  CHECK(static_cast<bool>(run->run_config_));
  // The old subcommands are gone: each word is now run's TARGET.
  for (const auto* gone : {"start", "status", "log", "stop"}) {
    const auto* found = table.resolve({"run", gone}).command_;
    REQUIRE(found != nullptr);
    CHECK(found->path_ == std::vector<std::string>{"run"});
  }
  std::set<std::string> catalog;
  for (const auto& entry : cmdatl::error_catalog()) {
    catalog.insert(entry.code_);
  }
  for (const auto& code : cmdatl::RUN_CODES) {
    INFO(code);
    CHECK(catalog.count(code) == 1);
    CHECK(std::find(run->errors_.begin(), run->errors_.end(), code) != run->errors_.end());
  }
  CHECK(cmdatl::check_table(table).empty());
  CHECK(cmdatl::SCHEMA_VERSION == 30);
}

// --- Processes, against the real atlc and algotradelib ---

namespace {

/** @brief The real atlc and the library prefix, or nothing. */
std::optional<std::pair<std::string, std::string>> run_equipment() {
  const auto atlc = cmdatl::variable("CMDATL_TEST_ATLC");
  const auto prefix = cmdatl::variable("CMDATL_TEST_PREFIX");
  if (!atlc || !prefix) {
    return std::nullopt;
  }
  return std::make_pair(*atlc, *prefix);
}

/**
 * @brief Daily bars of 005930, date-only rows (atlc stamps them at 00:00 UTC): a walk with a sharp dip every 23 days,
 *   so the mean-reversion starter trades.
 * @param days How many weekdays from 2024-01-02.
 * @param extra_symbols Other symbols in the file, each with the same bars, to make the file larger.
 * @return The CSV.
 */
std::string dip_bars(int days, int extra_symbols = 0) {
  std::string out = "symbol,date,open,high,low,close,volume\n";
  long day = 19724; // 2024-01-02
  long close = 78000;
  std::vector<std::string> rows;
  for (int k = 0, made = 0; made < days; ++day) {
    const long weekday = (day + 3) % 7;
    if (weekday >= 5) {
      continue;
    }
    const long open = close;
    long step = ((k * 37) % 7 - 3) * 100;
    if (k % 23 == 20) {
      step = -5000;
    }
    if (k % 23 == 21 || k % 23 == 22) {
      step = 2500;
    }
    close = std::max(1000L, open + step);
    long y = 0;
    long m = 0;
    long d = 0;
    {
      long z = day + 719468;
      const long era = z / 146097;
      const long doe = z - era * 146097;
      const long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
      const long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
      const long mp = (5 * doy + 2) / 153;
      d = doy - (153 * mp + 2) / 5 + 1;
      m = mp < 10 ? mp + 3 : mp - 9;
      y = yoe + era * 400 + (m <= 2 ? 1 : 0);
    }
    char date[64];
    std::snprintf(date, sizeof date, "%04ld-%02ld-%02ld", y, m, d);
    char row[160];
    std::snprintf(
      row, sizeof row, ",%s,%ld,%ld,%ld,%ld,100000\n", date, open, std::max(open, close) + 300,
      std::min(open, close) - 300, close
    );
    out += std::string("005930") + row;
    for (int s = 0; s < extra_symbols; ++s) {
      char symbol[16];
      std::snprintf(symbol, sizeof symbol, "9%05d", s);
      out += symbol + std::string(row);
    }
    ++k;
    ++made;
  }
  return out;
}

/** @brief The program, the specs and the build cache every process case shares, so the driver is built once. */
struct Shared {
  /** @brief Where they live. */
  ScratchDir dir_;

  Shared() {
    spit(
      dir_.path() / "dip.atls", slurp(std::filesystem::path(CMDATL_SOURCE_DIR) / "templates" / "mean-reversion.atls")
    );
    spit(dir_.path() / "bars.csv", dip_bars(160));
    spit(dir_.path() / "long.csv", dip_bars(500));
    spit(dir_.path() / "wide.csv", dip_bars(400, 600));
    for (
      const auto& [name, data] :
      std::vector<std::pair<std::string, std::string>>{{"dip", "bars.csv"}, {"long", "long.csv"}, {"wide", "wide.csv"}}
    ) {
      spit(
        dir_.path() / (name + ".toml"),
        "strategy = \"dip.atls\"\n\n[bars]\nsource = \"csv\"\nfile = \"" + data +
          "\"\nsymbol_column = \"symbol\"\ntime = \"date\"\ntime_format = \"iso\"\n\n[instruments]\nstock = \"005930\"\n\n"
          "[replay]\ncash = 100000000\ncommission = 0.0005\nmarket = \"kr\"\n\n[orders]\ntype = \"limit\"\noffset = 0.01\n"
      );
    }
    std::filesystem::create_directories(dir_.path() / "cache");
  }

  /**
   * @brief A spec's path.
   * @param name `dip`, `long` or `wide`.
   * @return The path.
   */
  std::string spec(const std::string& name) const {
    return (dir_.path() / (name + ".toml")).string();
  }
};

/**
 * @brief The shared fixture, made once per test process.
 * @return It.
 */
Shared& shared() {
  static Shared s;
  return s;
}

/** @brief The operator's file for the process cases: 005930 allowed with room for every order of the dip data. */
ConfigParts run_operator() {
  ConfigParts parts;
  parts.limits_ =
    "symbols = [\"005930\"]\n"
    "position = { \"005930\" = 100000 }\n"
    "order_value = 100000000000\n"
    "daily_orders = 1000\n";
  return parts;
}

/** @brief Points cmdatl at the real atlc, the build at the library prefix and the shared cache, for a case's length. */
class RunEquipped {
public:
  /**
   * @brief Sets the variables.
   * @param atlc atlc's path.
   * @param prefix The library prefix.
   */
  RunEquipped(const std::string& atlc, const std::string& prefix)
  : atlc_("CMDATL_ATLC", atlc),
    prefix_("CMAKE_PREFIX_PATH", prefix),
    cache_("XDG_CACHE_HOME", (shared().dir_.path() / "cache").string()) {}

private:
  ScopedVariable atlc_;
  ScopedVariable prefix_;
  ScopedVariable cache_;
};

/** @brief What a `run` process wrote and how it ended. */
struct RunProcess {
  /** @brief Its exit. */
  int exit_{-1};
  /** @brief Its pid. */
  pid_t pid_{0};
  /** @brief The events, in order. */
  std::vector<json::object> events_;
  /** @brief The last line: the run's reply, or cmdatl's own refusal. */
  json::object reply_;
  /** @brief stdout, whole. */
  std::string out_;
  /** @brief stderr. */
  std::string err_;
};

/**
 * @brief Runs `cmdatl --json run ARGS...` as a process to its end.
 * @param args The arguments after `run`.
 * @param seconds How long it may take.
 * @return What it wrote.
 */
RunProcess run_process(const std::vector<std::string>& args, int seconds = 600) {
  std::vector<std::string> line{"--json", "run"};
  line.insert(line.end(), args.begin(), args.end());
  Spawned cmdatl(line);
  RunProcess ran;
  ran.pid_ = cmdatl.pid();
  const int status = cmdatl.wait(seconds);
  ran.out_ = cmdatl.out();
  ran.err_ = cmdatl.err();
  INFO(ran.out_ << ran.err_);
  REQUIRE(WIFEXITED(status));
  ran.exit_ = WEXITSTATUS(status);
  const auto lines = lines_of(ran.out_);
  REQUIRE(!lines.empty());
  for (std::size_t k = 0; k + 1 < lines.size(); ++k) {
    auto event = json::parse(lines[k]).as_object();
    REQUIRE(event.contains("event"));
    ran.events_.push_back(std::move(event));
  }
  ran.reply_ = json::parse(lines.back()).as_object();
  REQUIRE(!ran.reply_.contains("event"));
  return ran;
}

/**
 * @brief A run's error code, or empty.
 * @param ran The run.
 * @return The code.
 */
std::string run_code(const RunProcess& ran) {
  const auto* error = ran.reply_.if_contains("error");
  return error == nullptr ? std::string() : std::string(error->as_object().at("code").as_string());
}

/**
 * @brief A run's fills from its events, as `date,side,quantity,price`.
 * @param ran The run.
 * @return The fills.
 */
std::vector<std::string> run_fills(const RunProcess& ran) {
  std::vector<std::string> out;
  for (const auto& event : ran.events_) {
    if (event.at("event").as_string() == "filled") {
      out.push_back(
        std::string(event.at("at").as_string()).substr(0, 10) + "," + std::string(event.at("side").as_string()) + "," +
        std::string(event.at("quantity").as_string()) + "," + std::string(event.at("price").as_string())
      );
    }
  }
  return out;
}

/**
 * @brief A backtest's fills from atlc's fills file, as `date,side,quantity,price`.
 * @param path The fills file.
 * @return The fills.
 */
std::vector<std::string> backtest_fills(const std::filesystem::path& path) {
  std::vector<std::string> out;
  const auto lines = lines_of(slurp(path));
  for (std::size_t k = 1; k < lines.size(); ++k) {
    std::vector<std::string> cells;
    std::size_t start = 0;
    while (true) {
      const auto comma = lines[k].find(',', start);
      cells.push_back(lines[k].substr(start, comma == std::string::npos ? std::string::npos : comma - start));
      if (comma == std::string::npos) {
        break;
      }
      start = comma + 1;
    }
    REQUIRE(cells.size() >= 5);
    out.push_back(cells[0].substr(0, 10) + "," + cells[2] + "," + cells[3] + "," + cells[4]);
  }
  return out;
}

} // namespace

TEST_CASE(
  "run trades as strategy backtest does on the same spec, fill for fill, as the process it was started as",
  "[acceptance][runs]"
) {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const PaperFixture fixture(run_operator());
  const RunEquipped equipped(equipment->first, equipment->second);
  fixture.arm();
  const auto fills = shared().dir_.path() / "fills.csv";
  const auto backtest = fixture.json({"strategy", "backtest", shared().spec("dip"), "--fills", fills.string()});
  REQUIRE(backtest.exit_ == 0);
  const auto expected = backtest_fills(fills);
  // The conditions that make equality expected, asserted before comparing: bars that trade, every limit inside the
  // collar and the operator's caps (the spec's offset is 1 %, the collar 5 %, the cap 100,000 shares), enough cash.
  REQUIRE(expected.size() >= 6);
  const auto ran = run_process({shared().spec("dip")});
  INFO(ran.out_);
  INFO(ran.err_);
  REQUIRE(ran.exit_ == 0);
  CHECK(ran.reply_.at("result").as_string() == "ended");
  CHECK(ran.reply_.at("outcome").as_string() == "clean");
  CHECK(ran.reply_.at("executions").as_int64() == static_cast<std::int64_t>(expected.size()));
  CHECK(run_fills(ran) == expected);
  CHECK(
    reply_of(backtest.out_).at("report").as_object().at("executions").as_int64() ==
    static_cast<std::int64_t>(expected.size())
  );
  // cmdatl became the driver: the start line's pid is the process the caller started.
  REQUIRE(!ran.events_.empty());
  CHECK(ran.events_.front().at("event").as_string() == "start");
  CHECK(ran.events_.front().at("pid").as_int64() == static_cast<std::int64_t>(ran.pid_));
  CHECK(ran.events_.back().at("event").as_string() == "end");
  // The run's own shape, as its progress names it.
  const std::string said = "cmdatl: building the run's driver for Dip in ";
  const auto at = ran.err_.find(said);
  REQUIRE(at != std::string::npos);
  const std::filesystem::path shape = ran.err_.substr(at + said.size(), ran.err_.find('\n', at) - at - said.size());
  // The driver's include closure, from the compiler's own dependency files: no CLI11, nothing of cmdatl's cli/ or strategy/ (the layout check's driver row, seen in the real build).
  // Only `<source>.o.d`: on Linux the linker also writes `link.d`, which lists libraries.
  std::size_t read = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(shape / "build")) {
    if (entry.is_regular_file() && entry.path().extension() == ".d" && entry.path().stem().extension() == ".o") {
      const auto deps = slurp(entry.path());
      ++read;
      CHECK(deps.find("/CLI/") == std::string::npos);
      CHECK(deps.find("cmdatl/cli/") == std::string::npos);
      CHECK(deps.find("cmdatl/strategy/") == std::string::npos);
      CHECK(deps.find("cmdatl/driver/run.hpp") != std::string::npos);
      CHECK(deps.find("cmdatl/replay/replay.hpp") != std::string::npos);
      CHECK(deps.find("atls/run.hpp") == std::string::npos);
      CHECK(deps.find("atls/args.hpp") == std::string::npos);
    }
  }
  CHECK(read >= 1);
}

TEST_CASE("run builds a program with its run spec's header and trades as its backtest does", "[acceptance][runs]") {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const PaperFixture fixture(run_operator());
  const RunEquipped equipped(equipment->first, equipment->second);
  fixture.arm();
  const auto dir = fixture.dir() / "extern";
  std::filesystem::copy(
    std::filesystem::path(CMDATL_SOURCE_DIR) / "tests" / "fixtures" / "extern", dir,
    std::filesystem::copy_options::recursive
  );
  spit(dir / "bars.csv", dip_bars(160));
  // A measure in the header: the backtest reports it, and the run computes none and trades as before.
  const auto user = dir / "include" / "user.hpp";
  spit(
    user,
    slurp(user) +
      "\n#include <algotradelib/backtest>\n\ninline double one(const algotradelib::backtest::MeasureInput&) {\n"
      "  return 1;\n}\n"
  );
  const auto spec = (dir / "mean-gap.toml").string();
  spit(
    spec,
    "strategy = \"mean-gap.atls\"\nheader = \"include/user.hpp\"\nmeasures = [\"one\"]\n\n[bars]\nsource = \"csv\"\nfile = \"bars.csv\"\n"
    "symbol_column = \"symbol\"\ntime = \"date\"\ntime_format = \"iso\"\n\n[instruments]\nstock = \"005930\"\n\n"
    "[replay]\ncash = 100000000\ncommission = 0.0005\nmarket = \"kr\"\n\n[orders]\ntype = \"limit\"\noffset = 0.01\n"
  );
  const auto fills = dir / "fills.csv";
  const auto backtest = fixture.json({"strategy", "backtest", spec, "--fills", fills.string()});
  REQUIRE(backtest.exit_ == 0);
  CHECK(reply_of(backtest.out_).at("report").at("measures").at("one").to_number<double>() == 1);
  // Without the header, the build fails, and the reply leads with the compiler's message naming what to add.
  auto bare = slurp(spec);
  bare.erase(bare.find("header = "), bare.find("\n\n[bars]") - bare.find("header = ") + 1);
  spit(dir / "bare.toml", bare);
  const auto failed = fixture.json({"strategy", "backtest", (dir / "bare.toml").string()});
  CHECK(code_of(failed.out_) == "build.failed");
  const std::string message(reply_of(failed.out_).at("error").as_object().at("message").as_string());
  CHECK(message.find("atls::user::mean_of is not defined") != std::string::npos);
  CHECK(message.find("the run spec's header key") != std::string::npos);
  const auto expected = backtest_fills(fills);
  REQUIRE(expected.size() >= 2);
  const auto ran = run_process({spec});
  INFO(ran.out_);
  INFO(ran.err_);
  REQUIRE(ran.exit_ == 0);
  CHECK(ran.reply_.at("result").as_string() == "ended");
  CHECK(ran.reply_.at("outcome").as_string() == "clean");
  CHECK(run_fills(ran) == expected);
}

TEST_CASE(
  "run takes a program with a run spec that names none, and keeps the operator's limits", "[acceptance][runs]"
) {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const PaperFixture fixture(run_operator());
  const RunEquipped equipped(equipment->first, equipment->second);
  fixture.arm();
  // dip.toml without its `strategy` line: a spec any single-instrument program could share.
  const auto dip = slurp(shared().spec("dip"));
  const auto settings = dip.substr(dip.find('\n') + 1);
  const auto spec = (shared().dir_.path() / "shared.toml").string();
  spit(spec, settings);
  const auto program = (shared().dir_.path() / "dip.atls").string();
  const auto backtest = fixture.json({"strategy", "backtest", program, spec});
  INFO(backtest.out_);
  REQUIRE(backtest.exit_ == 0);
  CHECK(reply_of(backtest.out_).at("spec").as_string() == spec);
  CHECK(reply_of(backtest.out_).at("program").as_string() == program);
  const auto ran = run_process({spec, program});
  INFO(ran.out_);
  INFO(ran.err_);
  REQUIRE(ran.exit_ == 0);
  CHECK(ran.reply_.at("executions") == reply_of(backtest.out_).at("report").as_object().at("executions"));
  CHECK(ran.err_.find("cmdatl: starting a run of " + program + " with " + spec) != std::string::npos);
  // A shared spec's [instruments] and [orders] meet the operator's limits as a spec naming its program does.
  const auto replaced = [&settings](const std::string& from, const std::string& to) {
    auto text = settings;
    text.replace(text.find(from), from.size(), to);
    return text;
  };
  const auto other = (shared().dir_.path() / "other-symbol.toml").string();
  spit(other, replaced("stock = \"005930\"", "stock = \"000660\""));
  const auto symbol = run_process({program, other});
  CHECK(symbol.exit_ == 3);
  CHECK(run_code(symbol) == "refused.symbol_not_allowed");
  const auto market = (shared().dir_.path() / "market-orders.toml").string();
  spit(market, replaced("type = \"limit\"\noffset = 0.01\n", "type = \"market\"\n"));
  const auto orders = run_process({program, market});
  CHECK(orders.exit_ == 3);
  CHECK(run_code(orders) == "refused.order_type");
}

TEST_CASE("two runs started at once on one account build the program once and trade apart", "[acceptance][runs]") {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const PaperFixture fixture(run_operator());
  const RunEquipped equipped(equipment->first, equipment->second);
  // A cache of this case's own, so both meet an unbuilt shape and one waits on the other's lock.
  const ScratchDir cache;
  const ScopedVariable own_cache("XDG_CACHE_HOME", cache.path().string());
  fixture.arm();
  Spawned first({"--json", "run", shared().spec("dip")});
  Spawned second({"--json", "run", shared().spec("dip")});
  const int a = first.wait(600);
  const int b = second.wait(600);
  INFO(first.out() << first.err());
  INFO(second.out() << second.err());
  REQUIRE(WIFEXITED(a));
  REQUIRE(WIFEXITED(b));
  CHECK(WEXITSTATUS(a) == 0);
  CHECK(WEXITSTATUS(b) == 0);
  const auto one = json::parse(lines_of(first.out()).back()).as_object();
  const auto two = json::parse(lines_of(second.out()).back()).as_object();
  CHECK(one.at("run") != two.at("run"));
  CHECK(one.at("executions") == two.at("executions"));
  CHECK(one.at("closing_equity") == two.at("closing_equity"));
  std::size_t shapes = 0;
  for (const auto& entry : std::filesystem::directory_iterator(cache.path() / "cmdatl" / "drivers")) {
    shapes += entry.is_directory() ? 1 : 0;
  }
  CHECK(shapes == 1);
}

TEST_CASE("run gives its own refusals before anything is built", "[acceptance][runs]") {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  {
    // The default limits allow 005930; the armed file is not there.
    const PaperFixture fixture;
    const RunEquipped equipped(equipment->first, equipment->second);
    const auto unarmed = run_process({shared().spec("dip")});
    CHECK(unarmed.exit_ == 3);
    CHECK(run_code(unarmed) == "refused.not_armed");
    CHECK(!unarmed.reply_.at("error").as_object().at("retry").as_bool());
    const auto runs_dir = fixture.dir() / "state" / "cmdatl" / "runs" / "mock-mock-paper-0001";
    CHECK((!std::filesystem::exists(runs_dir) || std::filesystem::is_empty(runs_dir)));
  }
  {
    auto parts = run_operator();
    parts.limits_ = "symbols = [\"000660\"]\nposition = { \"000660\" = 10 }\norder_value = 1000000\ndaily_orders = 3\n";
    const PaperFixture fixture(parts);
    const RunEquipped equipped(equipment->first, equipment->second);
    fixture.arm();
    const auto other = run_process({shared().spec("dip")});
    CHECK(other.exit_ == 3);
    CHECK(run_code(other) == "refused.symbol_not_allowed");
  }
  {
    // A program with session handlers: run gives the driver's own refusal before anything is built, whatever the
    // settings say, from a spec, with a setting, or with the program as the target. The account is not armed, so the refusal
    // is shown to come before the operator's checks; the case's own cache shows that nothing was built.
    const PaperFixture fixture(run_operator());
    const RunEquipped equipped(equipment->first, equipment->second);
    const ScratchDir cache;
    const ScopedVariable own_cache("XDG_CACHE_HOME", cache.path().string());
    spit(fixture.dir() / "legs.atls", "universe {}\non_open {\n  target(10);\n}\non_close {\n  target(0);\n}\n");
    spit(fixture.dir() / "bars.csv", dip_bars(60));
    const std::string spec =
      "strategy = \"legs.atls\"\n\n[bars]\nsource = \"csv\"\nfile = \"bars.csv\"\nsymbol_column = \"symbol\"\n"
      "time = \"date\"\ntime_format = \"iso\"\n\n[instruments]\nstock = \"005930\"\n\n[replay]\nmarket = \"kr\"\n";
    const std::string orders = "\n[orders]\ntype = \"limit\"\noffset = 0.01\n";
    const auto legs_refused = [](const RunProcess& ran) {
      INFO(ran.out_);
      CHECK(ran.exit_ == 5);
      CHECK(run_code(ran) == "program.live_unsupported");
      CHECK(ran.reply_.at("unsupported").as_string() == "session");
      CHECK(ran.reply_.at("error").as_object().at("message").as_string() == cmdatl::SESSION_UNSUPPORTED);
      CHECK(ran.reply_.at("error").as_object().at("next").as_string() == cmdatl::SESSION_UNSUPPORTED_NEXT);
    };
    spit(fixture.dir() / "legs.toml", spec + orders);
    legs_refused(run_process({(fixture.dir() / "legs.toml").string()}));
    legs_refused(run_process({(fixture.dir() / "legs.toml").string(), "bars.open_point=true"}));
    legs_refused(run_process({(fixture.dir() / "legs.atls").string(), "replay.market=kr"}));
    const auto runs_dir = fixture.dir() / "state" / "cmdatl" / "runs" / "mock-mock-paper-0001";
    CHECK((!std::filesystem::exists(runs_dir) || std::filesystem::is_empty(runs_dir)));
    CHECK(!std::filesystem::exists(cache.path() / "cmdatl" / "drivers"));
    // A market-price rule prices a backtest's fills; a run's orders fill at the market.
    spit(fixture.dir() / "plain.atls", "on_bar {\n  target(10);\n}\n");
    spit(fixture.dir() / "rule.hpp", "#pragma once\n");
    spit(
      fixture.dir() / "plain.toml",
      "strategy = \"plain.atls\"\n" + spec.substr(spec.find('\n')) +
        "fill_header = \"rule.hpp\"\nfill_function = \"decision_close\"\n" + orders
    );
    const auto plain = run_process({(fixture.dir() / "plain.toml").string()});
    INFO(plain.out_);
    CHECK(plain.exit_ == 2);
    CHECK(run_code(plain) == "spec.invalid");
    const auto plain_message = std::string(plain.reply_.at("error").as_object().at("message").as_string());
    // Refused at the spec (a rule with limit orders) or by the run (a rule at all): either names the rule.
    CHECK(plain_message.find("rule") != std::string::npos);
    // So is the library's rule, named on the command line: refused by the check the run's driver repeats.
    spit(fixture.dir() / "preset.toml", "strategy = \"plain.atls\"\n" + spec.substr(spec.find('\n')));
    const auto preset = run_process({(fixture.dir() / "preset.toml").string(), "replay.fill=decision-close"});
    INFO(preset.out_);
    CHECK(preset.exit_ == 2);
    CHECK(run_code(preset) == "spec.invalid");
    CHECK(preset.reply_.at("key").as_string() == "replay.fill");
    // A program reading flow: refused before anything is built, the mock having no signed trade feed.
    spit(
      fixture.dir() / "flow.atls",
      "series {\n  real lead = buy_volume - sell_volume;\n}\non_bar {\n  if (lead > 0) {\n    target(10);\n  }\n}\n"
    );
    spit(fixture.dir() / "flow.toml", "strategy = \"flow.atls\"\n" + spec.substr(spec.find('\n')) + orders);
    const auto flow = run_process({(fixture.dir() / "flow.toml").string()});
    INFO(flow.out_);
    CHECK(flow.exit_ == 2);
    CHECK(run_code(flow) == "spec.invalid");
    CHECK(flow.reply_.at("key").as_string() == "build.trade_stream");
    CHECK(!std::filesystem::exists(cache.path() / "cmdatl" / "drivers"));
  }
}

TEST_CASE(
  "cmdatl run becomes its driver: SIGINT withdraws a resting order, and a SIGHUP ignored when it started stays ignored",
  "[acceptance][runs]"
) {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const PaperFixture fixture(run_operator());
  const RunEquipped equipped(equipment->first, equipment->second);
  fixture.arm();
  // A driver with the test barrier, held at each step while an order rests (its own shape: CXXFLAGS is in the key).
  const ScopedVariable hooks("CXXFLAGS", "-DCMDATL_RUN_TEST_HOOKS");
  const auto barrier = fixture.dir() / "barrier";
  const ScopedVariable held("CMDATL_TEST_BARRIER", barrier.string());
  const ScopedVariable on_order("CMDATL_TEST_BARRIER_ON_ORDER", "1");
  // Waits for the first resting order; a build can take minutes.
  const auto until_placed = [](Spawned& cmdatl) {
    while (true) {
      const auto line = cmdatl.line(false, 600);
      REQUIRE(line);
      if (line->find("\"event\":\"placed\"") != std::string::npos) {
        return;
      }
    }
  };
  {
    spit(barrier, "");
    Spawned cmdatl({"--json", "run", shared().spec("dip")});
    until_placed(cmdatl);
    cmdatl.signal(SIGINT);
    std::filesystem::remove(barrier);
    const int status = cmdatl.wait(120);
    INFO(cmdatl.out() << cmdatl.err());
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
    // Nothing the run started keeps its output open.
    CHECK(cmdatl.stdout_ended());
    const auto reply = json::parse(lines_of(cmdatl.out()).back()).as_object();
    CHECK(reply.at("stopped").as_string() == "signal");
    CHECK(reply.at("outcome").as_string() == "clean");
    CHECK(reply.at("owed_at_end").as_array().empty());
    CHECK(cmdatl.out().find("\"event\":\"canceled\"") != std::string::npos);
  }
  {
    // As under nohup: SIGHUP ignored when cmdatl starts. The run takes no notice and ends at the end of its data.
    struct sigaction ignored{};
    ignored.sa_handler = SIG_IGN;
    sigemptyset(&ignored.sa_mask);
    struct sigaction before{};
    REQUIRE(::sigaction(SIGHUP, &ignored, &before) == 0);
    spit(barrier, "");
    Spawned cmdatl({"--json", "run", shared().spec("dip")});
    ::sigaction(SIGHUP, &before, nullptr);
    until_placed(cmdatl);
    cmdatl.signal(SIGHUP);
    std::filesystem::remove(barrier);
    const int status = cmdatl.wait(120);
    INFO(cmdatl.out() << cmdatl.err());
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
    const auto reply = json::parse(lines_of(cmdatl.out()).back()).as_object();
    CHECK(reply.at("stopped").as_string() == "end");
    CHECK(reply.at("executions").as_int64() > 0);
  }
}

TEST_CASE("a driver is built against the package it names and no other", "[acceptance][runs]") {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const ScratchDir work;
  // Two installations of the library, each a whole prefix, and a toolchain file that makes the second reachable: a
  // build that fell back to any package CMake could find would succeed against it.
  const auto a = work.path() / "a";
  const auto b = work.path() / "b";
  std::filesystem::copy(equipment->second, a, std::filesystem::copy_options::recursive);
  std::filesystem::copy(equipment->second, b, std::filesystem::copy_options::recursive);
  const auto package_a = (a / "lib" / "cmake" / "algotradelib").string();
  const auto package_b = (b / "lib" / "cmake" / "algotradelib").string();
  spit(work.path() / "toolchain.cmake", "list(APPEND CMAKE_PREFIX_PATH \"" + b.string() + "\")\n");
  const ScopedVariable cache("XDG_CACHE_HOME", (work.path() / "cache").string());
  const ScopedVariable toolchain("CMAKE_TOOLCHAIN_FILE", (work.path() / "toolchain.cmake").string());
  const auto program = (shared().dir_.path() / "dip.atls").string();
  const auto quiet = [](const std::string&) {};
  const auto request = [&](const std::string& package) {
    return build::Request{equipment->first, "test", program, "Dip", "incremental", package};
  };
  const auto used_package = [](const std::filesystem::path& shape) {
    std::string text;
    REQUIRE(build::read_file(shape / "build" / "CMakeCache.txt", text));
    return build::real_path(build::cache_value(text, "algotradelib_DIR").value_or(""));
  };
  for (const auto* name : {"run-a", "run-b"}) {
    std::filesystem::create_directories(work.path() / name);
  }
  // Two packages sharing one cache: two shapes, each built against its own.
  REQUIRE(!build::build_driver(request(package_a), work.path() / "run-a", quiet));
  REQUIRE(!build::build_driver(request(package_b), work.path() / "run-b", quiet));
  CHECK(std::filesystem::exists(work.path() / "run-a" / "driver"));
  CHECK(std::filesystem::exists(work.path() / "run-b" / "driver"));
  std::map<std::string, std::filesystem::path> shapes;
  for (const auto& entry : std::filesystem::directory_iterator(work.path() / "cache" / "cmdatl" / "drivers")) {
    if (entry.is_directory()) {
      shapes[used_package(entry.path())] = entry.path();
    }
  }
  REQUIRE(shapes.size() == 2);
  CHECK(shapes.count(build::real_path(package_a)) == 1);
  CHECK(shapes.count(build::real_path(package_b)) == 1);
}

TEST_CASE(
  "the strategy guide's session runs as written from a starter and its TOML block to a run", "[acceptance][runs]"
) {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const auto guide = slurp(std::filesystem::path(CMDATL_SOURCE_DIR) / "skills" / "cmdatl-strategy" / "SKILL.md");
  // The walkthrough this case checks, line for line: a changed walkthrough changes this case in the same commit.
  const std::vector<std::string> expected{
    "cmdatl strategy new dip --template mean-reversion",
    "cmdatl strategy reference builtins",
    "atlc check dip.atls",
    "cmdatl strategy backtest dip.toml params.lookback=30",
    "cmdatl run dip.toml",
  };
  REQUIRE(block_after(guide, "## A session", "```sh") == expected);
  const auto block = block_after(guide, "## Runs", "```toml");
  REQUIRE(!block.empty());
  const PaperFixture fixture(run_operator());
  const RunEquipped equipped(equipment->first, equipment->second);
  fixture.arm();
  ScratchDir work;
  const InDir here(work.path());

  const auto made = fixture.json({"strategy", "new", "dip", "--template", "mean-reversion"});
  REQUIRE(made.exit_ == 0);
  CHECK(std::filesystem::exists("dip.atls"));
  auto spec = slurp("dip.toml");
  // The starter places market orders and names no market: a run refuses it until the guide's block replaces its
  // last three tables.
  CHECK(spec.find("type = \"market\"") != std::string::npos);
  CHECK(spec.find("market = ") == std::string::npos);
  const auto reference = fixture.json({"strategy", "reference", "builtins"});
  CHECK(reference.exit_ == 0);
  CHECK(reply_of(reference.out_).at("text").as_string().find("roll_zscore(") != std::string::npos);
  const auto checked = cmdatl::run_child({equipment->first, "check", "dip.atls"}, [](const std::string&) {});
  CHECK(checked.kind_ == cmdatl::ChildResult::Kind::FINISHED);
  CHECK(checked.code_ == 0);
  spit("bars.csv", dip_bars(160));
  const auto refused = run_process({"dip.toml"});
  INFO(refused.out_);
  CHECK(refused.exit_ == 2);
  CHECK(run_code(refused) == "spec.invalid");
  CHECK(refused.reply_.at("key").as_string() == "replay.market");
  const auto tables = spec.find("[instruments]");
  REQUIRE(tables != std::string::npos);
  REQUIRE(spec.find("[replay]") > tables);
  REQUIRE(spec.find("[orders]") > spec.find("[replay]"));
  spec.erase(tables);
  for (const auto& line : block) {
    spec += line + "\n";
  }
  spit("dip.toml", spec);

  const auto backtest = fixture.json({"strategy", "backtest", "dip.toml", "params.lookback=30"});
  INFO(backtest.err_);
  REQUIRE(backtest.exit_ == 0);
  const auto backtested = reply_of(backtest.out_);
  const auto& report = backtested.at("report").as_object();
  const std::vector<std::string> keys{
    "total_return", "sharpe_annualized", "max_drawdown", "executions", "commission_paid", "tax_paid"
  };
  for (const auto& key : keys) {
    CHECK(report.contains(key));
  }

  const auto account_before = fixture.json({"account"}).out_;
  const auto orders_before = fixture.json({"order", "list"}).out_;
  const auto ran = run_process({"dip.toml"});
  INFO(ran.out_);
  INFO(ran.err_);
  REQUIRE(ran.exit_ == 0);
  CHECK(ran.reply_.at("result").as_string() == "ended");
  for (const auto* key : {"executions", "commission_paid", "closing_equity", "holdings_at_end", "refused"}) {
    CHECK(ran.reply_.contains(key));
  }
  CHECK(ran.reply_.at("executions").as_int64() > 0);
  CHECK(!ran.events_.empty());
  // The mock account's commands never see the run's market.
  CHECK(fixture.json({"account"}).out_ == account_before);
  CHECK(fixture.json({"order", "list"}).out_ == orders_before);
}

TEST_CASE("the README's quick start runs on the example mock account and its run spec", "[acceptance][runs]") {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const RunEquipped equipped(equipment->first, equipment->second);
  // The README's lines this case runs, as the README has them.
  const auto readme = slurp(std::filesystem::path(CMDATL_SOURCE_DIR) / "README.md");
  const std::vector<std::string> lines{
    "cmdatl order plan AAA --target 10 --limit 102 #", "cmdatl run examples/run.toml #"
  };
  for (const auto& line : lines) {
    INFO(line);
    CHECK(readme.find("\n" + line) != std::string::npos);
  }
  // A copy of the examples, as a clone holds them, with the account's state in the copy's own directory.
  const ScratchDir dir;
  std::filesystem::copy(
    std::filesystem::path(CMDATL_SOURCE_DIR) / "examples", dir.path() / "examples",
    std::filesystem::copy_options::recursive
  );
  // Without what a reader of the README may have written beside the example account in the source tree.
  std::vector<std::filesystem::path> written;
  for (const auto& entry : std::filesystem::directory_iterator(dir.path() / "examples")) {
    const auto name = entry.path().filename().string();
    if (name.rfind("mock.", 0) == 0 && name != "mock.toml") {
      written.push_back(entry.path());
    }
  }
  for (const auto& path : written) {
    std::filesystem::remove_all(path);
  }
  const ScopedVariable config("CMDATL_CONFIG", (dir.path() / "examples" / "mock.toml").string());
  const ScopedVariable state("XDG_STATE_HOME", (dir.path() / "state").string());
  const InDir here(dir.path());
  const auto ask = [](std::vector<std::string> args) {
    args.insert(args.begin(), "--json");
    return run(args);
  };
  // The bars are read when the account opens, not when the operator's file is.
  const auto status = ask({"status"});
  INFO(status.out_ << status.err_);
  REQUIRE(status.exit_ == 0);
  CHECK(reply_of(status.out_).at("phase").as_string() == "open");
  CHECK(reply_of(status.out_).at("armed").as_bool() == false);
  spit(dir.path() / "examples" / "mock.armed", "");
  const auto plan = ask({"order", "plan", "AAA", "--target", "10", "--limit", "102"});
  INFO(plan.out_ << plan.err_);
  REQUIRE(plan.exit_ == 0);
  const auto placed = ask({"order", "place", std::string(reply_of(plan.out_).at("plan_id").as_string())});
  INFO(placed.out_ << placed.err_);
  REQUIRE(placed.exit_ == 0);
  CHECK(reply_of(placed.out_).at("reason").as_string() == "placed");
  // Placed during the 3rd's session, the order fills against the 4th's bar, at its limit, at that bar's close.
  const auto advanced = ask({"clock", "advance", "--to", "2024-01-04T15:30"});
  INFO(advanced.out_ << advanced.err_);
  REQUIRE(advanced.exit_ == 0);
  const auto events = reply_of(advanced.out_).at("events").as_array();
  REQUIRE(events.size() == 1);
  CHECK(events.at(0).as_object().at("kind").as_string() == "filled");
  CHECK(events.at(0).as_object().at("price").as_string() == "102");
  CHECK(events.at(0).as_object().at("at").as_string() == "2024-01-04T15:30:00+09:00");
  const auto reconciled = ask({"order", "reconcile", "AAA"});
  INFO(reconciled.out_ << reconciled.err_);
  REQUIRE(reconciled.exit_ == 0);
  CHECK(reply_of(reconciled.out_).at("reason").as_string() == "clean");
  CHECK(reply_of(ask({"account"}).out_).at("cash").as_string() == "998980");
  // The run spec run accepts: it ends clean, every order placed is filled, none is refused, and it trades as the
  // backtest of the same program and bars does (10 executions).
  const auto ran = run_process({"examples/run.toml"});
  INFO(ran.out_ << ran.err_);
  REQUIRE(ran.exit_ == 0);
  CHECK(ran.reply_.at("outcome").as_string() == "clean");
  CHECK(ran.reply_.at("executions").as_int64() == 10);
  const auto& refused = ran.reply_.at("refused").as_object();
  CHECK(refused.at("boundary").as_int64() == 0);
  CHECK(refused.at("guard").as_int64() == 0);
  CHECK(refused.at("pricing").as_int64() == 0);
  std::size_t placed_events = 0;
  std::size_t filled_events = 0;
  for (const auto& event : ran.events_) {
    placed_events += event.at("event").as_string() == "placed" ? 1 : 0;
    filled_events += event.at("event").as_string() == "filled" ? 1 : 0;
  }
  CHECK(placed_events > 0);
  CHECK(filled_events == placed_events);
}
#endif

TEST_CASE("a run reads the program's data {} as its backtest does and keeps the rails", "[acceptance][runs]") {
  const auto equipment = run_equipment();
  if (!equipment) {
    SKIP("CMDATL_TEST_ATLC and CMDATL_TEST_PREFIX name no atlc and algotradelib prefix: the run cases did not run");
  }
  const auto write = [](const std::filesystem::path& dir) {
    spit(dir / "follow.atls", "data { real level; }\non_bar {\n  target(level);\n}\n");
    spit(dir / "bars.csv", dip_bars(60));
    // Known at midnight UTC of the 10th and 30th bar's dates, before those days' closes.
    std::vector<std::string> dates;
    std::istringstream lines(dip_bars(60));
    std::string line;
    std::getline(lines, line);
    while (std::getline(lines, line)) {
      const auto first = line.find(',');
      dates.push_back(line.substr(first + 1, line.find(',', first + 1) - first - 1));
    }
    spit(dir / "level.csv", "date,level\n" + dates[9] + ",1\n" + dates[29] + ",0\n");
    spit(
      dir / "follow.toml",
      "strategy = \"follow.atls\"\n\n[bars]\nsource = \"csv\"\nfile = \"bars.csv\"\nsymbol_column = \"symbol\"\n"
      "time = \"date\"\ntime_format = \"iso\"\n\n[data.level]\nfile = \"level.csv\"\ntime = \"date\"\ntime_format = \"iso\"\n\n"
      "[instruments]\nstock = \"005930\"\n\n[replay]\ncash = 100000000\nmarket = \"kr\"\n\n[orders]\ntype = \"limit\"\n"
      "offset = 0.01\n"
    );
  };
  {
    const PaperFixture fixture(run_operator());
    const RunEquipped equipped(equipment->first, equipment->second);
    fixture.arm();
    write(fixture.dir());
    const auto spec = (fixture.dir() / "follow.toml").string();
    const auto backtest = fixture.json({"strategy", "backtest", spec});
    INFO(backtest.out_);
    REQUIRE(backtest.exit_ == 0);
    const auto report = reply_of(backtest.out_).at("report").as_object();
    CHECK(report.at("records").as_int64() == 2);
    CHECK(report.at("executions").as_int64() == 2);
    const auto ran = run_process({spec});
    INFO(ran.out_);
    INFO(ran.err_);
    REQUIRE(ran.exit_ == 0);
    CHECK(ran.reply_.at("executions") == report.at("executions"));
  }
  {
    // Not armed: refused before anything is built, as any other run.
    const PaperFixture fixture(run_operator());
    const RunEquipped equipped(equipment->first, equipment->second);
    write(fixture.dir());
    const auto unarmed = run_process({(fixture.dir() / "follow.toml").string()});
    CHECK(unarmed.exit_ == 3);
    CHECK(run_code(unarmed) == "refused.not_armed");
  }
}
