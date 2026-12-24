// Run settings (`strategy/spec.hpp`): the file read by toml++, command-line settings typed by key, each key's rule,
// and the rules against the program's facts, ported from atlc's run-spec tests.

#include "./paper-support.hpp"
#include "./support.hpp"

#include <cmdatl/strategy/spec.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32)
using namespace support;
namespace sp = cmdatl::spec;

namespace {

/** @brief Where the in-memory specs say they are. */
const std::string FILE_PATH = "/specs/s.toml";

/** @brief A spec read from text: its checked entries, or its errors as a person reads them. */
struct Parsed {
  /** @brief The entries. */
  std::vector<sp::Entry> entries_;
  /** @brief The errors. */
  std::vector<std::string> errors_;
};

/**
 * @brief The errors as a person reads them.
 * @param errors The errors.
 * @return Their texts.
 */
std::vector<std::string> texts(const std::vector<sp::Error>& errors) {
  std::vector<std::string> out;
  for (const auto& e : errors) {
    out.push_back(e.text());
  }
  return out;
}

/**
 * @brief Reads a spec's text as `/specs/s.toml`.
 * @param src The text.
 * @return What was read.
 */
Parsed spec(const std::string& src) {
  const auto read = sp::read_text(src, FILE_PATH);
  return {read.entries_, texts(read.errors_)};
}

/**
 * @brief The one error a spec has.
 * @param src The text.
 * @return It.
 */
std::string one_error(const std::string& src) {
  const auto parsed = spec(src);
  INFO(src);
  REQUIRE(parsed.errors_.size() == 1);
  return parsed.errors_.front();
}

/**
 * @brief A spec's entry's value as the replay reads it.
 * @param parsed The spec.
 * @param key The key.
 * @return The value.
 */
std::string value_of(const Parsed& parsed, const std::string& key) {
  for (const auto& e : parsed.entries_) {
    if (e.key_ == key) {
      return e.value_.text();
    }
  }
  return "(none)";
}

/**
 * @brief Command-line settings, read and checked.
 * @param words The words.
 * @param errors Set to the errors.
 * @return The entries.
 */
std::vector<sp::Entry> cli(const std::vector<std::string>& words, std::vector<std::string>& errors) {
  std::vector<sp::Entry> out;
  for (const auto& word : words) {
    REQUIRE(sp::is_setting(word));
    sp::Entry e;
    if (auto error = sp::from_command_line(word, e)) {
      errors.push_back(error->text());
      continue;
    }
    if (auto error = sp::check(e)) {
      errors.push_back(error->text());
      continue;
    }
    out.push_back(std::move(e));
  }
  return out;
}

/**
 * @brief One command-line setting's error, or empty.
 * @param word The word.
 * @return The error.
 */
std::string cli_error(const std::string& word) {
  std::vector<std::string> errors;
  (void)cli({word}, errors);
  return errors.empty() ? std::string() : errors.front();
}

/**
 * @brief One command-line setting's value as the replay reads it.
 * @param word The word.
 * @return The value.
 */
std::string cli_value(const std::string& word) {
  std::vector<std::string> errors;
  const auto entries = cli({word}, errors);
  INFO(word << ": " << (errors.empty() ? "" : errors.front()));
  REQUIRE(entries.size() == 1);
  return entries.front().value_.text();
}

/**
 * @brief A single-instrument program with an int, a real and a bool parameter.
 * @return It.
 */
sp::Program single() {
  sp::Program p;
  p.mode_ = "single";
  p.params_ = {{"lookback", sp::ParamType::INT}, {"entry", sp::ParamType::REAL}, {"flag", sp::ParamType::BOOL}};
  return p;
}

/** @brief A resolved run, or its errors. */
struct Run {
  /** @brief The result. */
  sp::Resolved resolved_;
  /** @brief The errors. */
  std::vector<std::string> errors_;

  /**
   * @brief An argument's value.
   * @param key The key.
   * @return The value, or nothing.
   */
  std::optional<std::string> arg(const std::string& key) const {
    for (const auto& [k, v] : resolved_.args_) {
      if (k == key) {
        return v;
      }
    }
    return std::nullopt;
  }
};

/**
 * @brief Resolves layers against a program.
 * @param layers The layers.
 * @param program The program.
 * @return The run.
 */
Run resolve(const std::vector<std::vector<sp::Entry>>& layers, const sp::Program& program) {
  Run run;
  run.errors_ = texts(sp::resolve(layers, program, run.resolved_));
  return run;
}

/**
 * @brief Resolves a spec's text against a program.
 * @param src The text.
 * @param program The program.
 * @return The run.
 */
Run run(const std::string& src, const sp::Program& program) {
  const auto parsed = spec(src);
  INFO(src);
  REQUIRE(parsed.errors_.empty());
  return resolve({parsed.entries_}, program);
}

/** @brief A spec of wide tables with only the closes. */
const std::string WIDE_SPEC = "strategy = \"m.atls\"\n[bars]\nfile = \"closes.csv\"\n";

/**
 * @brief Whether a text holds another.
 * @param text The text.
 * @param part The other.
 * @return Whether it does.
 */
bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("the run-spec reference lists every key") {
  const auto doc = slurp(std::filesystem::path(CMDATL_SOURCE_DIR) / "docs" / "run-spec.md");
  REQUIRE(!doc.empty());
  for (const auto& key : sp::keys()) {
    INFO(key.name_);
    CHECK(has(doc, "`" + key.name_ + "`"));
  }
  CHECK(has(doc, "`instruments.NAME`"));
  CHECK(has(doc, "`params.NAME`"));
  CHECK(has(doc, "`build.algotradelib`"));
}

TEST_CASE("strategy reference run-spec serves cmdatl's own reference, which lists every key, without atlc") {
  const ScopedVariable none("CMDATL_ATLC", "/nonexistent/atlc");
  const auto ran = run({"--json", "strategy", "reference", "run-spec"});
  REQUIRE(ran.exit_ == 0);
  const std::string text(reply_of(ran.out_).at("text").as_string());
  CHECK(text == slurp(std::filesystem::path(CMDATL_SOURCE_DIR) / "docs" / "run-spec.md"));
  for (const auto& key : sp::keys()) {
    INFO(key.name_);
    CHECK(has(text, "`" + key.name_ + "`"));
  }
  // Another chapter still goes to atlc, which is not there.
  CHECK(code_of(run({"--json", "strategy", "reference", "builtins"}).out_) == "atlc.missing");
}

TEST_CASE("values are checked key by key, each error at its file and line") {
  const std::vector<std::pair<std::string, std::string>> cases{
    {"stratgy = \"m.atls\"", "unknown setting `stratgy`"},
    {"[bars]\nsorce = \"csv\"", "unknown setting `bars.sorce`"},
    {"[data]\nfile = \"bars.csv\"", "`data.file` moved to `bars.file`: [data] is now [bars]"},
    {"[data]\nopen_point = true", "`data.open_point` moved to `bars.open_point`"},
    {"[data.columns]\nopen = \"Open\"", "`data.columns.open` moved to `bars.columns.open`"},
    {"[build]\ncache = \"x\"",
      "unknown setting `build.cache` ([build] takes duckdb, indicators, order_stream, trade_stream and depth_stream)"},
    {"[orders]\nprice = \"last\"", "unknown setting `orders.price` ([orders] takes type and offset)"},
    {"[build]\nindicators = \"pairwise\"", "`build.indicators` is one of \"incremental\", \"naive\", \"exact\""},
    {"[build]\nalgotradelib = \"/opt/atl\"", "cmdatl builds against the algotradelib it was built with"},
    {"[output]\nfills = \"f.csv\"",
      "tables: [bars], [data.NAME], [instruments], [replay], [params], [orders], [build], [record]"},
    {"[run]\nid = \"r0123456789ab\"", "unknown setting `run.id`"},
    {"[params.x]\ny = 1", "unknown setting `params.x.y`"},
    {"[params]\nlookback = \"20\"", "is a number or a boolean"},
    {"[instruments]\ny = 5930", "`instruments.y` is a string, not 5930"},
    {"[replay]\ncash = 0", "`replay.cash` is a number above 0, not 0"},
    {"[replay]\ncash = \"1000\"", "a number above 0"},
    {"[replay]\ncommission = -0.1", "a number, 0 or more"},
    {"[replay]\nslippage_ticks = 1.5", "a whole number"},
    {"[replay]\nslippage_ticks = 2.0", "written as an integer"},
    {"[replay]\nshorts = \"yes\"", "`true` or `false`"},
    {"[bars]\nopen_point = \"yes\"", "`true` or `false`"},
    {"[replay]\nfrom = 20230230", "a date"},
    {"[replay]\nfrom = \"2023-13-01\"", "a date"},
    {"[replay]\nmarket = \"jp\"", "one of \"us\", \"kr\""},
    {"[replay]\nfill = \"legs\"", "one of \"next-open\", \"decision-close\", \"next-close\""},
    {"[replay]\nfill = \"open-prev-close\"", "one of \"next-open\", \"decision-close\", \"next-close\""},
    {"[bars]\nstore = \"kis/1d\"", "is not a store coordinate"},
    {"[bars]\nstore = \"kis/2x/005930\"", "the interval is a number and one of s, m"},
    {"[bars]\nstore = [\"a/1d/x\", 3]", "a string or a list of strings"},
    {"[bars]\nas_of = \"2026-10-01 25:00\"", "an instant"},
    {"[bars]\nas_of = \"가나다라마\"", "an instant"},
    {"[bars]\nas_of = \"2026-10-01T05:00+가:00\"", "an instant"},
    {"[bars]\ntimezone = \"Asia/Seoul\"", "a fixed offset"},
    {"[bars]\ninterval = \"05m\"", "a number and one of s, m, h, d, w, mo and y, such as 45m"},
    {"[bars]\nfiles = [\"a,b.csv\"]", "holds a comma"},
    {"[bars]\nsymbol = \"\"", "a non-empty string"},
    {"strategy = 3", "`strategy` is a string, not 3"},
  };
  for (const auto& [src, says] : cases) {
    const auto e = one_error(src);
    INFO(src << ": " << e);
    CHECK(has(e, says));
    CHECK(e.rfind(FILE_PATH + ":", 0) == 0);
  }
  // Every key's error, past one only the file's reading finds, in line order.
  const auto mixed = spec("[replay]\ncash = 0\nfrom = 2024-01-02\nshorts = \"yes\"\n");
  REQUIRE(mixed.errors_.size() == 3);
  CHECK(mixed.errors_[0].rfind(FILE_PATH + ":2: ", 0) == 0);
  CHECK(has(mixed.errors_[1], FILE_PATH + ":3: `replay.from`: write a date"));
  CHECK(mixed.errors_[2].rfind(FILE_PATH + ":4: ", 0) == 0);
  // Every key's error, not only the first, each at its line.
  const auto parsed = spec("strategy = \"m.atls\"\nfoo = 1\n[replay]\ncash = 0\nshorts = \"yes\"\n");
  REQUIRE(parsed.errors_.size() == 3);
  CHECK(parsed.errors_[0].rfind(FILE_PATH + ":2: ", 0) == 0);
  CHECK(parsed.errors_[1].rfind(FILE_PATH + ":4: `replay.cash` is a number above 0, not 0", 0) == 0);
  CHECK(parsed.errors_[2].rfind(FILE_PATH + ":5: ", 0) == 0);
}

TEST_CASE("decimals lose their exponent exactly and keep their text") {
  const std::vector<std::pair<std::string, std::string>> exact{
    {"1.5e-4", "0.00015"},
    {"1e5", "100000"},
    {"1E+2", "100"},
    {"0.00015", "0.00015"},
    {"100000", "100000"},
    {"1.50", "1.5"},
    {"12.5e1", "125"},
    {"-2.5e-1", "-0.25"},
    {"0e7", "0"},
    {"0.000", "0"},
    {"123456789012345678e-18", "0.123456789012345678"},
  };
  for (const auto& [text, plain] : exact) {
    INFO(text);
    CHECK(sp::plain_decimal(text) == std::optional<std::string>(plain));
  }
  for (const auto* text : {"1e19", "1234567890123456789", "1e-256", "1e9999999999999999999"}) {
    INFO(text);
    CHECK(!sp::plain_decimal(text));
  }
  const auto parsed = spec("strategy = \"m.atls\"\n[replay]\ncash = 1e5\ncommission = 1.5e-4\n");
  CHECK(value_of(parsed, "replay.cash") == "100000");
  CHECK(value_of(parsed, "replay.commission") == "0.00015");
  // Read from the file's text, wherever on its line the number sits.
  const auto placed = spec("strategy = \"m.atls\"\n[bars]\nsymbol = \"삼성전자\"; \n");
  CHECK(!placed.errors_.empty());
  const auto inline_table = spec("replay = { market = \"kr\", cash = 1_000_000.50, sell_tax = 0.002 }\n");
  REQUIRE(inline_table.errors_.empty());
  CHECK(value_of(inline_table, "replay.cash") == "1000000.5");
  CHECK(value_of(inline_table, "replay.sell_tax") == "0.002");
  const auto after_korean = spec(
    "bars = { symbol = \"삼성전자 우선주\", files = [\"가.csv\"] }\nreplay = { fill = \"next-open\", commission = 0.000_15 }\n"
  );
  REQUIRE(after_korean.errors_.empty());
  CHECK(value_of(after_korean, "replay.commission") == "0.00015");
  const auto non_ascii = spec("instruments = { y = \"한국\", x = \"é\" }; \n");
  CHECK(!non_ascii.errors_.empty());
  const auto korean_then_number = spec("p = { a = \"한국어 텍스트\", b = 1.25 }\n");
  REQUIRE(korean_then_number.errors_.size() == 2);
  CHECK(has(korean_then_number.errors_[1], "unknown setting `p.b`"));
  const auto tabbed = spec("[replay]\n\tcash\t=\t2.50\t# tabs\ncommission =\t1.5e-4\r\nsell_tax = 0.002\r\n");
  REQUIRE(tabbed.errors_.empty());
  CHECK(value_of(tabbed, "replay.cash") == "2.5");
  CHECK(value_of(tabbed, "replay.commission") == "0.00015");
  CHECK(value_of(tabbed, "replay.sell_tax") == "0.002");
  // After a byte-order mark, on the first line.
  const auto marked = spec("\xEF\xBB\xBFreplay.cash = 2.50\nreplay.commission = 0.001\n");
  REQUIRE(marked.errors_.empty());
  CHECK(value_of(marked, "replay.cash") == "2.5");
  const auto params = run(WIDE_SPEC + "[params]\nentry = 1.50\nlookback = +30\n", single());
  REQUIRE(params.errors_.empty());
  CHECK(params.arg("param.entry") == std::optional<std::string>("1.50"));
  CHECK(params.arg("param.lookback") == std::optional<std::string>("30"));
  const auto offset = run(WIDE_SPEC + "[orders]\ntype = \"limit\"\noffset = 0.000_1\n", single());
  CHECK(offset.resolved_.offset_ == "0.0001");
}

TEST_CASE("numbers that are not decimals are refused, as are dates and times written bare") {
  for (const auto* value : {"0x10", "0o17", "0b1", "inf", "+inf", "-inf", "nan", "+nan"}) {
    const auto e = one_error(std::string("[replay]\ncash = ") + value + "\n");
    INFO(value << ": " << e);
    CHECK(has(e, "write a decimal number"));
    CHECK(e.rfind(FILE_PATH + ":2: ", 0) == 0);
  }
  for (const auto* value : {"2024-01-02", "2024-01-02T09:00:00", "09:00:00", "2024-01-02T09:00:00+09:00"}) {
    const auto e = one_error(std::string("[replay]\nfrom = ") + value + "\n");
    INFO(value << ": " << e);
    CHECK(has(e, "write a date or a time as a string"));
  }
  // In an array too.
  CHECK(has(one_error("[bars]\nfiles = [\"a\", 0x10]\n"), "write a decimal number"));
}

TEST_CASE("decoded control characters are refused, with the advice for a Windows path") {
  for (
    const auto* src :
    {"[bars]\nfile = \"C:\\temp\\new.csv\"\n", "[bars]\nfile = \"a\\u0000b\"\n", "[bars]\nsymbol = \"A\\tB\"\n",
      "[bars]\nsymbol = \"A\\u007F\"\n", "[bars]\nsymbols = [\"A\", \"B\\n\"]\n"}
  ) {
    const auto e = one_error(src);
    INFO(src << ": " << e);
    CHECK(has(e, "holds a control character"));
    CHECK(has(e, "single quotes or with forward slashes"));
  }
  CHECK(spec("[bars]\nfile = 'C:\\temp\\new.csv'\n").errors_.empty());
  CHECK(has(cli_error(std::string("bars.symbol=A\x01")), "control character (U+0001)"));
  // A word on the command line need not be UTF-8; a setting must be, as run.json holds it.
  CHECK(has(cli_error("bars.file=/data/caf\xe9.csv"), "`bars.file` holds bytes that are not UTF-8"));
  CHECK(has(cli_error("bars.symbols=A\xc3"), "not UTF-8"));
  CHECK(has(cli_error("bars.symbol=\xed\xa0\x80"), "not UTF-8"));
  CHECK(has(cli_error("bars.symbol=\xc0\xaf"), "not UTF-8"));
  CHECK(cli_error("bars.symbol=caf\xc3\xa9 \xf0\x9f\x98\x80").empty());
  CHECK(sp::valid_utf8("\xe2\x82\xac\xf4\x8f\xbf\xbf"));
  CHECK(!sp::valid_utf8("\xf4\x90\x80\x80"));
  CHECK(!sp::valid_utf8("\x80"));
  CHECK(has(cli_error("bars.files=[\"a\\tb\"]"), "control character (U+0009)"));
}

TEST_CASE("toml++ refuses what TOML forbids: keys and tables twice, a value and a table, characters") {
  const std::vector<std::pair<std::string, std::size_t>> cases{
    {"a = 1\na = 2", 2},
    {"[bars]\nfile = \"x\"\n[bars]\n", 3},
    {"[bars]\ncolumns.open = \"o\"\n[bars.columns]\nopen = \"p\"", 3},
    {"bars = \"x\"\n[bars]\nfile = \"y\"", 2},
    {"a.b = 1\na.b.c = 2", 2},
    {"bars.file = \"x\"\n[bars]\nsymbol = \"A\"", 2},
    {"[bars]\nsymbol\xc2\xa0= \"A\"", 2},
    {"[bars]\nsymbol = \"A\x01\"", 2},
    {"a = 1 # \x7f", 1},
    {"a = 1\r", 1},
    {"a = 012", 1},
    {"a = 1__0", 1},
    {"a = 1.", 1},
    {"a = yes", 1},
    {"a = \"open", 1},
    {"a = [1,\n", 1},
  };
  for (const auto& [src, line] : cases) {
    const auto parsed = spec(src);
    INFO(src);
    REQUIRE(parsed.errors_.size() == 1);
    INFO(parsed.errors_.front());
    CHECK(parsed.errors_.front().rfind(FILE_PATH + ":" + std::to_string(line) + ": ", 0) == 0);
  }
  CHECK(has(one_error("[[a]]\nb = 1\n"), "arrays of tables"));
  CHECK(has(one_error("a = [true]\n"), "an array holds strings or numbers"));
  CHECK(has(one_error("a = [[1]]\n"), "an array holds strings or numbers"));
  CHECK(has(one_error("\"a.b\" = 1\n"), "keys are bare"));
  CHECK(has(one_error("\"\" = 1\n"), "keys are bare"));
  // A tab and a no-break space inside a string, CRLF line ends and comments.
  const auto spaced = spec(
    "[bars]\nsymbol = \"x\xc2\xa0y\"\t# a\xe3\x80\x80"
    "comment\r\nnames = 'n.csv'\n"
  );
  CHECK(spaced.errors_.empty());
  // Nesting is bounded before toml++ parses.
  CHECK(has(one_error("a = " + std::string(40, '[') + std::string(40, ']') + "\n"), "not TOML this version reads"));
  CHECK(has(one_error("a" + std::string(30, '.') + " = 1\n"), "not"));
}

TEST_CASE("values are normalized: paths against the spec's directory, lists, dates and counts") {
  const auto parsed = spec(
    "strategy = \"../m.atls\"\n[bars]\nfiles = [\"a.csv\", \"/abs/b.csv\"]\nstore = \"x/1d/y\"\n"
    "as_of = \"2026-10-01T05:00:00Z\"\n[replay]\nfrom = \"2020-01-02\"\nto = 20201231\nslippage_ticks = 2\n"
  );
  REQUIRE(parsed.errors_.empty());
  CHECK(value_of(parsed, "strategy") == "/specs/../m.atls");
  CHECK(value_of(parsed, "bars.files") == "/specs/a.csv,/abs/b.csv");
  CHECK(value_of(parsed, "bars.store") == "x/1d/y");
  CHECK(value_of(parsed, "replay.from") == "20200102");
  CHECK(value_of(parsed, "replay.to") == "20201231");
  CHECK(value_of(parsed, "replay.slippage_ticks") == "2");
  CHECK(sp::instant_text("2026-10-01"));
  CHECK(sp::instant_text("2026-10-01 05:00"));
  CHECK(sp::instant_text("2026-10-01T05:00:00+09:00"));
  CHECK(sp::instant_text("2026-11-07T14:46:59.102422Z"));
  CHECK(sp::instant_text("2026-11-07T14:46:59.1Z"));
  CHECK(!sp::instant_text("2026-11-07T14:46:59.1234567Z"));
  CHECK(!sp::instant_text("2026-11-07T14:46:59.Z"));
  CHECK(!sp::instant_text("2026-10-01T5:00"));
  CHECK(!sp::instant_text("2026/10/01"));
  CHECK(!sp::instant_text("2026-10-01T05:00+9"));
}

TEST_CASE("a spec file names its program or none, and an unreadable one is one error") {
  const ScratchDir dir;
  const auto path = (dir.path() / "s.toml").string();
  std::string program;
  // Without `strategy`, the program is left as it was: whether one is needed is the command's to decide.
  spit(path, "[replay]\ncash = 1\n");
  auto read = sp::read_file(path, program);
  CHECK(read.errors_.empty());
  CHECK(read.entries_.size() == 1);
  CHECK(program.empty());
  spit(path, "strategy = 3\n");
  CHECK(sp::read_file(path, program).errors_.size() == 1);
  spit(path, "strategy = 'm.atls'\n");
  read = sp::read_file(path, program);
  CHECK(read.errors_.empty());
  CHECK(program == (dir.path() / "m.atls").string());
  spit(path, "strategy = 'm.atls'\nfoo = 1\nbar = 2\n");
  CHECK(sp::read_file(path, program).errors_.size() == 2);
  read = sp::read_file((dir.path() / "none.toml").string(), program);
  REQUIRE(read.errors_.size() == 1);
  CHECK(read.errors_.front().code_ == "unreadable");
  CHECK(has(read.errors_.front().text(), "cannot read"));
  std::filesystem::create_directories(dir.path() / "d.toml");
  read = sp::read_file((dir.path() / "d.toml").string(), program);
  CHECK(read.errors_.front().code_ == "unreadable");
  spit(path, std::string(sp::MAX_SPEC_BYTES + 1, '#'));
  read = sp::read_file(path, program);
  CHECK(read.errors_.front().code_ == "unreadable");
}

TEST_CASE("command-line values are typed by their key, never read as TOML values") {
  CHECK(cli_value("instruments.stock=005930") == "005930");
  CHECK(cli_value("bars.symbol=true") == "true");
  CHECK(cli_value("bars.symbol=005930") == "005930");
  CHECK(cli_value("replay.cash=1e8") == "100000000");
  CHECK(cli_value("replay.cash=1_000.50") == "1000.5");
  CHECK(cli_value("replay.commission=1.5e-4") == "0.00015");
  CHECK(cli_value("replay.slippage_ticks=3") == "3");
  CHECK(cli_value("replay.shorts=true") == "true");
  CHECK(cli_value("replay.from=2020-01-02") == "20200102");
  CHECK(cli_value("replay.to=20201231") == "20201231");
  CHECK(cli_value("replay.market=kr") == "kr");
  CHECK(cli_value("bars.interval=1d") == "1d");
  CHECK(cli_value("bars.interval=45m") == "45m");
  CHECK(cli_value("bars.timezone=+09:00") == "+09:00");
  CHECK(cli_value("bars.as_of=2026-10-01T05:00Z") == "2026-10-01T05:00Z");
  CHECK(cli_value("bars.symbols=A") == "A");
  CHECK(cli_value("bars.symbols=[\"A\", \"B\"]") == "A,B");
  CHECK(cli_value("bars.store=[\"kis/1d/005930\"]") == "kis/1d/005930");
  CHECK(cli_value("orders.offset=0.002") == "0.002");
  CHECK(cli_value("params.lookback=30") == "30");
  CHECK(cli_value("params.flag=true") == "true");
  CHECK(has(cli_error("replay.cash=abc"), "`replay.cash` is a number above 0, not \"abc\""));
  CHECK(has(cli_error("replay.cash=0x10"), "a number above 0"));
  CHECK(has(cli_error("replay.cash=inf"), "a number above 0"));
  CHECK(has(cli_error("replay.slippage_ticks=1.5"), "a whole number"));
  CHECK(has(cli_error("replay.shorts=1"), "`true` or `false`"));
  CHECK(has(cli_error("replay.shorts=yes"), "`true` or `false`"));
  CHECK(has(cli_error("replay.from=2020-02-30"), "a date"));
  CHECK(has(cli_error("orders.offset=2e-3"), "without an exponent"));
  CHECK(has(cli_error("bars.symbols=[\"A\", 3]"), "an array holds strings"));
  CHECK(has(cli_error("bars.symbols=[\"A\""), "is not a TOML array of strings"));
  CHECK(has(cli_error("bars.file="), "a non-empty string"));
  CHECK(has(cli_error("params.lookback=ten"), "is a number or a boolean, not \"ten\""));
  CHECK(has(cli_error("strategy.x=1"), "unknown setting `strategy.x`"));
  CHECK(has(cli_error("output.fills=/tmp/f.csv"), "unknown setting `output.fills`"));
  CHECK(has(cli_error("output.equity=/tmp/e.csv"), "unknown setting `output.equity`"));
  CHECK(has(cli_error("run.id=r0123456789ab"), "unknown setting `run.id`"));
  CHECK(has(cli_error("build.algotradelib=/opt"), "cmdatl builds against the algotradelib it was built with"));
  CHECK(cli_error("replay.cash=1e8").empty());
  // A relative path is read against the working directory.
  const ScratchDir dir;
  const InDir here(dir.path());
  CHECK(cli_value("bars.file=bars.csv") == (dir.path() / "bars.csv").string());
  CHECK(cli_value("bars.files=[\"a.csv\", \"/b.csv\"]") == (dir.path() / "a.csv").string() + ",/b.csv");
}

TEST_CASE("parameters are checked against the program, from the file and the command line") {
  const auto p = single();
  const auto ok = run(WIDE_SPEC + "[params]\nlookback = 30\nentry = 1.50\nflag = true\n", p);
  REQUIRE(ok.errors_.empty());
  CHECK(ok.arg("param.lookback") == std::optional<std::string>("30"));
  CHECK(ok.arg("param.entry") == std::optional<std::string>("1.50"));
  CHECK(ok.arg("param.flag") == std::optional<std::string>("1"));
  const std::vector<std::pair<std::string, std::string>> cases{
    {"lokback = 3", "no parameter `lokback` (it has lookback, entry, flag)"},
    {"lookback = 2.5", "`lookback` is an int parameter"},
    {"lookback = 1e16", "`lookback` is an int parameter"},
    {"lookback = 3e1", "written as an integer"},
    {"lookback = 2.0000000000000001", "written as an integer"},
    {"lookback = true", "`lookback` is an int parameter"},
    {"entry = false", "`entry` is a real parameter"},
    {"flag = 1", "`flag` is a bool parameter"},
  };
  for (const auto& [params, says] : cases) {
    const auto r = run(WIDE_SPEC + "[params]\n" + params + "\n", p);
    INFO(params);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), says));
  }
  const auto file = spec(WIDE_SPEC);
  for (
    const auto& [word, says] : std::vector<std::pair<std::string, std::string>>{
      {"params.flag=1", "`flag` is a bool parameter"},
      {"params.lookback=2.5", "`lookback` is an int parameter"},
      {"params.nope=1", "the program has no parameter `nope`"},
    }
  ) {
    std::vector<std::string> errors;
    const auto line = cli({word}, errors);
    REQUIRE(errors.empty());
    const auto r = resolve({file.entries_, line}, p);
    INFO(word);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), says));
    CHECK(r.errors_.front().rfind("the command line: ", 0) == 0);
  }
  std::vector<std::string> errors;
  const auto line = cli({"params.lookback=+2", "params.entry=0.5", "params.flag=false"}, errors);
  const auto r = resolve({file.entries_, line}, p);
  REQUIRE(r.errors_.empty());
  CHECK(r.arg("param.lookback") == std::optional<std::string>("2"));
  CHECK(r.arg("param.entry") == std::optional<std::string>("0.5"));
  CHECK(r.arg("param.flag") == std::optional<std::string>("0"));
  sp::Program none;
  none.mode_ = "single";
  CHECK(has(run(WIDE_SPEC + "[params]\nx = 1\n", none).errors_.front(), "(it has none)"));
}

TEST_CASE("data keys belong to their source") {
  const auto p = single();
  const std::vector<std::pair<std::string, std::string>> cases{
    {"[bars]\nfile = \"c.csv\"\ncolumns.open = \"Open\"", "`bars.columns.open` applies to bars.source = \"csv\""},
    {"[bars]\nsource = \"csv\"\nfile = \"c.csv\"\nsymbol = \"A\"\nnames = \"n.csv\"",
      "`bars.names` applies to bars.source = \"wide\""},
    {"[bars]\nstore = \"a/1d/b\"\nstore_root = \"/s\"\nfile = \"c.csv\"",
      "`bars.file` applies to bars.source = \"wide\" or \"csv\""},
    {"[bars]\nsource = \"wide\"\nfile = \"c.csv\"\nstore = \"a/1d/b\"",
      "`bars.store` applies to bars.source = \"store\""},
    {"[bars]\nnames = \"n.csv\"", "give the closes"},
    {"[bars]\nfile = \"c.csv\"\nclose = \"c.csv\"", "name the same thing"},
    {"[bars]\nsource = \"csv\"", "give `bars.file` or `bars.files`"},
    {"[bars]\nsource = \"csv\"\nfile = \"c.csv\"", "give `bars.symbol`"},
    {"[bars]\nsource = \"csv\"\nfiles = [\"a\", \"b\"]\nsymbols = \"A\"", "2 files and bars.symbols 1 symbols"},
    {"[bars]\nsource = \"csv\"\nfile = \"c\"\nsymbol = \"A\"\nsymbol_column = \"s\"", "both name symbols"},
    {"[bars]\nsource = \"csv\"\nlayout = \"wide\"\nfile = \"c\"\nsymbol = \"A\"", "applies to bars.layout = \"long\""},
    {"[bars]\nstore = \"a/1d/b\"", "give `bars.store_root`"},
    {"[bars]\nsource = \"store\"\nstore_root = \"/s\"", "give `bars.store`"},
    {"[bars]\nfile = \"c\"\n[replay]\nfrom = 20200102\nto = 20200101", "replay.from is after replay.to"},
  };
  for (const auto& [src, says] : cases) {
    const auto r = run("strategy = \"m.atls\"\n" + src + "\n", p);
    INFO(src);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), says));
  }
  const auto store = run("strategy = \"m.atls\"\n[bars]\nstore = \"a/1d/b\"\nstore_root = \"/s\"\n", p);
  REQUIRE(store.errors_.empty());
  CHECK(store.resolved_.store_);
  CHECK(store.arg("bars.source") == std::optional<std::string>("store"));
  const auto csv =
    run("strategy = \"m.atls\"\n[bars]\nsource = \"csv\"\nfiles = [\"a\", \"b\"]\nsymbols = [\"A\", \"B\"]\n", p);
  REQUIRE(csv.errors_.empty());
  CHECK(csv.arg("bars.symbols") == std::optional<std::string>("A,B"));
}

TEST_CASE("a broker folder's history names the folder in the spec file, and runs no other C++ beside its login") {
  const auto p = single();
  const auto folder = [](const std::string& adapter, const std::string& more = "") {
    return "strategy = \"m.atls\"\n[bars]\nsource = \"vendor\"\ncount = 5\nstore_root = \"s\"\n" + adapter +
      "[replay]\nmarket = \"us\"\n" + more;
  };
  // The folder relative to the spec, as written: `..` is left for the system to resolve.
  const auto with = run(folder("adapter = \"../adapters/v\"\n"), p);
  REQUIRE(with.errors_.empty());
  CHECK(with.resolved_.fetch_source_ == "vendor");
  CHECK(with.resolved_.fetch_adapter_ == "/specs/../adapters/v");
  CHECK_FALSE(with.arg("bars.adapter"));
  CHECK(run(folder("adapter = \"/a/v\"\n"), p).resolved_.fetch_adapter_ == "/a/v");

  const std::vector<std::pair<std::string, std::string>> cases{
    {folder(""), "give `bars.adapter`"},
    {"strategy = \"m.atls\"\n[bars]\nfile = \"c.csv\"\nadapter = \"v\"\n",
      "`bars.adapter` applies to bars.source = a broker folder's name"},
  };
  for (const auto& [src, says] : cases) {
    INFO(src);
    const auto r = run(src, p);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), says));
  }
  // The folder is native code: named in the spec file, never on the command line.
  const auto parsed = spec(folder("adapter = \"v\"\n"));
  std::vector<std::string> errors;
  const auto line = cli({"bars.adapter=elsewhere"}, errors);
  REQUIRE(errors.empty());
  const auto r = resolve({parsed.entries_, line}, p);
  REQUIRE(r.errors_.size() == 1);
  CHECK(has(r.errors_.front(), "`bars.adapter` names C++ that cmdatl compiles and runs"));
  // A fetch takes a market-price rule and a DuckDB directory of the spec's own, as any backtest does.
  CHECK(run(folder("adapter = \"v\"\n", "fill_header = \"r.hpp\"\nfill_function = \"f\"\n"), p).errors_.empty());
  CHECK(run(folder("adapter = \"v\"\n", "[build]\nduckdb = \"duck\"\n"), p).resolved_.duckdb_ == "/specs/duck");
  const auto store =
    run("strategy = \"m.atls\"\n[bars]\nstore = \"a/1d/b\"\nstore_root = \"/s\"\n[build]\nduckdb = \"d\"\n", p);
  REQUIRE(store.errors_.empty());
  CHECK(store.resolved_.duckdb_ == "/specs/d");
}

TEST_CASE("a built-in broker's history takes its word and an interval it serves by count on KRX with no folder") {
  sp::Program session;
  session.mode_ = "universe";
  session.session_ = true;
  const auto p = single();
  const auto built_in = [](const std::string& source, const std::string& more = "") {
    return "strategy = \"m.atls\"\n[bars]\nsource = \"" + source + "\"\ncount = 5\nstore_root = \"/s\"\n" + more;
  };
  const std::vector<std::tuple<std::string, const sp::Program*, std::string>> cases{
    {built_in("toss", "interval = \"1w\"\n"), &p, "toss serves 1m, 1d"},
    {built_in("kis", "interval = \"1m\"\n"), &p, "which a fetch by count cannot page"},
    {built_in("kiwoom", "adapter = \"/a\"\n"), &p, "`bars.adapter` applies to bars.source = a broker folder's name"},
    {"strategy = \"m.atls\"\n[bars]\nsource = \"kis\"\nstore_root = \"/s\"\n", &p, "give `bars.count`"},
    {built_in("kis", "[replay]\nmarket = \"us\"\n"), &p, "quotes KRX shares in won"},
    {built_in("alpaca", "[replay]\nmarket = \"kr\"\n"), &p, "alpaca quotes US shares in dollars: \"us\""},
    {built_in("alpaca", "interval = \"1w\"\n"), &p, "alpaca serves 1m, 5m, 15m, 30m, 1h, 1d"},
    {built_in("upbit", "[replay]\nmarket = \"kr\"\n"), &p, "upbit quotes crypto in won: \"crypto\""},
    {built_in("upbit", "interval = \"1w\"\n"), &p, "upbit serves 1s, 1m, 3m, 5m, 10m, 15m, 30m, 1h, 4h, 1d"},
    {built_in("toss", "interval = \"1m\"\nopen_point = true\n"), &session, "intraday bars are replayed as they are"},
  };
  for (const auto& [src, program, says] : cases) {
    INFO(src);
    const auto r = run(src, *program);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), says));
  }
  // A session program on fetched minutes needs no open point, and the market is KRX's without being named.
  const auto minutes = run(built_in("toss", "interval = \"1m\"\n"), session);
  REQUIRE(minutes.errors_.empty());
  CHECK(minutes.resolved_.fetch_builtin_ == cmdatl::builtin::from_word("toss"));
  CHECK(minutes.arg("replay.market") == std::optional<std::string>("kr"));
  // Upbit's history is crypto's, in four-hour bars too.
  const auto crypto = run(built_in("upbit", "interval = \"4h\"\n"), p);
  REQUIRE(crypto.errors_.empty());
  CHECK(crypto.arg("replay.market") == std::optional<std::string>("crypto"));
  // An evaluation fetches as a backtest does.
  sp::Resolved evaluated;
  CHECK(sp::resolve({spec(built_in("kiwoom")).entries_}, p, evaluated, false, sp::Purpose::EVALUATE).empty());
}

TEST_CASE("a broker folder's options are flat, typed by its broker.toml on the command line, and reach it as JSON") {
  const auto p = single();
  const auto declared = [](const std::string& text) {
    std::vector<cmdatl::options::Declared> out;
    REQUIRE_FALSE(cmdatl::options::read_declared(toml::parse(std::string_view(text)), {"api_token"}, out));
    return out;
  };
  const auto five = declared(
    "[[options]]\nname = \"exchange\"\ntype = \"string\"\nrequired = true\nchoices = [\"US\", \"KO\"]\n"
    "[[options]]\nname = \"code\"\ntype = \"string\"\nrequired = false\n"
    "[[options]]\nname = \"history\"\ntype = \"integer\"\nrequired = false\n"
    "[[options]]\nname = \"rate\"\ntype = \"number\"\nrequired = false\n"
    "[[options]]\nname = \"live\"\ntype = \"boolean\"\nrequired = false\n"
  );
  // `adapter` on line 4; [bars.options] on line 9 and its keys from 10.
  const std::string base =
    "strategy = \"m.atls\"\n[bars]\nsource = \"vendor\"\nadapter = \"v\"\ncount = 5\nstore_root = \"s\"\n"
    "[replay]\nmarket = \"us\"\n[bars.options]\n";
  const auto options =
    [&](
      const std::string& lines, const std::vector<std::string>& words,
      const std::vector<cmdatl::options::Declared>& decls, std::string& text
    ) {
      const auto parsed = spec(base + lines);
      INFO(lines);
      REQUIRE(parsed.errors_.empty());
      std::vector<std::string> errors;
      const auto line = cli(words, errors);
      REQUIRE(errors.empty());
      const auto r = resolve({parsed.entries_, line}, p);
      REQUIRE(r.errors_.empty());
      CHECK_FALSE(r.arg("bars.options.exchange"));
      return texts(sp::fetch_options(r.resolved_, decls, text));
    };
  std::string text;
  // From the file, typed as written: an integer past a double's precision kept whole, a string of digits a string.
  const auto all = "exchange = \"US\"\ncode = \"005930\"\nhistory = 9007199254740993\nrate = 0.5\nlive = true\n";
  CHECK(options(all, {}, five, text).empty());
  CHECK(text == R"({"code":"005930","exchange":"US","history":9007199254740993,"live":true,"rate":5E-1})");
  // From the command line, typed by the declarations, in any order, winning over the file.
  const std::vector<std::string> words{
    "bars.options.live=false", "bars.options.code=005930", "bars.options.rate=2", "bars.options.history=-12",
    "bars.options.exchange=KO"
  };
  CHECK(options("exchange = \"US\"\n", words, five, text).empty());
  CHECK(text == R"({"code":"005930","exchange":"KO","history":-12,"live":false,"rate":2})");
  std::string reversed;
  CHECK(options("exchange = \"US\"\n", {words.rbegin(), words.rend()}, five, reversed).empty());
  CHECK(reversed == text);
  const auto one = declared("[[options]]\nname = \"exchange\"\ntype = \"string\"\nrequired = true\n");
  CHECK(options("exchange = \"a\\\"b\\\\c\"\n", {}, one, text).empty());
  CHECK(text == R"({"exchange":"a\"b\\c"})");
  CHECK(options("", {}, {}, text).empty());
  CHECK(text == "{}");

  // Each refused at its place, never with a login's text: undeclared (also when none is), of another type, outside the
  // choices, a command-line word that is not of its type, a required one missing.
  const std::vector<std::tuple<std::string, std::vector<std::string>, std::string>> refused{
    {"exchange = \"XX\"\n", {},
      "/specs/s.toml:10: `bars.options.exchange` is one of \"US\", \"KO\" (broker.toml), not \"XX\""},
    {"exchange = \"US\"\nhistory = 1.5\n", {},
      "/specs/s.toml:11: `bars.options.history` is an integer (broker.toml), not 1.5E0"},
    {"exchange = \"US\"\nhistory = \"12\"\n", {}, "`bars.options.history` is an integer (broker.toml), not \"12\""},
    {"exchange = \"US\"\ncode = 5930\n", {}, "`bars.options.code` is a string (broker.toml), not 5930"},
    {"exchange = \"US\"\nlive = 1\n", {}, "`bars.options.live` is true or false (broker.toml), not 1"},
    {"exchange = \"US\"\nhistory = true\n", {}, "`bars.options.history` is an integer (broker.toml), not true"},
    {"exchange = \"US\"\ncolour = \"red\"\n", {},
      "/specs/s.toml:11: `bars.options.colour` is not an option the broker folder's broker.toml declares (it declares exchange, code, history, rate, live)"},
    {"exchange = \"US\"\n", {"bars.options.history=1.0"},
      "the command line: `bars.options.history` is an integer (broker.toml), not \"1.0\""},
    {"exchange = \"US\"\n", {"bars.options.history=007"}, "is an integer (broker.toml), not \"007\""},
    {"exchange = \"US\"\n", {"bars.options.history=9223372036854775808"},
      "is an integer (broker.toml), not \"9223372036854775808\""},
    {"exchange = \"US\"\n", {"bars.options.rate=nan"}, "is a number (broker.toml), not \"nan\""},
    {"exchange = \"US\"\n", {"bars.options.rate=0x1p3"}, "is a number (broker.toml), not \"0x1p3\""},
    {"exchange = \"US\"\n", {"bars.options.live=yes"}, "is true or false (broker.toml), not \"yes\""},
    {"exchange = \"US\"\n", {"bars.options.exchange=XX"}, "the command line: `bars.options.exchange` is one of"},
    {"exchange = \"US\"\n", {"bars.options.colour=red"}, "the command line: `bars.options.colour` is not an option"},
    {"", {}, "/specs/s.toml:4: the broker folder vendor needs `bars.options.exchange` (required in its broker.toml)"},
  };
  for (const auto& [lines, line, says] : refused) {
    INFO(lines);
    const auto errors = options(lines, line, five, text);
    REQUIRE(errors.size() == 1);
    INFO(errors.front());
    CHECK(has(errors.front(), says));
  }
  // The options' JSON is a driver argument, bounded as the others are.
  const auto large = options("exchange = \"US\"\n", {"bars.options.code=" + std::string(4100, 'x')}, five, text);
  REQUIRE(large.size() == 1);
  CHECK(has(large.front(), "/specs/s.toml:4: the broker folder's options make more than 4096 bytes of JSON"));
  const auto none = options("exchange = \"US\"\n", {}, {}, text);
  REQUIRE(none.size() == 1);
  CHECK(has(none.front(), "(it declares none)"));

  // Flat scalars only, and only beside a broker folder's history.
  CHECK(has(one_error(base + "[bars.options.deep]\nx = 1\n"), "[bars.options] holds options"));
  CHECK(
    has(one_error(base + "list = [\"a\"]\n"), "`bars.options.list` is a string, a number or a boolean, not an array")
  );
  CHECK(has(one_error("[bars]\noptions = 5\n"), "[bars.options] holds options"));
  CHECK(has(cli_error("bars.options.a.b=1"), "[bars.options] holds options"));
  const auto wide = run(WIDE_SPEC + "[bars.options]\nexchange = \"US\"\n", p);
  REQUIRE(wide.errors_.size() == 1);
  CHECK(has(wide.errors_.front(), "`bars.options.exchange` applies to bars.source = a broker folder's name"));
  std::vector<std::string> errors;
  const auto beside = resolve({spec(WIDE_SPEC).entries_, cli({"bars.options.exchange=US"}, errors)}, p);
  REQUIRE(beside.errors_.size() == 1);
  CHECK(has(beside.errors_.front(), "the command line: `bars.options.exchange` applies to"));

  // A table in place of an option is refused, empty or not; an empty [bars.options] is kept, never lost: beside a folder
  // it gives no options (so a required one is missing), beside a built-in source or a broker's account it is refused.
  CHECK(has(one_error(base + "history = {}\n"), "`bars.options.history`: [bars.options] holds options"));
  CHECK(has(one_error(base + "[bars.options.typo]\n"), "`bars.options.typo`: [bars.options] holds options"));
  CHECK(has(cli_error("bars.options=x"), "[bars.options] holds options"));
  const auto required = options("", {}, five, text);
  REQUIRE(required.size() == 1);
  CHECK(has(required.front(), "needs `bars.options.exchange`"));
  const std::vector<std::string> empties{
    WIDE_SPEC + "[bars.options]\n", "strategy = \"m.atls\"\n[bars]\nfile = \"c.csv\"\noptions = {}\n"
  };
  for (const auto& empty : empties) {
    const auto r = run(empty, p);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), "/specs/s.toml:"));
    CHECK(has(r.errors_.front(), "`bars.options` applies to bars.source = a broker folder's name"));
  }
  sp::Resolved account;
  const auto on_account = texts(sp::resolve({spec("[bars.options]\n").entries_}, p, account, true));
  CHECK(std::any_of(on_account.begin(), on_account.end(), [](const std::string& e) {
    return has(e, "/specs/s.toml:1: `bars.options`: a run on a broker's account reads its bars from the broker");
  }));
  // But for its interval, which the run checks against what the broker serves; every other [bars] key stays refused.
  sp::Resolved minutes;
  CHECK(texts(sp::resolve({spec("[bars]\ninterval = \"1m\"\n").entries_}, p, minutes, true)).empty());
  CHECK(
    std::find(
      minutes.args_.begin(), minutes.args_.end(), std::make_pair(std::string("bars.interval"), std::string("1m"))
    ) != minutes.args_.end()
  );
  const auto beside_file =
    texts(sp::resolve({spec("[bars]\ninterval = \"1m\"\nfile = \"c.csv\"\n").entries_}, p, minutes, true));
  REQUIRE(beside_file.size() == 1);
  CHECK(has(beside_file.front(), "`bars.file`: a run on a broker's account reads its bars from the broker"));
  // The source is chosen after the command line is merged: an empty table follows it either way.
  const std::string switched =
    "strategy = \"m.atls\"\n[bars]\nsource = \"wide\"\nadapter = \"v\"\ncount = 5\nstore_root = \"s\"\n"
    "[replay]\nmarket = \"us\"\n[bars.options]\n";
  const auto to_folder = resolve({spec(switched).entries_, cli({"bars.source=vendor"}, errors)}, p);
  REQUIRE(to_folder.errors_.empty());
  CHECK(to_folder.resolved_.fetch_options_.empty());
  CHECK_FALSE(to_folder.arg("bars.options"));
  const auto to_csv =
    resolve({spec(base).entries_, cli({"bars.source=csv", "bars.file=c.csv", "bars.symbol=x"}, errors)}, p);
  CHECK(std::any_of(to_csv.errors_.begin(), to_csv.errors_.end(), [](const std::string& e) {
    return has(e, "`bars.options` applies to bars.source = a broker folder's name");
  }));
  CHECK(errors.empty());
}

TEST_CASE("open points match the program and the data") {
  sp::Program session;
  session.mode_ = "universe";
  session.session_ = true;
  const auto plain = single();
  const std::vector<std::tuple<std::string, const sp::Program*, std::string>> cases{
    {"[bars]\nfile = \"c\"\n[replay]\nmarket = \"kr\"", &session, "set bars.open_point = true"},
    {"[bars]\nfile = \"c\"\nopen = \"o\"\nhigh = \"h\"\nlow = \"l\"\nopen_point = true", &plain,
      "for a program with on_open or on_close"},
    {"[bars]\nfile = \"c\"\nopen = \"o\"\nhigh = \"h\"\nopen_point = true\n[replay]\nmarket = \"kr\"", &session,
      "needs `bars.low`"},
    {"[bars]\nsource = \"csv\"\nfile = \"c\"\nsymbol = \"A\"\ninterval = \"1h\"\nopen_point = true\n[replay]\nmarket = \"kr\"",
      &session, "intraday bars are replayed as they are"},
    {"[bars]\nstore = [\"a/1d/b\", \"a/1m/c\"]\nstore_root = \"/s\"\nopen_point = true\n[replay]\nmarket = \"kr\"",
      &session, "intraday bars are replayed as they are"},
    {"[bars]\nsource = \"csv\"\nfile = \"c\"\nsymbol = \"A\"\ninterval = \"1m\"", &session,
      "for Korean bars, set replay.market"},
    {"[bars]\nsource = \"csv\"\nfile = \"c\"\nsymbol = \"A\"\ninterval = \"1m\"\n[replay]\nmarket = \"us\"", &session,
      "daylight saving"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill = \"decision-close\"\nfill_header = \"r.hpp\"\nfill_function = \"f\"",
      &plain, "give one of the two"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill = \"decision-close\"\n[orders]\ntype = \"limit\"", &plain,
      "`replay.fill` = \"decision-close\" prices market orders"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill = \"next-close\"\nfill_header = \"r.hpp\"\nfill_function = \"f\"", &plain,
      "`replay.fill` = \"next-close\" and `replay.fill_header` both price market orders"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill = \"next-close\"\n[orders]\ntype = \"limit\"", &plain,
      "`replay.fill` = \"next-close\" prices market orders"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill_header = \"r.hpp\"", &plain, "give both `replay.fill_header`"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill_function = \"f\"", &plain, "give both `replay.fill_header`"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill_header = \"r.hpp\"\nfill_function = \"a-b\"", &plain,
      "give a C++ function's name"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill_header = \"r.hpp\"\nfill_function = \"1f\"", &plain,
      "give a C++ function's name"},
    {"[bars]\nfile = \"c\"\n[replay]\nfill_header = \"r.hpp\"\nfill_function = \"f\"\n[orders]\ntype = \"limit\"",
      &plain, "prices market orders"},
    {"[bars]\nfile = \"c\"\n[replay]\nmarket = \"kr\"\nprice_rule = \"us-equity\"", &plain,
      "is for replay.market = \"us\""},
  };
  for (const auto& [src, program, says] : cases) {
    const auto r = run("strategy = \"m.atls\"\n" + src + "\n", *program);
    INFO(src);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), says));
  }
}

TEST_CASE("a market-price rule is a build setting, never a driver argument") {
  const auto plain = single();
  const auto r =
    run(WIDE_SPEC + "[replay]\nfill_header = \"rules/close.hpp\"\nfill_function = \"rules::decision_close\"\n", plain);
  REQUIRE(r.errors_.empty());
  CHECK(r.resolved_.fill_function_ == "rules::decision_close");
  CHECK(std::filesystem::path(r.resolved_.fill_header_).is_absolute());
  CHECK(has(r.resolved_.fill_header_, "rules/close.hpp"));
  CHECK_FALSE(r.arg("replay.fill_header"));
  CHECK_FALSE(r.arg("replay.fill_function"));
  // replay.fill names the library's rule, a driver argument that builds nothing.
  const auto preset = run(WIDE_SPEC + "[replay]\nfill = \"decision-close\"\n", plain);
  REQUIRE(preset.errors_.empty());
  CHECK(preset.arg("replay.fill") == std::optional<std::string>("decision-close"));
  CHECK(preset.resolved_.fill_header_.empty());
  const auto next_close = run(WIDE_SPEC + "[replay]\nfill = \"next-close\"\n", plain);
  REQUIRE(next_close.errors_.empty());
  CHECK(next_close.arg("replay.fill") == std::optional<std::string>("next-close"));
  CHECK(next_close.resolved_.fill_header_.empty());
  // Stated as the default, it goes with a header rule.
  const auto stated =
    run(WIDE_SPEC + "[replay]\nfill = \"next-open\"\nfill_header = \"r.hpp\"\nfill_function = \"f\"\n", plain);
  CHECK(stated.errors_.empty());
}

TEST_CASE("a market-price rule comes from the spec file, not the command line") {
  const auto file = spec(WIDE_SPEC);
  std::vector<std::string> errors;
  const auto line = cli(
    {"replay.fill_header=r.hpp", "replay.fill_function=f", "build.trade_stream=true", "build.order_stream=true"}, errors
  );
  const auto r = resolve({file.entries_, line}, single());
  REQUIRE(r.errors_.size() == 4);
  CHECK(has(r.errors_.front(), "not on the command line"));
  CHECK(has(r.errors_[2], "`build.order_stream`"));
  CHECK(has(r.errors_.back(), "`build.trade_stream`"));
  // The order stream from the file: compiled in, never a driver argument; off by default.
  const auto plain = resolve({file.entries_}, single());
  const auto streamed = resolve({spec(WIDE_SPEC + "[build]\norder_stream = true\n").entries_}, single());
  REQUIRE(streamed.errors_.empty());
  CHECK(streamed.resolved_.order_stream_);
  CHECK(!plain.resolved_.order_stream_);
  CHECK(streamed.resolved_.args_ == plain.resolved_.args_);
  // The trade stream implies the order stream; undefined flow is the build's check, never a driver argument.
  const auto traded =
    resolve({spec(WIDE_SPEC + "[build]\ntrade_stream = true\n[replay]\nundefined_flow = true\n").entries_}, single());
  REQUIRE(traded.errors_.empty());
  CHECK(traded.resolved_.order_stream_);
  CHECK(traded.resolved_.trade_stream_);
  CHECK(traded.resolved_.undefined_flow_);
  CHECK(traded.resolved_.args_ == plain.resolved_.args_);
  // The depth stream and its record: the spec file's, the record only with the stream; undefined books reach the
  // driver, which decides for the compiled program.
  const auto depth_line =
    resolve({file.entries_, cli({"build.depth_stream=true", "record.depth=true"}, errors)}, single());
  REQUIRE(depth_line.errors_.size() == 2);
  CHECK(has(depth_line.errors_.front(), "`build.depth_stream`"));
  CHECK(has(depth_line.errors_.back(), "`record.depth`"));
  CHECK(has(depth_line.errors_.back(), "not on the command line"));
  const auto alone = resolve({spec(WIDE_SPEC + "[record]\ndepth = true\n").entries_}, single());
  REQUIRE(alone.errors_.size() == 1);
  CHECK(has(alone.errors_.front(), "set build.depth_stream = true too"));
  const auto keys =
    WIDE_SPEC + "[build]\ndepth_stream = true\n[record]\ndepth = true\n[replay]\nundefined_book = true\n";
  const auto depth = resolve({spec(keys).entries_}, single());
  REQUIRE(depth.errors_.empty());
  CHECK(depth.resolved_.depth_stream_);
  CHECK(depth.resolved_.record_depth_);
  CHECK(depth.resolved_.undefined_book_);
  CHECK(!depth.resolved_.order_stream_);
  CHECK(depth.arg("replay.undefined_book") == std::optional<std::string>("true"));
  CHECK(!depth.arg("record.depth"));
  CHECK(!plain.arg("replay.undefined_book"));
}

TEST_CASE("the program's header: read against the spec, a regular file the include can name, never a driver argument") {
  const ScratchDir dir;
  std::filesystem::create_directories(dir.path() / "include");
  spit(dir.path() / "include" / "user.hpp", "#pragma once\n");
  const auto file = (dir.path() / "s.toml").string();
  const auto resolved = [&file](const std::string& header) {
    const auto read = sp::read_text("strategy = \"m.atls\"\n" + header + "[bars]\nfile = \"closes.csv\"\n", file);
    INFO(header);
    REQUIRE(read.errors_.empty());
    return resolve({read.entries_}, single());
  };
  const auto plain = resolved("");
  REQUIRE(plain.errors_.empty());
  CHECK(plain.resolved_.header_.empty());
  // Relative to the spec's directory, absolute once read, and the driver's arguments are the same as without it.
  const auto with = resolved("header = \"include/user.hpp\"\n");
  REQUIRE(with.errors_.empty());
  CHECK(with.resolved_.header_ == (dir.path() / "include" / "user.hpp").string());
  CHECK(with.resolved_.args_ == plain.resolved_.args_);
  CHECK_FALSE(with.arg("header"));
  // Not a regular file: missing, or a directory; refused at its line.
  for (const auto* named : {"include/none.hpp", "include"}) {
    const auto r = resolved(std::string("header = \"") + named + "\"\n");
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), file + ":2"));
    CHECK(has(r.errors_.front(), "is not a regular file"));
  }
  // A regular file whose path the include cannot quote, or whose trigraph a compiler may read as `#` or `\`; a line
  // break is refused with any control character.
  for (const auto* name : {"a\"b.hpp", "a\\b.hpp", "good?\?=.hpp", "good?\?/.hpp"}) {
    spit(dir.path() / name, "#pragma once\n");
  }
  for (
    const auto* named :
    {"header = 'a\"b.hpp'\n", "header = 'a\\b.hpp'\n", "header = 'good?\?=.hpp'\n", "header = 'good?\?/.hpp'\n"}
  ) {
    const auto r = resolved(named);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), file + ":2"));
    CHECK(has(r.errors_.front(), "cannot be included"));
  }
  CHECK(has(one_error("header = \"a\\nb.hpp\""), "control character"));
  // Not a setting on the command line, as `strategy` is not: the word is read as a run spec, before atlc runs.
  CHECK_FALSE(sp::is_setting("header=include/user.hpp"));
  const ScopedVariable none("CMDATL_ATLC", "/nonexistent/atlc");
  const auto ran = run({"--json", "strategy", "backtest", "m.atls", "header=include/user.hpp"});
  CHECK(ran.exit_ == 2);
  CHECK(code_of(ran.out_) == "spec.invalid");
  CHECK(reply_of(ran.out_).at("errors").as_array().at(0).at("code").as_string() == "unreadable");
}

TEST_CASE("measures: C++ names in order, from the spec file only, never a driver argument") {
  const auto plain = run(WIDE_SPEC, single());
  const auto listed = run("measures = [\"calmar\", \"_hit2\"]\n" + WIDE_SPEC, single());
  REQUIRE(listed.errors_.empty());
  CHECK(listed.resolved_.measures_ == std::vector<std::string>{"calmar", "_hit2"});
  CHECK(listed.resolved_.args_ == plain.resolved_.args_);
  CHECK_FALSE(listed.arg("measures"));
  CHECK(run("measures = \"calmar\"\n" + WIDE_SPEC, single()).resolved_.measures_ == std::vector<std::string>{"calmar"});
  CHECK(plain.resolved_.measures_.empty());
  // Each refusal at the key's line.
  std::string many = "[";
  for (int k = 0; k < 65; ++k) {
    many += (k == 0 ? "\"m" : ", \"m") + std::to_string(k) + "\"";
  }
  const std::vector<std::pair<std::string, std::string>> cases{
    {"\"\"", "a string or a list of strings"},
    {"[]", "a string or a list of strings"},
    {"[\"1x\"]", "\"1x\" is not a C++ function's name"},
    {"\"a-b\"", "\"a-b\" is not a C++ function's name"},
    {"\"a::b\"", "\"a::b\" is not a C++ function's name"},
    {"\"caf\xc3\xa9\"", "is not a C++ function's name"},
    {"\"" + std::string(65, 'a') + "\"", "is not a C++ function's name"},
    {"\"cmdatl_x\"", "a name starting with cmdatl_ is cmdatl's own"},
    {many + "]", "at most 64 measures, not 65"},
    {"[\"a\", \"b\", \"a\"]", "\"a\" is named twice"},
    {"1", "a string or a list of strings"},
    {"{ a = \"b\" }", "unknown setting `measures.a`"},
  };
  for (const auto& [value, message] : cases) {
    const auto error = one_error("strategy = \"m.atls\"\nmeasures = " + value);
    INFO(value);
    CHECK(has(error, FILE_PATH + ":2"));
    CHECK(has(error, message));
  }
  CHECK(run("measures = \"" + std::string(64, 'a') + "\"\n" + WIDE_SPEC, single()).errors_.empty());
  // Not a setting on the command line: after a program the word is read as a run spec, as `header=` is.
  CHECK_FALSE(sp::is_setting("measures=calmar"));
  const ScopedVariable none("CMDATL_ATLC", "/nonexistent/atlc");
  const auto after_program = run({"--json", "strategy", "backtest", "m.atls", "measures=calmar"});
  CHECK(after_program.exit_ == 2);
  CHECK(code_of(after_program.out_) == "spec.invalid");
  CHECK(reply_of(after_program.out_).at("errors").as_array().at(0).at("code").as_string() == "unreadable");
  const ScratchDir dir;
  spit(dir.path() / "s.toml", WIDE_SPEC);
  const auto after_spec = run({"--json", "strategy", "backtest", (dir.path() / "s.toml").string(), "measures=calmar"});
  INFO(after_spec.out_);
  CHECK(after_spec.exit_ == 2);
  CHECK(code_of(after_spec.out_) == "usage.bad_value");
}

TEST_CASE("a program with session handlers takes intraday bars as they are, with its market stated") {
  sp::Program session;
  session.mode_ = "universe";
  session.session_ = true;
  const auto r = run(
    "strategy = \"m.atls\"\n[bars]\nsource = \"csv\"\nfile = \"c\"\nsymbol_column = \"s\"\ninterval = \"1m\"\n"
    "[replay]\nmarket = \"kr\"\n",
    session
  );
  CHECK(r.errors_.empty());
  // The market need not be stated: daily tables with open points, and a store whose source says kr, run as given.
  const auto daily = run(
    "strategy = \"m.atls\"\n[bars]\nfile = \"c\"\nopen = \"o\"\nhigh = \"h\"\nlow = \"l\"\nopen_point = true\n", session
  );
  CHECK(daily.errors_.empty());
  const auto store = run("strategy = \"m.atls\"\n[bars]\nstore = \"kis/1m/005930\"\nstore_root = \"/s\"\n", session);
  CHECK(store.errors_.empty());
}

TEST_CASE("instruments match the program") {
  sp::Program named;
  named.mode_ = "named";
  named.instruments_ = {"y", "x"};
  const auto ok = run(WIDE_SPEC + "[instruments]\ny = \"USO\"\nx = \"GLD\"\n", named);
  REQUIRE(ok.errors_.empty());
  CHECK(ok.arg("instrument.y") == std::optional<std::string>("USO"));
  const auto e = run(WIDE_SPEC + "[instruments]\ny = \"USO\"\nz = \"GLD\"\n", named).errors_;
  REQUIRE(e.size() == 2);
  CHECK(has(e[0], "map it to a symbol, `x = \"...\"`"));
  CHECK(has(e[1], "no instrument `z` (it names y, x)"));
  CHECK(has(run(WIDE_SPEC + "[instruments]\na = \"A\"\nb = \"B\"\n", single()).errors_.front(), "at most one"));
  sp::Program universe;
  universe.mode_ = "universe";
  CHECK(run(WIDE_SPEC + "[instruments]\na = \"A\"\nb = \"B\"\n", universe).errors_.empty());
  // From the command line, a code stays a string.
  const auto file = spec(WIDE_SPEC);
  std::vector<std::string> errors;
  const auto line = cli({"instruments.y=005930", "instruments.x=000660"}, errors);
  const auto r = resolve({file.entries_, line}, named);
  REQUIRE(r.errors_.empty());
  CHECK(r.arg("instrument.y") == std::optional<std::string>("005930"));
}

TEST_CASE("data values map to files checked against the program") {
  auto program = single();
  program.data_ = {"level"};
  const auto ok = run(WIDE_SPEC + "[data.level]\nfile = \"level.csv\"\ntime_format = \"yyyymmdd\"\n", program);
  REQUIRE(ok.errors_.empty());
  CHECK(ok.arg("data.level.time_format") == std::optional<std::string>("yyyymmdd"));
  REQUIRE(ok.arg("data.level.file"));
  CHECK(ok.arg("data.level.file")->back() != '/');
  // Unmapped, undeclared, and a program without data {}.
  CHECK(has(run(WIDE_SPEC, program).errors_.front(), "reads data `level`: map it to a file"));
  const auto other = run(WIDE_SPEC + "[data.level]\nfile = \"a.csv\"\n[data.vix]\nfile = \"b.csv\"\n", program).errors_;
  REQUIRE(other.size() == 1);
  CHECK(has(other[0], "no data `vix` (it reads level)"));
  CHECK(has(run(WIDE_SPEC + "[data.vix]\nfile = \"b.csv\"\n", single()).errors_.front(), "has no data {}"));
  // A wide file names its columns by symbol; a named program reads one value for the program.
  CHECK(has(
    run(WIDE_SPEC + "[data.level]\nfile = \"a.csv\"\nlayout = \"wide\"\ncolumn = \"v\"\n", program).errors_.front(),
    "remove `data.level.column`"
  ));
  sp::Program named;
  named.mode_ = "named";
  named.instruments_ = {"y", "x"};
  named.data_ = {"level"};
  CHECK(has(
    run(
      WIDE_SPEC + "[instruments]\ny = \"A\"\nx = \"B\"\n[data.level]\nfile = \"a.csv\"\nsymbol_column = \"s\"\n", named
    )
      .errors_.front(),
    "reads one value of `level` for the program"
  ));
  // Keys of the wrong shape or kind.
  CHECK(has(one_error("[data.level]\nlayout = \"tall\""), "one of \"long\", \"wide\""));
  CHECK(has(one_error("[data.level]\ntimezone = \"Asia/Seoul\""), "a fixed offset"));
  CHECK(has(one_error("[data.level]\nfiles = \"a.csv\""), "[data.NAME] takes file, layout"));
  CHECK(has(one_error("[data]\nsorce = \"csv\""), "unknown setting `data.sorce`"));
  // A data value named like an old bar key's last part is still a data value.
  auto file = single();
  file.data_ = {"file"};
  CHECK(run(WIDE_SPEC + "[data.file]\nfile = \"a.csv\"\n", file).errors_.empty());
}

TEST_CASE("atlc check --info's data names are read in order and an atlc without them reads as none") {
  const std::string base =
    "{\"atlc_info\":1,\"status\":\"ok\",\"atlc\":\"x\",\"diagnostics\":[],\"program\":{\"path\":\"/p/m.atls\","
    "\"struct\":\"M\",\"mode\":\"single\",\"instruments\":[],\"session\":false,\"params\":[]";
  const auto with = sp::read_info(
    base + ",\"data\":[{\"name\":\"b\",\"type\":\"real\"},{\"name\":\"a\",\"type\":\"real\"}]}}", "/p/m.atls"
  );
  REQUIRE(with);
  CHECK(with->program_.data_ == std::vector<std::string>{"b", "a"});
  const auto without = sp::read_info(base + "}}", "/p/m.atls");
  REQUIRE(without);
  CHECK(without->program_.data_.empty());
  CHECK(!without->program_.flow_);
  // `flow`, from an atlc that reports it: a boolean.
  const auto flow = sp::read_info(base + ",\"flow\":true}}", "/p/m.atls");
  REQUIRE(flow);
  CHECK(flow->program_.flow_);
  CHECK(!sp::read_info(base + ",\"flow\":1}}", "/p/m.atls"));
  CHECK(!sp::read_info(base + ",\"data\":[{\"name\":\"b\",\"type\":\"int\"}]}}", "/p/m.atls"));
  CHECK(!sp::read_info(base + ",\"data\":[{\"name\":\"a b\",\"type\":\"real\"}]}}", "/p/m.atls"));
}

TEST_CASE(
  "atlc check --info's measures are read in order, an atlc without them reads as none, and a bad one is refused"
) {
  const std::string base =
    "{\"atlc_info\":1,\"status\":\"ok\",\"atlc\":\"x\",\"diagnostics\":[],\"program\":{\"path\":\"/p/m.atls\","
    "\"struct\":\"M\",\"mode\":\"single\",\"instruments\":[],\"session\":false,\"params\":[]";
  const auto with = sp::read_info(
    base + ",\"measures\":[{\"name\":\"total\",\"type\":\"real\"},{\"name\":\"cmdatl_x\",\"type\":\"real\"}]}}",
    "/p/m.atls"
  );
  REQUIRE(with);
  CHECK(with->program_.measures_ == std::vector<std::string>{"total", "cmdatl_x"});
  const auto without = sp::read_info(base + "}}", "/p/m.atls");
  REQUIRE(without);
  CHECK(without->program_.measures_.empty());
  const auto none = sp::read_info(base + ",\"measures\":[]}}", "/p/m.atls");
  REQUIRE(none);
  CHECK(none->program_.measures_.empty());
  for (
    const auto& bad : std::vector<std::string>{
      "{}", "[1]", "[{\"name\":\"a\"}]", "[{\"name\":\"a\",\"type\":\"int\"}]", "[{\"name\":\"\",\"type\":\"real\"}]",
      "[{\"name\":\"a-b\",\"type\":\"real\"}]", "[{\"name\":\"a::b\",\"type\":\"real\"}]",
      "[{\"name\":\"1a\",\"type\":\"real\"}]", "[{\"name\":\"" + std::string(65, 'a') + "\",\"type\":\"real\"}]",
      "[{\"name\":\"a\",\"type\":\"real\"},{\"name\":\"a\",\"type\":\"real\"}]"
    }
  ) {
    INFO(bad);
    CHECK(!sp::read_info(base + ",\"measures\":" + bad + "}}", "/p/m.atls"));
  }
  const auto longest = "[{\"name\":\"" + std::string(64, 'a') + "\",\"type\":\"real\"}]";
  CHECK(sp::read_info(base + ",\"measures\":" + longest + "}}", "/p/m.atls"));
}

TEST_CASE("an evaluation names the program's measures before the spec's: an objective, walk-forward's, intervals") {
  auto program = single();
  program.measures_ = {"total"};
  const auto resolved = [&program](const std::string& src) {
    const auto parsed = spec(src);
    INFO(src);
    REQUIRE(parsed.errors_.empty());
    Run run;
    run.errors_ = texts(sp::resolve({parsed.entries_}, program, run.resolved_, false, sp::Purpose::EVALUATE));
    return run;
  };
  const auto chosen = resolved(WIDE_SPEC + "[evaluate]\nobjective = \"measures.total\"\n[grid]\nlookback = [1, 2]\n");
  CHECK(chosen.errors_.empty());
  CHECK(chosen.arg("evaluate.objective") == std::optional<std::string>("measures.total"));
  const auto other = resolved(
    "measures = [\"calmar\"]\n" + WIDE_SPEC + "[evaluate]\nobjective = \"measures.nope\"\n[grid]\nlookback = [1, 2]\n"
  );
  REQUIRE(other.errors_.size() == 1);
  CHECK(has(
    other.errors_.front(),
    "is one of total_return, sharpe_per_period, sharpe_annualized, sortino_per_period, max_drawdown, turnover, "
    "executions, measures.total, measures.calmar, not \"measures.nope\""
  ));
  CHECK(resolved(WIDE_SPEC + "[evaluate]\nobjective = \"turnover\"\n").errors_.empty());
  // Walk-forward chooses by a program's measure; bootstrap passes one to the driver, which checks the same list.
  const auto walk = resolved(
    WIDE_SPEC +
    "[evaluate]\nmethod = \"walk-forward\"\nobjective = \"measures.total\"\n[grid]\nlookback = [1, 2]\n"
    "[walk_forward]\ntrain = 252\ntest = 21\n"
  );
  CHECK(walk.errors_.empty());
  CHECK(walk.arg("evaluate.objective") == std::optional<std::string>("measures.total"));
  const auto boot = resolved(
    WIDE_SPEC + "[evaluate]\nmethod = \"bootstrap\"\n[bootstrap]\nblock = 5\nintervals = [\"measures.total\"]\n"
  );
  CHECK(boot.errors_.empty());
  CHECK(boot.arg("bootstrap.intervals") == std::optional<std::string>("measures.total"));
}

TEST_CASE("a run spec's measure named like one of the program's is refused at the key's line") {
  auto program = single();
  program.measures_ = {"total", "one"};
  const auto other = run("measures = [\"calmar\"]\n" + WIDE_SPEC, program);
  REQUIRE(other.errors_.empty());
  CHECK(other.resolved_.measures_ == std::vector<std::string>{"calmar"});
  for (const std::string value : {"[\"calmar\", \"one\"]", "\"one\""}) {
    INFO(value);
    const auto clash = run("measures = " + value + "\n" + WIDE_SPEC, program);
    REQUIRE(clash.errors_.size() == 1);
    CHECK(has(clash.errors_.front(), FILE_PATH + ":1"));
    CHECK(has(clash.errors_.front(), "`measures`: \"one\" is the program's own measure"));
  }
}

TEST_CASE("orders are checked on their text, across the file and the command line") {
  const auto p = single();
  const auto none = run(WIDE_SPEC, p);
  CHECK(none.resolved_.order_type_ == "market");
  CHECK(none.resolved_.offset_.empty());
  for (const auto& [k, v] : none.resolved_.args_) {
    CHECK(k.rfind("orders.", 0) != 0);
  }
  const auto limit = run(WIDE_SPEC + "[orders]\ntype = \"limit\"\n", p);
  CHECK(limit.resolved_.order_type_ == "limit");
  CHECK(limit.arg("orders.type") == std::optional<std::string>("limit"));
  CHECK(!limit.arg("orders.offset"));
  // Kept as written: the double nearest 0.299999999999999999 is 0.3, which the check never sees.
  for (const auto* offset : {"0", "0.0", "0.002", "0.000_1", "0.299999999999999999", "0.29"}) {
    const auto r = run(WIDE_SPEC + "[orders]\ntype = \"limit\"\noffset = " + offset + "\n", p);
    INFO(offset);
    REQUIRE(r.errors_.empty());
    std::string written = offset;
    written.erase(std::remove(written.begin(), written.end(), '_'), written.end());
    CHECK(r.arg("orders.offset") == std::optional<std::string>(written));
    CHECK(r.resolved_.offset_ == written);
  }
  const std::vector<std::pair<std::string, std::string>> refused{
    {"2e-3", "without an exponent"},
    {"2E-3", "without an exponent"},
    {"0.3", "at least 0 and below 0.3"},
    {"0.30", "at least 0 and below 0.3"},
    {"1", "at least 0 and below 0.3"},
    {"1.0", "at least 0 and below 0.3"},
    {"-0.001", "at least 0 and below 0.3"},
    {"0.2999999999999999999", "at most 18 fractional digits"},
    {"\"0.002\"", "a fraction"},
    {"true", "a fraction"},
  };
  for (const auto& [offset, says] : refused) {
    const auto parsed = spec(WIDE_SPEC + "[orders]\ntype = \"limit\"\noffset = " + offset + "\n");
    INFO(offset);
    REQUIRE(parsed.errors_.size() == 1);
    CHECK(has(parsed.errors_.front(), says));
    CHECK(parsed.errors_.front().rfind(FILE_PATH + ":6: `orders.offset` is ", 0) == 0);
  }
  for (const auto* orders : {"offset = 0.002", "type = \"market\"\noffset = 0"}) {
    const auto r = run(WIDE_SPEC + "[orders]\n" + orders + "\n", p);
    REQUIRE(r.errors_.size() == 1);
    CHECK(has(r.errors_.front(), "`orders.offset` prices a limit"));
  }
  CHECK(has(spec(WIDE_SPEC + "[orders]\ntype = \"stop\"\n").errors_.front(), "one of \"market\", \"limit\""));
  // The offset in the file, the order type on the command line, and the other way round.
  const auto offset_only = spec(WIDE_SPEC + "[orders]\noffset = 0.299999999999999999\n");
  REQUIRE(offset_only.errors_.empty());
  std::vector<std::string> errors;
  const auto typed = resolve({offset_only.entries_, cli({"orders.type=limit"}, errors)}, p);
  REQUIRE(typed.errors_.empty());
  CHECK(typed.resolved_.offset_ == "0.299999999999999999");
  const auto untyped = resolve({offset_only.entries_}, p);
  REQUIRE(untyped.errors_.size() == 1);
  CHECK(untyped.errors_.front().rfind(FILE_PATH + ":5: `orders.offset` prices a limit", 0) == 0);
  const auto limit_file = spec(WIDE_SPEC + "[orders]\ntype = \"limit\"\n");
  const auto offset_given = resolve({limit_file.entries_, cli({"orders.offset=0.002"}, errors)}, p);
  REQUIRE(offset_given.errors_.empty());
  CHECK(offset_given.resolved_.offset_ == "0.002");
  CHECK(errors.empty());
}

TEST_CASE("build paths: build.algotradelib refused, build.duckdb checked for CMake only for a store run") {
  const auto p = single();
  CHECK(has(one_error(WIDE_SPEC + "[build]\nalgotradelib = \"/a\"\n"), FILE_PATH + ":5: `build.algotradelib`"));
  CHECK(run(WIDE_SPEC + "[build]\nduckdb = '/a\"b'\n", p).errors_.empty());
  const auto store =
    run("strategy = \"m.atls\"\n[bars]\nstore = \"a/1d/b\"\nstore_root = \"/s\"\n[build]\nduckdb = '/a$b'\n", p);
  REQUIRE(store.errors_.size() == 1);
  CHECK(store.errors_.front().rfind(FILE_PATH + ":6: `build.duckdb`", 0) == 0);
  const auto found = run(
    "strategy = \"m.atls\"\n[bars]\nstore = \"a/1d/b\"\nstore_root = \"/s\"\n[build]\nduckdb = 'duck'\nindicators = "
    "\"exact\"\n",
    p
  );
  REQUIRE(found.errors_.empty());
  CHECK(found.resolved_.duckdb_ == "/specs/duck");
  CHECK(found.resolved_.indicators_ == "exact");
  for (const auto& [k, v] : found.resolved_.args_) {
    CHECK(k.rfind("build.", 0) != 0);
  }
}

TEST_CASE("the driver's arguments are bounded and only ever settings' keys") {
  sp::Program universe;
  universe.mode_ = "universe";
  const auto file = spec(WIDE_SPEC);
  std::vector<std::string> errors;
  const auto huge = cli({"bars.names=" + std::string(sp::MAX_VALUE, 'n')}, errors);
  REQUIRE(errors.empty());
  const auto r = resolve({file.entries_, huge}, universe);
  REQUIRE(r.errors_.size() == 1);
  CHECK(has(r.errors_.front(), "is longer than 4096 bytes"));
  CHECK(r.errors_.front().rfind("the command line: ", 0) == 0);
  const auto fits = cli({"bars.names=/" + std::string(sp::MAX_VALUE - 1, 'n')}, errors);
  CHECK(resolve({file.entries_, fits}, universe).errors_.empty());
  const auto long_key = cli({"instruments." + std::string(130, 'k') + "=A"}, errors);
  REQUIRE(errors.empty());
  CHECK(has(resolve({file.entries_, long_key}, universe).errors_.front(), "longer than a key may be"));
  std::string many = WIDE_SPEC + "[instruments]\n";
  for (int k = 0; k < 1000; ++k) {
    many += "i" + std::to_string(k) + " = \"S" + std::to_string(k) + "\"\n";
  }
  const auto too_many = run(many, universe);
  REQUIRE(too_many.errors_.size() == 1);
  CHECK(has(too_many.errors_.front(), "more than 1000"));
  // Whatever is given, the arguments' keys are settings' keys: never the driver's own run.id, output.fills or
  // output.equity.
  const auto every = run(
    WIDE_SPEC +
      "[replay]\nmarket = \"kr\"\ncash = 1\n[orders]\ntype = \"limit\"\noffset = 0.01\n[instruments]\na = \"A\"\n",
    universe
  );
  REQUIRE(every.errors_.empty());
  for (const auto& [k, v] : every.resolved_.args_) {
    INFO(k);
    CHECK(k != "run.id");
    CHECK(k != "output.fills");
    CHECK(k != "output.equity");
    CHECK((sp::known(k) != nullptr || k.rfind("instrument.", 0) == 0 || k.rfind("param.", 0) == 0));
  }
}
TEST_CASE("atlc check --info's object is read only when every field cmdatl uses is what the format says") {
  const std::string path = "/p/pairs.atls";
  const auto object = [&path]() {
    return boost::json::object{
      {"atlc_info", 1},
      {"status", "ok"},
      {"atlc", "0.0.0-9000"},
      {"program",
        boost::json::object{
          {"path", path},
          {"struct", "Pairs"},
          {"mode", "named"},
          {"instruments", boost::json::array{"y", "x"}},
          {"session", false},
          {"params",
            boost::json::array{
              boost::json::object{{"name", "lookback"}, {"type", "int"}},
              boost::json::object{{"name", "entry"}, {"type", "real"}},
              boost::json::object{{"name", "short"}, {"type", "bool"}},
            }},
        }},
      {"diagnostics", boost::json::array{}},
    };
  };
  const auto read = [&path](const boost::json::object& o, const std::string& passed = "") {
    return sp::read_info(boost::json::serialize(o), passed.empty() ? path : passed);
  };
  const auto ok = read(object());
  REQUIRE(ok);
  CHECK(ok->ok_);
  CHECK(ok->atlc_ == "0.0.0-9000");
  CHECK(ok->program_.struct_ == "Pairs");
  CHECK(ok->program_.mode_ == "named");
  CHECK(ok->program_.instruments_ == std::vector<std::string>{"y", "x"});
  REQUIRE(ok->program_.params_.size() == 3);
  CHECK(ok->program_.params_[2].second == sp::ParamType::BOOL);
  // The path as atlc writes it: `.` and repeated slashes dropped, `..` kept.
  CHECK(read(object(), "/p/./pairs.atls"));
  CHECK(read(object(), "/p//pairs.atls"));
  auto dotted = object();
  dotted["program"].as_object()["path"] = "/q/../p/pairs.atls";
  CHECK(read(dotted, "/q/../p/./pairs.atls"));
  CHECK(!read(object(), "/p/other.atls"));
  // A warning keeps the status ok; an error makes it error, with no program.
  auto warned = object();
  warned["diagnostics"] = boost::json::array{boost::json::object{
    {"severity", "warning"}, {"code", "unused-series"}, {"message", "m"}, {"file", path}, {"line", 3},
    {"origin", "program"}
  }};
  CHECK(read(warned));
  auto failed = object();
  failed["status"] = "error";
  failed["program"] = nullptr;
  failed["diagnostics"] = boost::json::array{boost::json::object{
    {"severity", "error"}, {"code", "unknown-name"}, {"message", "m"}, {"file", path}, {"line", 3},
    {"origin", "program"}
  }};
  const auto error = read(failed);
  REQUIRE(error);
  CHECK(!error->ok_);
  // Each field broken in turn, hostile values included.
  std::vector<std::pair<std::string, boost::json::object>> broken;
  const auto with = [&broken, &object](const std::string& name, const std::function<void(boost::json::object&)>& f) {
    auto o = object();
    f(o);
    broken.emplace_back(name, o);
  };
  const auto program = [](boost::json::object& o) -> boost::json::object& {
    return o["program"].as_object();
  };
  with("another format", [](auto& o) {
    o["atlc_info"] = 2;
  });
  with("no format", [](auto& o) {
    o.erase("atlc_info");
  });
  with("a status that is not a string", [](auto& o) {
    o["status"] = true;
  });
  with("error with a program", [](auto& o) {
    o["status"] = "error";
  });
  with("ok without a program", [](auto& o) {
    o["program"] = nullptr;
  });
  with("ok with an error", [&failed](auto& o) {
    o["diagnostics"] = failed["diagnostics"];
  });
  with("a diagnostic without a code", [](auto& o) {
    o["diagnostics"] = boost::json::array{boost::json::object{{"severity", "warning"}, {"message", "m"}}};
  });
  with("a line of 0", [&warned](auto& o) {
    o["diagnostics"] = warned["diagnostics"];
    o["diagnostics"].as_array()[0].as_object()["line"] = 0;
  });
  with("a relative path", [&program](auto& o) {
    program(o)["path"] = "pairs.atls";
  });
  with("a struct that is code", [&program](auto& o) {
    program(o)["struct"] = "X; int y";
  });
  with("a struct atlc reserves", [&program](auto& o) {
    program(o)["struct"] = "Params";
  });
  with("a lowercase struct", [&program](auto& o) {
    program(o)["struct"] = "pairs";
  });
  with("a struct too long", [&program](auto& o) {
    program(o)["struct"] = "P" + std::string(64, 'a');
  });
  with("another mode", [&program](auto& o) {
    program(o)["mode"] = "pair";
  });
  with("named without instruments", [&program](auto& o) {
    program(o)["instruments"] = boost::json::array{};
  });
  with("single with instruments", [&program](auto& o) {
    program(o)["mode"] = "single";
  });
  with("an instrument that is not a key", [&program](auto& o) {
    program(o)["instruments"] = boost::json::array{"y", "a.b"};
  });
  with("an instrument that is a number", [&program](auto& o) {
    program(o)["instruments"] = boost::json::array{1};
  });
  with("session not a boolean", [&program](auto& o) {
    program(o)["session"] = "no";
  });
  with("a parameter's type", [&program](auto& o) {
    program(o)["params"] = boost::json::array{boost::json::object{{"name", "x"}, {"type", "float"}}};
  });
  with("a parameter's name", [&program](auto& o) {
    program(o)["params"] = boost::json::array{boost::json::object{{"name", "x=1 y"}, {"type", "int"}}};
  });
  with("a parameter without a name", [&program](auto& o) {
    program(o)["params"] = boost::json::array{boost::json::object{{"type", "int"}}};
  });
  for (const auto& [name, o] : broken) {
    INFO(name);
    CHECK(!read(o));
  }
  for (const auto* text : {"", "{", "[]", "{} {}", "{\"atlc_info\":1", "null"}) {
    INFO(text);
    CHECK(!sp::read_info(text, path));
  }
}
namespace {

/** @brief A small deterministic generator, so a failing input can be found again by its index. */
class Mutator {
public:
  /**
   * @brief Seeds it.
   * @param seed The seed.
   */
  explicit Mutator(std::uint64_t seed) : state_(seed * 2654435761u + 1) {}

  /**
   * @brief The next number below a bound.
   * @param bound The bound, above 0.
   * @return The number.
   */
  std::size_t below(std::size_t bound) {
    state_ ^= state_ << 13;
    state_ ^= state_ >> 7;
    state_ ^= state_ << 17;
    return static_cast<std::size_t>(state_ % bound);
  }

  /**
   * @brief A text changed in one of the ways a hostile or careless writer would: a byte replaced, a token inserted
   *   (control characters, escapes, brackets, quotes, numbers TOML reads differently), a span repeated or cut, a long
   *   run, deep nesting.
   * @param text The text.
   * @return The changed text.
   */
  std::string mutate(std::string text) {
    static const std::vector<std::string> tokens{
      "\x01",
      "\x7f",
      "\\u0000",
      "\\t",
      "\"",
      "'",
      "[",
      "]",
      "{",
      "}",
      "=",
      ".",
      ",",
      "#",
      "\n",
      "\r\n",
      "\t",
      "0x10",
      "inf",
      "nan",
      "-0",
      "1e400",
      "1e-400",
      "99999999999999999999",
      "1_000",
      "2024-01-02",
      "09:00:00",
      "true",
      "\xc3\xa9",
      "\xff",
      "\xef\xbb\xbf",
      "[[a]]",
      "a.b.c.d.e.f.g.h.i = 1",
      "\"\"\"",
      "'''",
      "params.",
      "instruments.",
      "build.algotradelib = 'x'",
      "replay.fill = \"legs\"",
      "orders.offset = 0.29999999999999999999",
    };
    const auto at = text.empty() ? 0 : below(text.size() + 1);
    switch (below(7)) {
      case 0:
        if (!text.empty()) {
          text[std::min(at, text.size() - 1)] = static_cast<char>(below(256));
        }
        break;
      case 1:
      case 2:
        text.insert(at, tokens[below(tokens.size())]);
        break;
      case 3: {
        const auto length = below(40);
        text.insert(at, text.substr(at, length));
        break;
      }
      case 4:
        text.erase(at, below(20));
        break;
      case 5:
        text.insert(at, std::string(below(5000) + 1, "a1[{\"'.=_ "[below(10)]));
        break;
      default: {
        const auto depth = below(300);
        text.insert(at, "a = " + std::string(depth, '[') + std::string(depth, ']') + "\n");
        break;
      }
    }
    return text;
  }

private:
  std::uint64_t state_;
};

/** @brief Run specs to start the sweep from. */
const std::vector<std::string> SEEDS{
  FAKE_SPEC,
  FAKE_SPEC + "[replay]\ncash = 1_000_000\ncommission = 1.5e-4\nfrom = \"2020-01-02\"\n[params]\nlookback = 10\n",
  "strategy = 'dip.atls'\n[bars]\nsource = \"csv\"\nfiles = [\"a.csv\", \"b.csv\"]\nsymbols = [\"A\", \"B\"]\n"
  "[orders]\ntype = \"limit\"\noffset = 0.002\n",
  "strategy = 'dip.atls'\ndata = { store = [\"k/1d/A\"], store_root = 's', as_of = \"2026-01-01T09:00+09:00\" }\n"
  "build = { duckdb = 'd', indicators = \"exact\" }\n",
};

/** @brief Settings to start the argument sweep from. */
const std::vector<std::string> SEED_WORDS{
  "replay.cash=1e8",
  "params.lookback=30",
  "instruments.stock=005930",
  "bars.symbols=[\"A\",\"B\"]",
  "replay.from=2020-01-02",
  "orders.offset=0.01",
  "bars.file=bars.csv",
  "replay.shorts=true",
};

} // namespace

TEST_CASE("hostile settings: mutated files and words are each read into entries or errors, never a crash") {
  std::size_t errors = 0;
  std::size_t read = 0;
  for (std::uint64_t k = 0; k < 20000; ++k) {
    Mutator m(k);
    auto text = SEEDS[m.below(SEEDS.size())];
    for (std::size_t n = m.below(4) + 1; n > 0; --n) {
      text = m.mutate(text);
    }
    const auto result = sp::read_text(text, FILE_PATH);
    errors += result.errors_.empty() ? 0 : 1;
    read += result.errors_.empty() ? 1 : 0;
    const auto word = m.mutate(SEED_WORDS[m.below(SEED_WORDS.size())]);
    if (sp::is_setting(word)) {
      sp::Entry e;
      if (!sp::from_command_line(word, e)) {
        (void)sp::check(e);
      }
    }
    for (const auto& error : result.errors_) {
      // Every error names a place a reader can find: a line of the file, the file, or none.
      CHECK((error.at_ != sp::Error::At::LINE || error.line_ >= 1));
    }
  }
  CHECK(errors > 1000);
  CHECK(read > 500);
}

TEST_CASE("hostile settings through the command: every input answers with exactly one reply") {
  const Watchdog watchdog("the hostile sweep", 900);
  const FakeAtlc fake("check out " + INFO_OK + "\ndriver out " + REPORT + "\n");
  std::size_t answered = 0;
  for (std::uint64_t k = 0; k < 600; ++k) {
    Mutator m(k + 100000);
    auto text = SEEDS[m.below(2)];
    for (std::size_t n = m.below(3) + 1; n > 0; --n) {
      text = m.mutate(text);
    }
    spit("h.toml", text);
    std::vector<std::string> line{"--json", "strategy", "backtest", "h.toml"};
    for (std::size_t n = m.below(3); n > 0; --n) {
      line.push_back(m.mutate(SEED_WORDS[m.below(SEED_WORDS.size())]));
    }
    const auto ran = run(line);
    INFO(k << ": " << text << "\n" << cmdatl::join(line) << "\n" << ran.out_);
    const auto lines = lines_of(ran.out_);
    REQUIRE(lines.size() == 1);
    const auto reply = reply_of(lines.front());
    CHECK((ran.exit_ == 0 || ran.exit_ == 1 || ran.exit_ == 2 || ran.exit_ == 5));
    CHECK(reply.contains("error") == (ran.exit_ != 0));
    ++answered;
  }
  CHECK(answered == 600);
}
namespace {

/**
 * @brief Resolves a spec's text for an evaluation, or for another purpose.
 * @param src The text.
 * @param purpose The purpose.
 * @param words Command-line settings.
 * @return The run.
 */
Run evaluate(const std::string& src, sp::Purpose purpose = sp::Purpose::EVALUATE, std::vector<std::string> words = {}) {
  const auto parsed = spec(src);
  INFO(src);
  REQUIRE(parsed.errors_.empty());
  std::vector<std::string> errors;
  const auto line = cli(words, errors);
  REQUIRE(errors.empty());
  Run run;
  run.errors_ = texts(sp::resolve({parsed.entries_, line}, single(), run.resolved_, false, purpose));
  return run;
}

/**
 * @brief The one error of an evaluation's spec.
 * @param src The text after the bars.
 * @return It.
 */
std::string grid_error(const std::string& src) {
  const auto r = evaluate(WIDE_SPEC + src);
  INFO(src);
  REQUIRE(r.errors_.size() == 1);
  return r.errors_.front();
}

} // namespace

TEST_CASE("an evaluation's keys: only for strategy evaluate, the grid typed by the program, the jobs bounded") {
  const auto ok = evaluate(
    WIDE_SPEC +
    "[params]\nlookback = 5\nentry = 1\n[evaluate]\njobs = 4\nobjective = \"max_drawdown\"\n"
    "direction = \"min\"\n[grid]\nlookback = [30, 10, 20]\nentry = [0.5, -1.25]\n"
  );
  REQUIRE(ok.errors_.empty());
  CHECK(ok.arg("grid.lookback") == std::optional<std::string>("30,10,20"));
  CHECK(ok.arg("grid.entry") == std::optional<std::string>("0.5,-1.25"));
  CHECK(ok.arg("evaluate.method") == std::optional<std::string>("grid"));
  CHECK(ok.arg("evaluate.jobs") == std::optional<std::string>("4"));
  CHECK(ok.arg("evaluate.objective") == std::optional<std::string>("max_drawdown"));
  // The grid wins over [params] for its names; byte order, so `entry` comes first.
  CHECK(!ok.arg("param.lookback"));
  CHECK(!ok.arg("param.entry"));
  const auto& args = ok.resolved_.args_;
  CHECK(args[args.size() - 2].first == "grid.entry");
  for (const auto purpose : {sp::Purpose::BACKTEST, sp::Purpose::RUN}) {
    const auto refused = evaluate(WIDE_SPEC + "[evaluate]\njobs = 2\n[grid]\nlookback = [1, 2]\n", purpose);
    REQUIRE(refused.errors_.size() == 2);
    CHECK(has(refused.errors_[0], "`evaluate.jobs` is an evaluation's key: use cmdatl strategy evaluate"));
    CHECK(has(refused.errors_[1], "`grid.lookback` is an evaluation's key"));
  }
  CHECK(has(grid_error("[evaluate]\njobs = 0\n"), "`evaluate.jobs` is 1 to 256"));
  CHECK(has(grid_error("[evaluate]\njobs = 257\n"), "`evaluate.jobs` is 1 to 256"));
  CHECK(
    has(grid_error("[evaluate]\nobjective = \"measures.calmar\"\n"), "`evaluate.objective` is one of total_return,")
  );
  const auto measured =
    evaluate("measures = [\"calmar\"]\n" + WIDE_SPEC + "[evaluate]\nobjective = \"measures.calmar\"\n");
  CHECK(measured.errors_.empty());
  CHECK(measured.arg("evaluate.objective") == std::optional<std::string>("measures.calmar"));
  // One spec measure written as a string is a measure too.
  CHECK(
    evaluate("measures = \"calmar\"\n" + WIDE_SPEC + "[evaluate]\nobjective = \"measures.calmar\"\n").errors_.empty()
  );
  CHECK(has(grid_error("[grid]\nflag = [1, 0]\n"), "`flag` is a bool parameter, which a grid does not take"));
  CHECK(has(grid_error("[grid]\nnope = [1, 2]\n"), "the program has no parameter `nope` for a grid"));
  CHECK(has(grid_error("[grid]\nlookback = [1, 2.5]\n"), "`lookback` is an int parameter"));
  CHECK(has(one_error(WIDE_SPEC + "[grid]\nlookback = [\"a\"]\n"), "`grid.lookback` is a list of numbers"));
  CHECK(has(one_error(WIDE_SPEC + "[grid.lookback]\nfrom = 1\nby = 2\n"), "unknown setting `grid.lookback.by`"));
  CHECK(has(
    grid_error("[grid]\nlookback = [1]\n[grid.entry]\nfrom = 1\nto = 2\n"), "gives `grid.entry.from`, `.to` and `.step`"
  ));
  // An evaluation fetches as a backtest does.
  const auto fetch = evaluate(
    "[bars]\nsource = \"vendor\"\nadapter = \"/a\"\ncount = 10\nstore_root = \"/s\"\n[replay]\nmarket = \"kr\"\n"
  );
  CHECK(fetch.errors_.empty());
  // The command line: comma-separated decimals or a one-line TOML array, a range's parts as numbers.
  const auto line = evaluate(
    WIDE_SPEC, sp::Purpose::EVALUATE,
    {"grid.lookback=10,20,30", "grid.entry=[0.1, 2e-1]", "evaluate.objective=total_return"}
  );
  REQUIRE(line.errors_.empty());
  CHECK(line.arg("grid.lookback") == std::optional<std::string>("10,20,30"));
  CHECK(line.arg("grid.entry") == std::optional<std::string>("0.1,2e-1"));
  CHECK(has(cli_error("grid.lookback=10,,30"), "`grid.lookback` is a list of numbers"));
  CHECK(has(cli_error("grid.lookback=ten"), "`grid.lookback` is a list of numbers"));
  CHECK(cli_value("grid.entry.step=1e-3") == "1e-3");
  // The command line's grid entry, a list or a range, replaces the file's for that name.
  const auto range_file = WIDE_SPEC + "[grid.entry]\nfrom = 1\nto = 3\nstep = 1\n";
  CHECK(
    evaluate(range_file, sp::Purpose::EVALUATE, {"grid.entry=0.5,1"}).arg("grid.entry") ==
    std::optional<std::string>("0.5,1")
  );
  const auto list_over = evaluate(
    WIDE_SPEC + "[grid]\nentry = [7, 8]\n", sp::Purpose::EVALUATE,
    {"grid.entry.from=1", "grid.entry.to=2", "grid.entry.step=0.5"}
  );
  CHECK(list_over.arg("grid.entry") == std::optional<std::string>("1,1.5,2"));
  // A value the driver's reading refuses (below a double's range too) is refused here, before any build.
  for (const auto* word : {"grid.entry=1e-400", "grid.entry=1e-320,2e-320,1e-400"}) {
    INFO(word);
    const auto refused = evaluate(WIDE_SPEC, sp::Purpose::EVALUATE, {word}).errors_;
    REQUIRE(refused.size() == 1);
    CHECK(has(refused.front(), " is out of the range of the replay's numbers"));
  }
  CHECK(has(cli_error("grid.entry.step=1,2"), "`grid.entry.step` is a number"));
  CHECK(cli_value("grid.lookback=[ 10 , 20 ]") == "10,20");
}

TEST_CASE("walk-forward's keys: lengths of one kind in periods or spans; a grid of two sets; an objective") {
  const std::string walk = "[evaluate]\nmethod = \"walk-forward\"\nobjective = \"total_return\"\n";
  const std::string two = "[grid]\nlookback = [10, 20]\n";
  const auto ok =
    evaluate(WIDE_SPEC + walk + two + "[walk_forward]\nscheme = \"expanding\"\ntrain = \"3y\"\ntest = \"6mo\"\n");
  REQUIRE(ok.errors_.empty());
  CHECK(ok.arg("evaluate.method") == std::optional<std::string>("walk-forward"));
  CHECK(ok.arg("walk_forward.scheme") == std::optional<std::string>("expanding"));
  CHECK(ok.arg("walk_forward.train") == std::optional<std::string>("3y"));
  CHECK(ok.arg("walk_forward.test") == std::optional<std::string>("6mo"));
  const auto periods = evaluate(WIDE_SPEC + walk + two + "[walk_forward]\ntrain = 252\ntest = 21\n");
  REQUIRE(periods.errors_.empty());
  CHECK(periods.arg("walk_forward.train") == std::optional<std::string>("252"));
  const auto line = evaluate(
    WIDE_SPEC + walk, sp::Purpose::EVALUATE, {"walk_forward.train=2w", "walk_forward.test=10d", "grid.lookback=1,2"}
  );
  REQUIRE(line.errors_.empty());
  CHECK(line.arg("walk_forward.test") == std::optional<std::string>("10d"));
  for (
    const auto* bad :
    {"\"0y\"", "\"252\"", "\"1.5y\"", "\"3Y\"", "\"100000d\"", "\"01y\"", "1", "2.5", "-3", "1000000001"}
  ) {
    CHECK(has(
      one_error(WIDE_SPEC + "[walk_forward]\ntrain = " + bad + "\n"),
      "`walk_forward.train` is a whole number written as an integer, 2 or more, or a span such as \"10d\""
    ));
  }
  CHECK(has(cli_error("walk_forward.test=1.5y"), "`walk_forward.test` is a whole number written as an integer"));
  CHECK(has(
    grid_error(walk + two + "[walk_forward]\ntrain = 252\ntest = \"1mo\"\n"),
    "give walk_forward.train and walk_forward.test both as periods or both as spans"
  ));
  CHECK(has(
    grid_error(walk + two + "[walk_forward]\ntrain = 252\n"),
    "evaluate.method = \"walk-forward\" needs walk_forward.train and walk_forward.test"
  ));
  const std::string lengths = "[walk_forward]\ntrain = 20\ntest = 5\n";
  CHECK(has(
    grid_error("[evaluate]\nmethod = \"walk-forward\"\n" + two + lengths), "walk-forward chooses by evaluate.objective"
  ));
  CHECK(has(grid_error(walk + lengths), "nothing to choose: give [grid] two parameter sets or more, or use windows"));
  CHECK(has(grid_error(walk + "[grid]\nlookback = [10]\n" + lengths), "nothing to choose"));
  // A bad grid is reported as such, not also as one with nothing to choose.
  CHECK(has(grid_error(walk + "[grid]\nnope = [1, 2]\n" + lengths), "the program has no parameter `nope` for a grid"));
  CHECK(has(
    evaluate("strategy = \"m.atls\"\n[bars]\nsource = \"stdin\"\nsymbol = \"AAA\"\n" + walk + two + lengths)
      .errors_.at(0),
    "stdin paths are evaluate.method = \"grid\"'s"
  ));
  // Under another method each key of [walk_forward] is refused.
  const auto other = evaluate(WIDE_SPEC + lengths);
  REQUIRE(other.errors_.size() == 2);
  CHECK(has(other.errors_[0], "`walk_forward.train` is for evaluate.method = \"walk-forward\""));
  CHECK(has(other.errors_[1], "`walk_forward.test` is for evaluate.method = \"walk-forward\""));
  for (const auto purpose : {sp::Purpose::BACKTEST, sp::Purpose::RUN}) {
    const auto refused = evaluate(WIDE_SPEC + "[walk_forward]\ntrain = 20\n", purpose);
    REQUIRE(refused.errors_.size() == 1);
    CHECK(has(refused.errors_[0], "`walk_forward.train` is an evaluation's key: use cmdatl strategy evaluate"));
  }
}

TEST_CASE("an evaluation's ranges are exact decimals, each value read as the replay reads it, within the caps") {
  CHECK(
    evaluate(WIDE_SPEC + "[grid.entry]\nfrom = 0.1\nto = 0.3\nstep = 0.1\n").arg("grid.entry") ==
    std::optional<std::string>("0.1,0.2,0.3")
  );
  CHECK(
    evaluate(WIDE_SPEC + "[grid.entry]\nfrom = -0.5\nto = 0.5\nstep = 0.25\n").arg("grid.entry") ==
    std::optional<std::string>("-0.5,-0.25,0,0.25,0.5")
  );
  CHECK(
    evaluate(WIDE_SPEC + "[grid.lookback]\nfrom = 10\nto = 35\nstep = 10\n").arg("grid.lookback") ==
    std::optional<std::string>("10,20,30")
  );
  CHECK(has(
    grid_error("[grid.lookback]\nfrom = 1\nto = 3\nstep = 0.5\n"),
    "an int parameter's range takes whole numbers of magnitude"
  ));
  CHECK(has(grid_error("[grid.entry]\nfrom = 1\nto = 3\nstep = 0\n"), "a range's step is above 0"));
  CHECK(has(grid_error("[grid.entry]\nfrom = 3\nto = 1\nstep = 1\n"), "a range's from is after its to"));
  CHECK(
    has(grid_error("[grid.entry]\nfrom = 100\nto = 200\nstep = 1e-17\n"), "at most 18 decimal places and 18 digits")
  );
  CHECK(has(grid_error("[grid.entry]\nfrom = 0\nto = 1\nstep = 1e-19\n"), "at most 18 decimal places"));
  // Compared and stepped at the common scale, whatever scales the three are written at.
  const auto a =
    evaluate(WIDE_SPEC + "[grid.entry]\nfrom = 9.00000000000000002\nto = 9.3\nstep = 0.49999999999999999\n");
  CHECK(a.arg("grid.entry") == std::optional<std::string>("9.00000000000000002"));
  const auto b = evaluate(WIDE_SPEC + "[grid.entry]\nfrom = -9.50000000000000001\nto = -9.3\nstep = 0.5\n");
  CHECK(b.arg("grid.entry") == std::optional<std::string>("-9.50000000000000001"));
  CHECK(
    has(grid_error("[grid.entry]\nfrom = 9.50000000000000001\nto = 9.3\nstep = 1\n"), "a range's from is after its to")
  );
  // The count is refused before a value is made: 10^18 + 1 values.
  CHECK(has(
    grid_error("[grid.entry]\nfrom = 0\nto = 1\nstep = 1e-18\n"), "the range makes more values than 4096 bytes hold"
  ));
  CHECK(
    has(grid_error("[grid.entry]\nfrom = 0.1\nto = 0.100000000000000002\nstep = 1e-18\n"), "gives one value twice")
  );
  CHECK(has(grid_error("[grid]\nentry = [1, 1.000000000000000001]\n"), "gives one value twice"));
  CHECK(has(grid_error("[grid]\nentry = [0, -0]\n"), "gives one value twice"));
  CHECK(has(grid_error("[grid]\nentry = [0.1, 0.10]\n"), "gives one value twice"));
  CHECK(has(
    grid_error("[grid.lookback]\nfrom = 1000000\nto = 2000000\nstep = 1\n"),
    "the range makes more values than 4096 bytes hold"
  ));
  CHECK(has(
    grid_error("[grid.lookback]\nfrom = 1000000\nto = 1001000\nstep = 1\n"),
    "`grid.lookback`'s values take more than 4096 bytes"
  ));
  CHECK(has(
    grid_error("[grid.lookback]\nfrom = 1\nto = 400\nstep = 1\n[grid.entry]\nfrom = 1\nto = 300\nstep = 1\n"),
    "more than 100000 parameter sets"
  ));
  CHECK(
    evaluate(WIDE_SPEC + "[grid.lookback]\nfrom = 1\nto = 400\nstep = 1\n[grid.entry]\nfrom = 1\nto = 250\nstep = 1\n")
      .errors_.empty()
  );
}
#endif

TEST_CASE("standard input is an evaluation's bar source, in the long layout, and never a folder") {
  const auto with = [](const std::string& bars, sp::Purpose purpose = sp::Purpose::EVALUATE) {
    return evaluate("strategy = \"m.atls\"\n[bars]\nsource = \"stdin\"\n" + bars, purpose);
  };
  const std::string plain = "symbol_column = \"s\"\npath_column = \"p\"\ntime_format = \"iso\"\n";
  const auto evaluation = with(plain);
  CHECK(evaluation.errors_.empty());
  CHECK(evaluation.arg("bars.source") == std::optional<std::string>("stdin"));
  CHECK(evaluation.arg("bars.path_column") == std::optional<std::string>("p"));
  for (const auto purpose : {sp::Purpose::BACKTEST, sp::Purpose::RUN}) {
    const auto refused = with(plain, purpose).errors_;
    REQUIRE(refused.size() == 1);
    CHECK(has(refused.front(), "bars.source = \"stdin\" is an evaluation's key: use cmdatl strategy evaluate"));
  }
  CHECK(!cmdatl::user_broker_name("stdin"));
  CHECK(has(with("file = \"c.csv\"\nsymbol = \"A\"\n").errors_.at(0), "`bars.file` applies to bars.source = \"wide\""));
  CHECK(has(with("symbol = \"A\"\nlayout = \"wide\"\n").errors_.at(0), "reads the long layout"));
  CHECK(has(with("").errors_.at(0), "names its symbols once"));
  CHECK(has(with("symbol = \"A\"\nsymbol_column = \"s\"\n").errors_.at(0), "names its symbols once"));
  const auto path = evaluate("strategy = \"m.atls\"\n[bars]\nfile = \"c\"\npath_column = \"p\"\n").errors_;
  REQUIRE(path.size() == 1);
  CHECK(has(path.front(), "`bars.path_column` applies to bars.source = \"stdin\""));
}

TEST_CASE("windows and bootstrap keys: lengths in periods or spans; each method its own table; what a path can carry") {
  const auto ok = evaluate(
    WIDE_SPEC +
    "[evaluate]\nmethod = \"windows\"\n[windows]\nscheme = \"expanding\"\nlength = \"3y\"\nstep = \"6mo\"\nwarmup = \"2w\"\n"
  );
  REQUIRE(ok.errors_.empty());
  CHECK(ok.arg("windows.length") == std::optional<std::string>("3y"));
  CHECK(ok.arg("windows.warmup") == std::optional<std::string>("2w"));
  CHECK(ok.arg("evaluate.method") == std::optional<std::string>("windows"));
  CHECK(
    evaluate(WIDE_SPEC, sp::Purpose::EVALUATE, {"evaluate.method=windows", "windows.length=252", "windows.warmup=0"})
      .arg("windows.length") == std::optional<std::string>("252")
  );
  for (const auto* span : {"10d", "2w", "6mo", "3y", "99999d"}) {
    CHECK(cli_value("windows.length=" + std::string(span)) == span);
  }
  const auto windows = WIDE_SPEC + "[evaluate]\nmethod = \"windows\"\n[windows]\n";
  for (
    const auto* bad : {"\"0y\"", "\"252\"", "\"1.5y\"", "\"3Y\"", "\"100000d\"", "1", "1.5", "-2", "-0", "1000000001"}
  ) {
    INFO(bad);
    CHECK(has(one_error(windows + "length = " + std::string(bad) + "\n"), "`windows.length` is a whole number"));
  }
  // A value of another type, or empty, is refused by its type, never read as a number.
  CHECK(has(one_error(windows + "length = 5\nwarmup = false\n"), "`windows.warmup` is a whole number"));
  CHECK(has(one_error(windows + "length = \"\"\n"), "`windows.length` is a whole number"));
  CHECK(has(one_error(WIDE_SPEC + "[evaluate]\njobs = false\n"), "`evaluate.jobs` is a whole number"));
  CHECK(has(one_error(windows + "length = [5]\n"), "`windows.length` is a whole number"));
  CHECK(has(cli_error("windows.warmup="), "`windows.warmup` is a whole number"));
  // Weekly and monthly bars take the program's warm-up by default; intraday bars need one given.
  for (const auto* interval : {"1w", "1mo", "5m"}) {
    INFO(interval);
    const auto ran = evaluate(
      "strategy = \"m.atls\"\n[bars]\nsource = \"csv\"\nfile = \"b.csv\"\nsymbol = \"AAA\"\ninterval = \"" +
      std::string(interval) + "\"\n[evaluate]\nmethod = \"windows\"\n[windows]\nlength = 5\n"
    );
    CHECK(ran.errors_.empty() == (std::string(interval) != "5m"));
  }
  // A warm-up of -0 is refused as -1 is, here, not in the driver.
  CHECK(has(one_error(windows + "length = 5\nwarmup = -0\n"), "`windows.warmup` is a whole number"));
  CHECK(has(cli_error("windows.warmup=-0"), "`windows.warmup` is a whole number"));
  CHECK(has(grid_error("[evaluate]\nmethod = \"windows\"\n"), "needs windows.length"));
  CHECK(has(grid_error(windows.substr(WIDE_SPEC.size()) + "length = 20\nstep = \"1mo\"\n"), "both as periods or both"));
  CHECK(has(
    grid_error(windows.substr(WIDE_SPEC.size()) + "length = 20\nwarmup = \"1mo\"\n"), "give windows.warmup in periods"
  ));
  CHECK(has(
    grid_error(windows.substr(WIDE_SPEC.size()) + "length = 20\n[grid]\nlookback = [1, 2]\n"),
    "replays one parameter set"
  ));
  // A method's table under another method, and both tables refused outside an evaluation.
  CHECK(has(grid_error("[windows]\nlength = 20\n"), "`windows.length` is for evaluate.method = \"windows\""));
  CHECK(has(
    evaluate(
      "strategy = \"m.atls\"\n[bars]\nsource = \"stdin\"\nsymbol = \"AAA\"\n[evaluate]\nmethod = \"windows\"\n[windows]\nlength = 5\n"
    )
      .errors_.at(0),
    "stdin paths are evaluate.method = \"grid\"'s"
  ));
  // The summary's statistics, passed in the order written; each a known form, named once.
  const auto summary = evaluate(windows + "length = 5\nsummary = [\"q95\", \"mean\", \"q00\", \"median\", \"q100\"]\n");
  REQUIRE(summary.errors_.empty());
  CHECK(summary.arg("windows.summary") == std::optional<std::string>("q95,mean,q00,median,q100"));
  CHECK(cli_value("windows.summary=[\"min\", \"max\", \"q05\"]") == "min,max,q05");
  CHECK(!evaluate(windows + "length = 5\n").arg("windows.summary"));
  for (const auto* bad : {"average", "q5", "q101", "q050", "Q05", "q-5", "q", "q1000", "mean "}) {
    INFO(bad);
    CHECK(has(
      one_error(windows + "length = 5\nsummary = [\"" + std::string(bad) + "\"]\n"),
      "`windows.summary`: \"" + std::string(bad) + "\" is not mean, min, max, median or q00 to q100"
    ));
  }
  CHECK(has(cli_error("windows.summary=q5"), "is not mean, min, max, median or q00 to q100"));
  CHECK(has(cli_error("windows.summary=[\"mean\", \"q25\", \"mean\"]"), "`windows.summary`: \"mean\" is named twice"));
  CHECK(has(grid_error("[windows]\nsummary = \"mean\"\n"), "`windows.summary` is for evaluate.method = \"windows\""));
  for (const auto purpose : {sp::Purpose::BACKTEST, sp::Purpose::RUN}) {
    const auto refused = evaluate(WIDE_SPEC + "[windows]\nlength = 2\n[bootstrap]\nblock = 3\n", purpose);
    REQUIRE(refused.errors_.size() == 2);
    CHECK(has(refused.errors_[0], "`windows.length` is an evaluation's key"));
    CHECK(has(refused.errors_[1], "`bootstrap.block` is an evaluation's key"));
  }
  // Bootstrap: the block given; paths, seed and level in range; intervals name figures or measures.
  const auto boot = "measures = [\"calmar\"]\n" + WIDE_SPEC + "[evaluate]\nmethod = \"bootstrap\"\n[bootstrap]\n";
  const auto paths = evaluate(
    boot +
    "block = 5\npaths = 10000\nseed = 9007199254740991\nlevel = 0.9\nintervals = [\"total_return\", \"measures.calmar\"]\n"
    "join = \"levels\"\n"
  );
  REQUIRE(paths.errors_.empty());
  CHECK(paths.arg("bootstrap.join") == std::optional<std::string>("levels"));
  CHECK(
    has(one_error(boot + "block = 5\njoin = \"logs\"\n"), "`bootstrap.join` is one of \"returns\", \"differences\"")
  );
  CHECK(paths.arg("bootstrap.intervals") == std::optional<std::string>("total_return,measures.calmar"));
  CHECK(paths.arg("bootstrap.seed") == std::optional<std::string>("9007199254740991"));
  CHECK(has(grid_error("[evaluate]\nmethod = \"bootstrap\"\n"), "give bootstrap.block = N"));
  CHECK(has(one_error(boot + "block = 0\n"), "1 or more"));
  CHECK(has(evaluate(boot + "block = 5\npaths = 10001\n").errors_.at(0), "`bootstrap.paths` is 1 to 10000"));
  CHECK(has(one_error(boot + "block = 5\nseed = 9007199254740992\n"), "0 to 2^53 - 1"));
  CHECK(has(one_error(boot + "block = 5\nseed = -1\n"), "0 to 2^53 - 1"));
  CHECK(has(evaluate(boot + "block = 5\nlevel = 1\n").errors_.at(0), "`bootstrap.level` is above 0 and below 1"));
  // A path rebuilds daily bars, whole: an OHLCV source and limit orders are replayed; intraday bars are not.
  const std::string opens = WIDE_SPEC + "open = \"o.csv\"\n";
  CHECK(evaluate(opens + boot.substr(boot.find("[evaluate]")) + "block = 5\n").errors_.empty());
  const std::string csv = "strategy = \"m.atls\"\n[bars]\nsource = \"csv\"\nfile = \"b.csv\"\nsymbol = \"AAA\"\n";
  CHECK(evaluate(csv + boot.substr(boot.find("[evaluate]")) + "block = 5\n").errors_.empty());
  CHECK(has(
    evaluate(csv + "interval = \"5m\"\n" + boot.substr(boot.find("[evaluate]")) + "block = 5\n").errors_.at(0),
    "rebuilds daily bars"
  ));
  CHECK(evaluate(boot + "block = 5\n[orders]\ntype = \"limit\"\n").errors_.empty());
  CHECK(evaluate(boot + "block = 5\n[replay]\nfill_header = \"r.hpp\"\nfill_function = \"f\"\n").errors_.empty());
  // A session program on open points is replayed on paths; one with data {} is not.
  const auto method = boot.substr(boot.find("[evaluate]")) + "block = 5\n";
  auto session = single();
  session.session_ = true;
  sp::Resolved resolved;
  const auto on = [&](const std::string& src, const sp::Program& program) {
    return texts(sp::resolve({spec(src).entries_}, program, resolved, false, sp::Purpose::EVALUATE));
  };
  CHECK(on(csv + "open_point = true\n" + method, session).empty());
  auto reads = single();
  reads.data_ = {"level"};
  const auto data = on(WIDE_SPEC + method, reads);
  CHECK(std::any_of(data.begin(), data.end(), [](const std::string& e) {
    return has(e, "a bootstrap path cannot carry what data {} reads");
  }));
}
