// A run on a broker's account in process: `run_account` with the library's mock client standing in for the broker,
// the wall clock replaced by the mock market's (each slice of a wait moves the market), each run in a forked child
// with a fixture operator file naming a KIS demo account, its stdout captured, under a watchdog.

#include "broker-folders.hpp"
#include "paper-support.hpp"
#include "run-strategy.hpp"
#include "support.hpp"

// A broker folder's adapter over the library's mock broker (`tests/fixtures/adapters/mockbroker`), as a run's driver
// includes one before the folder's part of the run.
#include "adapter/adapter.hpp"

#include <algotradelib/krx>
#include <cmdatl/account/operator.hpp>
#include <cmdatl/account/session.hpp>
#include <cmdatl/brokers/connect.hpp>
#include <cmdatl/driver/account.hpp>
#include <cmdatl/driver/builtin_account.hpp>
#include <cmdatl/driver/clock.hpp>
#include <cmdatl/driver/stream.hpp>
#include <cmdatl/driver/user_account.hpp>
#include <cmdatl/replay/fetch.hpp>
#include <cmdatl/strategy/runs.hpp>
#include <cmdatl/system/credential_pipe.hpp>
#include <cmdatl/system/process.hpp>

#include <algotradelib/alpaca>
#include <algotradelib/binance>
#include <algotradelib/kis>
#include <algotradelib/kiwoom>
#include <algotradelib/mock>
#include <algotradelib/upbit>

#include <boost/json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace support;
namespace atl = algotradelib;
namespace json = boost::json;

namespace cmdatl {
namespace driver {

/** @brief The tests' way to the configs `BuiltinAccountBroker::identify` built. */
struct BuiltinBrokerTest {
  /**
   * @brief The account's config.
   * @param broker The broker.
   * @return It.
   */
  template <typename Client>
  static const auto& trading(const BuiltinAccountBroker<Client, false, false>& broker) {
    return broker.trading_config_;
  }

  /**
   * @brief The market-data config, on demo.
   * @param broker The broker.
   * @return It, or nothing.
   */
  template <typename Client>
  static const auto& market(const BuiltinAccountBroker<Client, false, false>& broker) {
    return broker.market_config_;
  }
};

} // namespace driver
} // namespace cmdatl

namespace {

/** @brief The operator's file for a KIS demo account: no [mock], the default limits, three orders a day unless given. */
std::string kis_config(int daily_orders = 3) {
  std::string text = "[account]\nbroker = \"kis\"\nnumber = \"12345678-01\"\n\n[limits]\n";
  text += "symbols = [\"005930\", \"000660\"]\n";
  text += "position = { \"005930\" = 100, \"000660\" = 20 }\n";
  text += "order_value = 5000000\n";
  text += "daily_orders = " + std::to_string(daily_orders) + "\n";
  return text;
}

/** @brief What a run in a child answered. */
struct Ran {
  /** @brief The child's exit. */
  int exit_{-1};
  /** @brief The reply. */
  json::object reply_;
  /** @brief The events. */
  std::vector<json::object> events_;
  /** @brief What the market held after the run, by symbol. */
  json::object held_after_;
  /** @brief The symbols of the orders still working on the market after the run, sorted. */
  std::vector<std::string> working_after_;
  /** @brief The net position the program read on each bar, history included. */
  std::vector<std::string> program_held_;
  /** @brief With a stream: whether its worker thread had SIGINT, SIGTERM and SIGHUP blocked. */
  bool worker_blocked_{false};
  /** @brief With a stream: whether the run thread still had any of them blocked after the run. */
  bool run_blocked_{true};
};

/**
 * @brief The error code of a reply, or empty.
 * @param ran The run.
 * @return The code.
 */
std::string code_of(const Ran& ran) {
  const auto* error = ran.reply_.if_contains("error");
  return error == nullptr ? std::string() : std::string(error->as_object().at("code").as_string());
}

/**
 * @brief The events of a kind.
 * @param ran The run.
 * @param kind The kind.
 * @return Them.
 */
std::vector<json::object> events_of(const Ran& ran, const std::string& kind) {
  std::vector<json::object> out;
  for (const auto& event : ran.events_) {
    if (event.at("event").as_string() == kind) {
      out.push_back(event);
    }
  }
  return out;
}

/** @brief The mock session, with a hook before each quote and each calendar read; `before` reaches it by a cast. */
struct ReadHooked : atl::BlockingSession<atl::mock::MockClient> {
  using atl::BlockingSession<atl::mock::MockClient>::BlockingSession;
  /** @brief Runs before each quote, when set. */
  std::function<void()> before_quote_;
  /** @brief Runs before each calendar read, when set. */
  std::function<void()> before_calendar_;

  /** @brief A quote, after `before_quote_`. @param instrument The instrument. @return It. */
  atl::Result<atl::QuoteSnapshot> quote(atl::InstrumentId instrument) {
    if (before_quote_) {
      before_quote_();
    }
    return atl::BlockingSession<atl::mock::MockClient>::quote(std::move(instrument));
  }

  /**
   * @brief The calendar, after `before_calendar_`.
   * @param country The country.
   * @param from The first date.
   * @return It.
   */
  atl::Result<atl::TradingCalendar> calendar(atl::Country country, std::optional<atl::Date> from = std::nullopt) {
    if (before_calendar_) {
      before_calendar_();
    }
    return atl::BlockingSession<atl::mock::MockClient>::calendar(country, from);
  }
};

/**
 * @brief Thirty one-minute bars of a symbol from 09:00 KST on Monday 2024-03-25 (or `from` minutes after it), stamped
 *   at their open as KIS stamps them, flat at 78,000 (a buy limited below it never fills).
 * @param symbol The symbol.
 * @param from The first bar's minute after 09:00; negative before it.
 * @return The series.
 */
atl::BarSeries minute_bars(const std::string& symbol, int from = 0) {
  atl::BarSeries series;
  series.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, symbol};
  series.interval_ = atl::BarInterval{1, atl::BarUnit::MINUTE};
  series.stamp_ = atl::BarStamp::OPEN;
  series.currency_ = atl::Currency::krw();
  for (int k = 0; k < 30; ++k) {
    atl::Bar bar;
    // 2024-03-25 00:00 UTC (day 19807) is 09:00 KST.
    bar.timestamp_ =
      std::chrono::system_clock::time_point{} + std::chrono::hours(24 * 19807) + std::chrono::minutes(from + k);
    bar.open_ = atl::Decimal64(78000, 0);
    bar.high_ = atl::Decimal64(78000, 0);
    bar.low_ = atl::Decimal64(78000, 0);
    bar.close_ = atl::Decimal64(78000, 0);
    bar.volume_ = atl::Decimal64(1000, 0);
    series.bars_.push_back(bar);
  }
  return series;
}

/** @brief The slices the run's clock has slept, in the child. */
std::atomic<int>& slices_slept() {
  static std::atomic<int> slept{0};
  return slept;
}

/** @brief How many of the three stop signals the stream's worker thread had blocked, in the child; -1 before it ran. */
std::atomic<int>& worker_blocked() {
  static std::atomic<int> blocked{-1};
  return blocked;
}

/** @brief A reason no library stream gives, standing for an exception's text that must never be printed. */
constexpr const char* UNKNOWN_REASON = "sentinel-7f3a: an exception's text, as an HTS ID could be";

/**
 * @brief Whether the calling thread blocks SIGINT, SIGTERM and SIGHUP: 3 for all, else how many.
 * @return The count.
 */
int stop_signals_blocked() {
  sigset_t mask;
  ::pthread_sigmask(SIG_SETMASK, nullptr, &mask);
  return (sigismember(&mask, SIGINT) == 1) + (sigismember(&mask, SIGTERM) == 1) + (sigismember(&mask, SIGHUP) == 1);
}

/**
 * @brief A stream whose `start()` launches a real worker, which records its signal mask and confirms the subscription
 *   before `start()` returns; the first `prepare()` after a slice of the clock gives up with `UNKNOWN_REASON`.
 */
class WorkerStream {
public:
  static constexpr std::chrono::seconds settle{1};

  WorkerStream() = default;
  WorkerStream(const WorkerStream&) = delete;
  WorkerStream& operator=(const WorkerStream&) = delete;
  ~WorkerStream() {
    stop();
  }

  void start() {
    started_at_ = slices_slept().load();
    worker_ = std::thread([this] {
      std::unique_lock<std::mutex> lock(mutex_);
      worker_blocked() = stop_signals_blocked();
      inbox_.ready(true);
      recorded_ = true;
      woken_.notify_all();
      woken_.wait(lock, [this] {
        return stopping_;
      });
    });
    std::unique_lock<std::mutex> lock(mutex_);
    woken_.wait(lock, [this] {
      return recorded_;
    });
  }

  void prepare() {
    if (slices_slept().load() > started_at_) {
      inbox_.gave_up(UNKNOWN_REASON);
    }
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    woken_.notify_all();
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  atl::OrderNoticeInbox& inbox() noexcept {
    return inbox_;
  }

private:
  atl::OrderNoticeInbox inbox_;
  std::mutex mutex_;
  std::condition_variable woken_;
  bool recorded_{false};
  bool stopping_{false};
  int started_at_{0};
  std::thread worker_;
};

/** @brief How `run_account_child`'s stream carries trades: 0 not at all, 1 never acknowledged, 2 given up at start. */
int& trades_mode() {
  static int mode = 0;
  return mode;
}

/** @brief A trade stream without a worker: its notices ready at once, its lanes never acknowledged. */
class TradeStream {
public:
  static constexpr std::chrono::seconds settle{1};

  void set_trades(const std::vector<atl::InstrumentId>& universe) {
    flow_.set_lanes(universe.size());
  }

  void start() {
    inbox_.ready(true);
    if (trades_mode() == 2) {
      flow_.give_up("the test's give-up");
    }
  }

  void prepare() {}

  void stop() {}

  atl::OrderNoticeInbox& inbox() noexcept {
    return inbox_;
  }

  atl::FlowBuckets& flow() noexcept {
    return flow_;
  }

private:
  atl::OrderNoticeInbox inbox_;
  atl::FlowBuckets flow_;
};

// The mask keeps the trades visible to the library's source, and adds none to a stream without them.
static_assert(atl::is_trade_stream<cmdatl::driver::MaskedStream<TradeStream>>, "MaskedStream hides the trades");
static_assert(!atl::is_trade_stream<cmdatl::driver::MaskedStream<WorkerStream>>, "MaskedStream invents trades");

/**
 * @brief How `run_account_child`'s stream carries books: 0 not at all; 1 acknowledged with an indicative book only;
 *   2 acknowledged, a usable book put before the placement's quote; 3 usable, then given up before the placement's quote;
 *   4 a program that does not read books, recording; 5 as 4, its directory missing; 6 as 1, holding two shares;
 *   7 as 2, on a stream that also carries trades, which the run did not ask for and which are never acknowledged.
 */
int& books_mode() {
  static int mode = 0;
  return mode;
}

/** @brief The fake depth stream's books, for the test's hooks. */
atl::BookSlots*& live_books() {
  static atl::BookSlots* books = nullptr;
  return books;
}

/** @brief A book of 005930 at 70000/70100, or an auction's expected book. */
atl::DepthSnapshot book_of(bool indicative = false) {
  atl::DepthSnapshot book;
  book.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::KRX, "005930"};
  book.bids_ = {{atl::Decimal64::parse("70000"), atl::Decimal64::parse("10")}};
  book.asks_ = {{atl::Decimal64::parse("70100"), atl::Decimal64::parse("5")}};
  book.received_at_ = std::chrono::system_clock::now();
  book.indicative_ = indicative;
  return book;
}

/** @brief A depth stream without a worker: its notices ready at once, its lanes acknowledged at the start. */
class BookStream {
public:
  static constexpr std::chrono::seconds settle{1};

  void set_books(const std::vector<atl::InstrumentId>& universe) {
    books_.set_lanes(universe.size());
    live_books() = &books_;
  }

  void start() {
    inbox_.ready(true);
    books_.acknowledged(0);
    books_.put(0, book_of(books_mode() == 1 || books_mode() == 6));
  }

  void prepare() {}

  void stop() {}

  atl::OrderNoticeInbox& inbox() noexcept {
    return inbox_;
  }

  atl::BookSlots& books() noexcept {
    return books_;
  }

private:
  atl::OrderNoticeInbox inbox_;
  atl::BookSlots books_;
};

/** @brief The depth stream, carrying trades too, as Kiwoom's does. */
class BookAndTradeStream : public BookStream {
public:
  void set_trades(const std::vector<atl::InstrumentId>& universe) {
    flow_.set_lanes(universe.size());
  }

  atl::FlowBuckets& flow() noexcept {
    return flow_;
  }

private:
  atl::FlowBuckets flow_;
};

/** @brief The script's program, reading the book fields. */
struct BookProgram : runtest::Program {
  using runtest::Program::Program;
  static constexpr bool reads_top_of_book = true;
};

// The mask keeps the books visible to the library's source; any stream but none carries notices.
static_assert(atl::is_depth_stream<cmdatl::driver::MaskedStream<BookStream>>, "MaskedStream hides the books");
static_assert(
  atl::is_depth_stream<cmdatl::driver::MaskedStream<BookAndTradeStream>> &&
    atl::is_trade_stream<cmdatl::driver::MaskedStream<BookAndTradeStream>>,
  "MaskedStream hides the books or the trades"
);
static_assert(cmdatl::driver::has_order_notices<cmdatl::driver::MaskedStream<BookStream>>, "a stream without notices");
static_assert(!cmdatl::driver::has_order_notices<cmdatl::driver::NoOrderStream>, "notices without a stream");
static_assert(cmdatl::replay::reads_books<BookProgram>::value, "the book program reads no book");
static_assert(!cmdatl::replay::reads_books<runtest::Program>::value, "the script's program reads the book");

/** @brief Whether `run_account_child` gives 005930 reference data in dollars, as a US share on a Toss account. */
bool& dollar_reference() {
  static bool on = false;
  return on;
}

/**
 * @brief Runs `run_account` on 005930 in a child, on a fresh mock market of 005930 and 000660 from 09:30 KST of the
 *   third day of bars.
 *   The child raises SIGINT once an order rests on the market (or once `raise_when` says so), so a run that places
 *   stops itself.
 * @param fixture The fixture (operator file, state root).
 * @param before Called in the child with the market and the session before the run (an order or a holding).
 * @param scrubbed Whether the run trades as a broker folder's run does, through `ScrubbedSession`.
 * @param on_sleep Called in the child with each slice the clock sleeps, before the market moves.
 * @param own_market_data Whether market data is read through a second session on the same client, as on a KIS demo.
 * @param minutes Whether the run trades one-minute bars (`minute_bars`), from 09:05:30 KST, instead of daily ones.
 * @param minutes_from The minute bars' first minute after 09:00 (`minute_bars`); the run starts 5 minutes 30 after it.
 * @param raise_when Called in the child after each slice; when given, SIGINT is raised once it returns true instead.
 * @param stream Whether the run asks for its order stream, a `WorkerStream` inside `MaskedStream`.
 * @return What it answered, and what the market held and the program read.
 */
Ran run_account_child(
  const PaperFixture& fixture,
  const std::function<void(atl::mock::Market&, atl::mock::MockClient&, atl::BlockingSession<atl::mock::MockClient>&)>&
    before = {},
  bool scrubbed = false, const std::function<void(std::chrono::nanoseconds)>& on_sleep = {},
  bool own_market_data = false, bool minutes = false, int minutes_from = 0,
  const std::function<bool()>& raise_when = {}, bool stream = false
) {
  const auto reply_path = fixture.dir() / "account.reply";
  const auto after_path = fixture.dir() / "account.after";
  std::filesystem::remove(after_path);
  std::fflush(nullptr);
  const pid_t pid = ::fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    ::alarm(120);
    const int fd = ::open(reply_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(fd, STDOUT_FILENO);
    ::close(fd);
    const int err = ::open((fixture.dir() / "account.stderr").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(err, STDERR_FILENO);
    ::close(err);
    cmdatl::handle_signals();
    const auto series = minutes ?
      minute_bars("005930", minutes_from) :
      runtest::bars_of("005930", 10, atl::BarInterval{1, atl::BarUnit::DAY});
    // Another symbol of the account, outside the run: an order or a holding the run must leave alone.
    const auto other = minutes ?
      minute_bars("000660", minutes_from) :
      runtest::bars_of("000660", 10, atl::BarInterval{1, atl::BarUnit::DAY});
    std::vector<atl::Instrument> instruments;
    for (const auto* listed : {&series, &other}) {
      atl::Instrument instrument;
      instrument.id_ = listed->instrument_;
      instrument.name_ = listed->instrument_.symbol_;
      instrument.type_ = atl::SecurityType::STOCK;
      instrument.currency_ = dollar_reference() && listed == &series ? atl::Currency::usd() : atl::Currency::krw();
      instrument.lot_size_ = atl::Decimal64::parse("1");
      instrument.price_rule_ = algotradelib::krx::equity_price_rule();
      instruments.push_back(instrument);
    }
    atl::mock::MarketSettings settings;
    settings.cash_ = atl::Money{atl::Decimal64(100000000, 0), atl::Currency::krw()};
    settings.start_ = minutes ?
      series.bars_.at(5).timestamp_ + std::chrono::seconds(30) :
      series.bars_.at(2).timestamp_ + std::chrono::minutes(30);
    atl::mock::Market market({series, other}, settings, instruments);
    auto client = std::make_shared<atl::mock::MockClient>(market);
    ReadHooked session(client, atl::mock::MockAccount{});
    if (before) {
      before(market, *client, session);
    }
    const auto snapshot = cmdatl::load_operator_config();
    if (snapshot.state_ != cmdatl::ConfigSnapshot::State::OK) {
      ::_exit(90);
    }
    cmdatl::driver::AccountRun run;
    run.base_ = json::object{{"env", "kis-demo"}, {"run", "r1"}};
    run.id_ = "r1";
    run.symbols_ = {"005930"};
    run.ids_ = {series.instrument_};
    run.warmup_ = runtest::script().warmup_;
    run.interval_ = minutes ? atl::BarInterval{1, atl::BarUnit::MINUTE} : atl::BarInterval{1, atl::BarUnit::DAY};
    run.account_dir_ = *cmdatl::account_dir(*snapshot.config_);
    cmdatl::driver::set_token_minute<atl::kis::KisBlockingClient>(run);
    bool raised = false;
    const auto make_clock = [&](std::function<void()> after_slice) {
      return cmdatl::driver::WallClock(
        std::move(after_slice),
        [&market] {
          return market.now();
        },
        [&market] {
          return std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(market.now().time_since_epoch())
          );
        },
        [&market, &raised, &on_sleep, &raise_when](std::chrono::nanoseconds duration) {
          if (on_sleep) {
            on_sleep(duration);
          }
          ++slices_slept();
          market.advance_to(market.now() + std::chrono::duration_cast<std::chrono::system_clock::duration>(duration));
          if (!raised && (raise_when ? raise_when() : !market.working_orders().orders_.empty())) {
            raised = true;
            ::raise(SIGINT);
          }
        },
        [] {
          return cmdatl::interrupted();
        }
      );
    };
    int code = 0;
    json::object masks;
    if (books_mode() == 7) {
      run.order_stream_ = "starting";
      cmdatl::driver::MaskedStream<BookAndTradeStream> both;
      code = cmdatl::driver::run_account<false, true>(
        run, *snapshot.config_, BookProgram(run.ids_), session, session, make_clock, &both
      );
    } else if (books_mode() != 0) {
      run.order_stream_ = "starting";
      cmdatl::driver::MaskedStream<BookStream> books;
      if (books_mode() == 4 || books_mode() == 5) {
        run.record_depth_ = true;
        run.run_dir_ = books_mode() == 4 ? fixture.dir().string() : (fixture.dir() / "missing").string();
        code = cmdatl::driver::run_account<false, true>(
          run, *snapshot.config_, runtest::Program(run.ids_), session, session, make_clock, &books
        );
      } else {
        code = cmdatl::driver::run_account<false, true>(
          run, *snapshot.config_, BookProgram(run.ids_), session, session, make_clock, &books
        );
      }
    } else if (stream && trades_mode() != 0) {
      run.order_stream_ = "starting";
      cmdatl::driver::MaskedStream<TradeStream> trades;
      code = cmdatl::driver::run_account<true, false>(
        run, *snapshot.config_, runtest::Program(run.ids_), session, session, make_clock, &trades
      );
    } else if (stream) {
      run.order_stream_ = "starting";
      run.order_stream_text_ = "the test's warning";
      cmdatl::driver::MaskedStream<WorkerStream> worker;
      code = cmdatl::driver::run_account<false, false>(
        run, *snapshot.config_, runtest::Program(run.ids_), session, session, make_clock, &worker
      );
      masks["worker"] = worker_blocked().load();
      masks["run"] = stop_signals_blocked();
    } else if (scrubbed) {
      // As a broker folder's run trades: the adapter's errors scrubbed, an exception's text not shown.
      run.opaque_errors_ = true;
      cmdatl::driver::ScrubbedSession<atl::BlockingSession<atl::mock::MockClient>> opaque(session);
      code = cmdatl::driver::run_account<false, false>(
        run, *snapshot.config_, runtest::Program(run.ids_), opaque, opaque, make_clock
      );
    } else if (own_market_data) {
      atl::BlockingSession<atl::mock::MockClient> market_data(client, atl::mock::MockAccount{});
      code = cmdatl::driver::run_account<false, false>(
        run, *snapshot.config_, runtest::Program(run.ids_), session, market_data, make_clock
      );
    } else {
      code = cmdatl::driver::run_account<false, false>(
        run, *snapshot.config_, runtest::Program(run.ids_), session, session, make_clock
      );
    }
    // What the market holds after the run and what the program read, for the test to read.
    json::object held;
    if (const auto holdings = market.holdings()) {
      for (const auto& position : holdings.value().positions_) {
        held[position.instrument_.symbol_] = position.quantity_.str();
      }
    }
    json::array read;
    for (const auto& net : runtest::script().held_) {
      read.push_back(json::value(net));
    }
    json::array working;
    for (const auto& row : market.working_orders().orders_) {
      working.push_back(json::value(row.order_.instrument_.symbol_));
    }
    std::FILE* after = std::fopen(after_path.c_str(), "w");
    if (after != nullptr) {
      std::fputs(
        json::serialize(json::object{{"held", held}, {"read", read}, {"working", working}, {"masks", masks}}).c_str(),
        after
      );
      std::fclose(after);
    }
    std::fflush(nullptr);
    ::_exit(code);
  }
  int status = 0;
  REQUIRE(::waitpid(pid, &status, 0) == pid);
  REQUIRE(WIFEXITED(status));
  Ran ran;
  ran.exit_ = WEXITSTATUS(status);
  const auto text = slurp(reply_path);
  INFO("stdout: " << text);
  std::size_t start = 0;
  while (start < text.size()) {
    const auto end = text.find('\n', start);
    const auto line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (!line.empty()) {
      auto object = json::parse(line).as_object();
      if (object.contains("event")) {
        ran.events_.push_back(std::move(object));
      } else {
        ran.reply_ = std::move(object);
      }
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  if (std::filesystem::exists(after_path)) {
    const auto after = json::parse(slurp(after_path)).as_object();
    ran.held_after_ = after.at("held").as_object();
    for (const auto& symbol : after.at("working").as_array()) {
      ran.working_after_.emplace_back(symbol.as_string());
    }
    std::sort(ran.working_after_.begin(), ran.working_after_.end());
    for (const auto& net : after.at("read").as_array()) {
      ran.program_held_.emplace_back(net.as_string());
    }
    const auto& masks = after.at("masks").as_object();
    if (!masks.empty()) {
      ran.worker_blocked_ = masks.at("worker").as_int64() == 3;
      ran.run_blocked_ = masks.at("run").as_int64() != 0;
    }
  }
  return ran;
}

/**
 * @brief Parses a reply written on a child's stdout: its last line.
 * @param path The file.
 * @return The reply.
 */
json::object last_reply(const std::filesystem::path& path) {
  const auto text = slurp(path);
  INFO("stdout: " << text);
  auto end = text.find_last_not_of('\n');
  REQUIRE(end != std::string::npos);
  const auto start = text.rfind('\n', end);
  return json::parse(text.substr(start == std::string::npos ? 0 : start + 1, end + 1)).as_object();
}

/**
 * @brief The broker folder's `identify` in a child, on the fixture's operator file and a login, on a fresh mock market.
 * @param fixture The fixture.
 * @param login The login.
 * @param number Set to the account the run would trade, when it is not refused.
 * @return The reply when refused, else an empty object.
 */
json::object identify_child(const PaperFixture& fixture, const std::string& login, std::string& number) {
  const auto out = fixture.dir() / "identify.out";
  std::fflush(nullptr);
  const pid_t pid = ::fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    ::alarm(60);
    const int fd = ::open(out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(fd, STDOUT_FILENO);
    ::close(fd);
    const auto series = runtest::bars_of("005930", 10, atl::BarInterval{1, atl::BarUnit::DAY});
    atl::mock::MarketSettings settings;
    atl::mock::Market market({series}, settings);
    cmdatl_adapter::market() = &market;
    const auto snapshot = cmdatl::load_operator_config();
    if (snapshot.state_ != cmdatl::ConfigSnapshot::State::OK) {
      ::_exit(90);
    }
    auto effective = *snapshot.config_;
    std::string market_data;
    cmdatl::driver::UserAccountBroker broker;
    const auto refused =
      broker.identify(json::object{{"env", "mockbroker"}}, *snapshot.config_, {login}, effective, market_data);
    if (!refused) {
      std::printf("%s\n", json::serialize(json::object{{"number", effective.number_}}).c_str());
    }
    std::fflush(nullptr);
    ::_exit(refused ? *refused : 0);
  }
  int status = 0;
  REQUIRE(::waitpid(pid, &status, 0) == pid);
  REQUIRE(WIFEXITED(status));
  REQUIRE(WEXITSTATUS(status) != 90);
  auto reply = last_reply(out);
  if (WEXITSTATUS(status) == 0) {
    number = std::string(reply.at("number").as_string());
    return {};
  }
  return reply;
}

/**
 * @brief Runs a built account driver with a login on descriptor 3 and the fixture's operator file.
 * @param fixture The fixture.
 * @param driver The driver.
 * @param login The login.
 * @param extra More arguments; by default the options `cmdatl run` hands an account's driver, none.
 * @return The exit and the reply.
 */
std::pair<int, json::object> driver_child(
  const PaperFixture& fixture, const std::string& driver, const std::string& login,
  const std::vector<std::string>& extra = {"run.options={}"}
) {
  std::vector<std::string> args{driver, "run.id=r0123456789ab", "replay.market=kr"};
  args.insert(args.end(), extra.begin(), extra.end());
  std::vector<char*> argv;
  for (auto& arg : args) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);
  const auto out = fixture.dir() / "driver.out";
  std::fflush(nullptr);
  const pid_t pid = ::fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    ::alarm(60);
    const int fd = ::open(out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(fd, STDOUT_FILENO);
    ::close(fd);
    const auto payload = cmdatl::sys::frame_credentials({login});
    if (!payload || cmdatl::sys::stage_credentials(*payload) != 0) {
      ::_exit(91);
    }
    ::setenv("CMDATL_CONFIG", fixture.config().c_str(), 1);
    ::execv(driver.c_str(), argv.data());
    ::_exit(92);
  }
  int status = 0;
  REQUIRE(::waitpid(pid, &status, 0) == pid);
  REQUIRE(WIFEXITED(status));
  REQUIRE(WEXITSTATUS(status) < 90);
  return {WEXITSTATUS(status), last_reply(out)};
}

/**
 * @brief The operator's file for a broker folder's real account.
 * @param broker The broker's name.
 * @param number The account's number, or empty for none.
 * @param adapter The folder, or empty for the fixture folder of that name the test drivers are built from.
 * @return The text.
 */
std::string folder_config(const std::string& broker, const std::string& number = "", const std::string& adapter = "") {
  const auto folder =
    adapter.empty() ? std::string(CMDATL_SOURCE_DIR) + "/tests/fixtures/adapters/" + broker + "/adapter" : adapter;
  std::string text = "[account]\nbroker = \"" + broker + "\"\nadapter = \"" + folder + "\"\nenv = \"real\"\n";
  if (!number.empty()) {
    text += "number = \"" + number + "\"\n";
  }
  return text +
    "\n[limits]\nsymbols = [\"005930\"]\nposition = { \"005930\" = 100 }\norder_value = 5000000\ndaily_orders = 3\n";
}

/**
 * @brief The fixture's account directory for the KIS demo account.
 * @param fixture The fixture.
 * @return The directory.
 */
std::filesystem::path kis_account_dir(const PaperFixture& fixture) {
  return fixture.dir() / "state" / "cmdatl" / "accounts" / "kis-demo-12345678-01";
}

/**
 * @brief Sets the script: one decision, a target of `target` shares at the close, on the second bar.
 * @param target The target.
 */
void one_decision(std::int64_t target = 1) {
  runtest::script() = runtest::Script{};
  runtest::script().decisions_ = {{2, runtest::Decision{target, "1"}}};
}

/**
 * @brief Sets the script: one decision on the second bar, a target of `target` shares as a sell limit 3 % above the
 *   close, which rests; and a signal on the third bar, for a run whose order is refused and never rests.
 * @param target The target.
 */
void one_sell(std::int64_t target) {
  runtest::script() = runtest::Script{};
  runtest::script().decisions_ = {{2, runtest::Decision{target, "1.03"}}};
  runtest::script().actions_[3] = [] {
    ::raise(SIGINT);
  };
}

/** @brief KIS's refusal of a read for its per-second rate (`EGW00201`), as the client classifies it. */
atl::BrokerError rate_refusal() {
  atl::BrokerError error;
  error.category_ = atl::ErrorCategory::RATE_LIMIT;
  error.http_status_ = 500;
  error.broker_code_ = "EGW00201";
  error.message_ = "{rt_cd:1, msg_cd:EGW00201}";
  return error;
}

/** @brief KIS's refusal of a second access token within a minute (`EGW00133`), as the client reports it on a read. */
atl::BrokerError token_refusal() {
  atl::BrokerError error;
  error.category_ = atl::ErrorCategory::AUTHENTICATION;
  error.reached_broker_ = false;
  error.http_status_ = 403;
  error.broker_code_ = "EGW00133";
  error.message_ = "{error_code:EGW00133}";
  return error;
}

/**
 * @brief A sleep hook that adds each slice slept before the run's start line to the fixture's `slept` file.
 * @param fixture The fixture.
 * @return The hook, for `run_account_child`.
 */
std::function<void(std::chrono::nanoseconds)> sleeps_before_start(const PaperFixture& fixture) {
  const auto dir = fixture.dir();
  return [dir](std::chrono::nanoseconds duration) {
    if (slurp(dir / "account.reply").find("\"event\":\"start\"") == std::string::npos) {
      std::ofstream(dir / "slept", std::ios::app) << duration.count() << '\n';
    }
  };
}

/**
 * @brief A `before` that buys shares at the market and lets a day pass, so the account holds them when the run starts.
 * @param symbol The symbol.
 * @param quantity How many.
 * @return The hook.
 */
std::function<void(atl::mock::Market&, atl::mock::MockClient&, atl::BlockingSession<atl::mock::MockClient>&)> holding(
  const std::string& symbol, std::int64_t quantity
) {
  return [symbol, quantity](atl::mock::Market& market, atl::mock::MockClient&, auto& session) {
    atl::OrderRequest order;
    order.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, symbol};
    order.side_ = atl::OrderSide::BUY;
    order.type_ = atl::OrderType::MARKET;
    order.quantity_ = atl::Decimal64(quantity, 0);
    REQUIRE(session.place(order));
    market.advance_to(market.now() + std::chrono::hours(24));
  };
}

/**
 * @brief The operator's file capping 005930 at one share, with an order value.
 * @param order_value The order value, in won.
 * @return The text.
 */
std::string capped_config(const std::string& order_value) {
  auto text = kis_config();
  text.replace(text.find("\"005930\" = 100"), 14, "\"005930\" = 1");
  text.replace(text.find("order_value = 5000000"), 21, "order_value = " + order_value);
  return text;
}

/**
 * @brief The start line's holdings of a symbol.
 * @param ran The run.
 * @param symbol The symbol.
 * @return The quantity, as the start line writes it.
 */
std::string held_at_start(const Ran& ran, const std::string& symbol) {
  return std::string(ran.events_.front().at("holdings_at_start").as_object().at(symbol).as_string());
}

/**
 * @brief The seconds slept before the start line, from the fixture's `slept` file.
 * @param fixture The fixture.
 * @return The seconds.
 */
long long slept_before_start(const PaperFixture& fixture) {
  std::ifstream in(fixture.dir() / "slept");
  long long total = 0;
  long long nanoseconds = 0;
  while (in >> nanoseconds) {
    total += nanoseconds;
  }
  return total / 1000000000LL;
}

/**
 * @brief The `next` of a reply's error.
 * @param ran The run.
 * @return It.
 */
std::string next_of_reply(const Ran& ran) {
  return std::string(ran.reply_.at("error").as_object().at("next").as_string());
}

} // namespace

TEST_CASE("an account run places at its first decision, withdraws on a signal, and ends clean") {
  // Once more with the order stream asked for: a worker thread alive, which must never take the stop signal.
  for (const bool stream : {false, true}) {
    INFO((stream ? "with a stream" : "without a stream"));
    PaperFixture fixture;
    fixture.write_config(kis_config());
    fixture.arm();
    one_decision();
    const auto ran = run_account_child(fixture, {}, false, {}, false, false, 0, {}, stream);
    CHECK(ran.exit_ == 0);
    CHECK(code_of(ran).empty());
    REQUIRE(!ran.events_.empty());
    const auto& start = ran.events_.front();
    CHECK(start.at("event").as_string() == "start");
    CHECK(start.at("account").as_string() == "kis-demo-12345678-01");
    CHECK(start.at("orders_left_today").as_int64() == 3);
    CHECK(start.at("holdings_at_start").as_object().size() == 1);
    CHECK(held_at_start(ran, "005930") == "0");
    const auto placed = events_of(ran, "placed");
    REQUIRE(placed.size() == 1);
    // Withdrawn at the signal: its end names the placement, nothing filled, the cancellation acknowledged.
    CHECK(events_of(ran, "filled").empty());
    const auto ended = events_of(ran, "ended");
    REQUIRE(ended.size() == 1);
    CHECK(ended.front().at("order_id") == placed.front().at("order_id"));
    CHECK(ended.front().at("quantity").as_string() == "1");
    CHECK(ended.front().at("cancel_acknowledged").as_bool());
    CHECK(ended.front().at("acknowledged").as_bool());
    // The heartbeat names what the loop last read, each with its time.
    const auto beats = events_of(ran, "heartbeat");
    REQUIRE(!beats.empty());
    CHECK(beats.front().contains("phase"));
    CHECK(beats.front().at("holdings").is_object());
    CHECK(beats.front().at("holdings").as_object().contains("read_at"));
    CHECK(ran.reply_.at("stopped").as_string() == "signal");
    CHECK(ran.reply_.at("outcome").as_string() == "clean");
    CHECK(ran.reply_.at("owed_at_end").as_array().empty());
    CHECK(ran.reply_.at("holdings_at_end").as_object().at("005930").as_string() == "0");
    CHECK(ran.reply_.at("holdings_at_end_error").is_null());
    // The account's journal, kept for the next run.
    CHECK(std::filesystem::exists(kis_account_dir(fixture) / "journal.jsonl"));
    if (!stream) {
      CHECK(start.at("order_stream").is_null());
      CHECK(start.at("trade_stream").is_null());
      CHECK(!beats.front().contains("order_stream"));
      CHECK(!beats.front().contains("trade_stream"));
      CHECK(events_of(ran, "order_stream").empty());
      // Asked where there is none (Toss, a broker folder): the start says so with a fixed reason, and so does the
      // heartbeat.
      json::object none;
      cmdatl::driver::stream_start_fields("none", cmdatl::driver::NO_FOLDER_STREAM, none);
      CHECK(none.at("order_stream").as_string() == "none");
      CHECK(none.at("order_stream_reason").as_string() == cmdatl::driver::NO_FOLDER_STREAM);
      CHECK(cmdatl::driver::StreamReport("none").state() == "none");
      continue;
    }
    CHECK(start.at("order_stream").as_string() == "starting");
    CHECK(start.at("order_stream_warning").as_string() == "the test's warning");
    CHECK(beats.front().contains("order_stream"));
    // Subscribed at the first readiness the run saw, then the give-up once, under a fixed code: never the inbox's text.
    const auto said = events_of(ran, "order_stream");
    REQUIRE(said.size() == 2);
    CHECK(said[0].at("state").as_string() == "subscribed");
    CHECK(said[1].at("state").as_string() == "gave_up");
    CHECK(said[1].at("reason").as_string() == "failed");
    CHECK(said[1].at("message").as_string() == cmdatl::driver::STREAM_FAILED.message_);
    CHECK(slurp(fixture.dir() / "account.reply").find("sentinel-7f3a") == std::string::npos);
    CHECK(slurp(fixture.dir() / "account.stderr").find("sentinel-7f3a") == std::string::npos);
    // The worker took the run thread's mask with the stop signals blocked; the run thread's own mask was restored.
    CHECK(ran.worker_blocked_);
    CHECK(!ran.run_blocked_);
  }
}

TEST_CASE("an account run with trades places nothing until every lane is acknowledged and withdraws without them") {
  // Never acknowledged: refused at the boundary, then withdrawn 60 s after the start. Given up: withdrawn at once.
  for (const int mode : {1, 2}) {
    const std::string reason = mode == 1 ? "trade_stream_not_ready" : "trade_stream_gave_up";
    INFO(reason);
    PaperFixture fixture;
    fixture.write_config(kis_config());
    fixture.arm();
    one_decision();
    trades_mode() = mode;
    const auto ran = run_account_child(fixture, {}, false, {}, false, false, 0, {}, true);
    trades_mode() = 0;
    CHECK(ran.exit_ == 0);
    CHECK(events_of(ran, "placed").empty());
    CHECK(ran.working_after_.empty());
    CHECK(ran.reply_.at("stopped").as_string() == reason);
    const auto stops = events_of(ran, "stop");
    REQUIRE(stops.size() == 1);
    CHECK(stops.front().at("reason").as_string() == reason);
    CHECK(stops.front().at("intent").as_string() == "withdraw");
    if (mode == 1) {
      const auto refused = events_of(ran, "refused");
      REQUIRE(!refused.empty());
      CHECK(refused.front().at("reason").as_string() == reason);
    }
    // The start, the heartbeat and the end say the trades' state; a give-up is said once, under a fixed code.
    REQUIRE(!ran.events_.empty());
    CHECK(ran.events_.front().at("trade_stream").as_string() == "starting");
    const auto said = events_of(ran, "trade_stream");
    const auto ends = events_of(ran, "end");
    REQUIRE(ends.size() == 1);
    CHECK(ends.front().at("flow_minutes").at("attached").as_int64() == 0);
    if (mode == 1) {
      CHECK(said.empty());
      CHECK(ends.front().at("trade_stream").as_string() == "connecting");
      const auto beats = events_of(ran, "heartbeat");
      REQUIRE(!beats.empty());
      CHECK(beats.front().at("trade_stream").as_string() == "connecting");
      CHECK(beats.front().at("flow_minutes").at("missing").as_int64() == 0);
    } else {
      REQUIRE(said.size() == 1);
      CHECK(said.front().at("state").as_string() == "gave_up");
      CHECK(said.front().at("reason").as_string() == "failed");
      CHECK(said.front().at("message").as_string() == cmdatl::driver::TRADES_FAILED.message_);
      CHECK(ends.front().at("trade_stream").as_string() == "gave_up");
    }
  }
  // The library's fixed reasons, each under its code; any other text is `failed`.
  CHECK(
    std::string(cmdatl::driver::trade_stream_reason("Kiwoom refused the trade registration (REG of 0B)").code_) ==
    "refused"
  );
  CHECK(std::string(cmdatl::driver::trade_stream_reason("the test's give-up").code_) == "failed");
}

TEST_CASE("an account run with books places only on ready books, says a bar without a top, and records") {
  for (const int mode : {1, 2, 3, 4, 5, 6, 7}) {
    INFO("mode " << mode);
    PaperFixture fixture;
    fixture.write_config(kis_config());
    fixture.arm();
    runtest::script() = runtest::Script{};
    runtest::script().warmup_ = 10;
    // A buy of one from flat; with two held (6), a sell of one, resting above the price.
    runtest::script().decisions_ = {{10, mode == 6 ? runtest::Decision{1, "1.03"} : runtest::Decision{1, "0.98"}}};
    books_mode() = mode;
    // Before the placement's quote: a usable book (2, 5, 7), or the give-up (3; also 4, which places regardless).
    static atl::mock::Market* market_seen = nullptr;
    const auto before = [mode](atl::mock::Market& market, atl::mock::MockClient&, auto& session) {
      market_seen = &market;
      if (mode == 6) {
        atl::OrderRequest order;
        order.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, "005930"};
        order.side_ = atl::OrderSide::BUY;
        order.type_ = atl::OrderType::MARKET;
        order.quantity_ = atl::Decimal64(2, 0);
        REQUIRE(session.place(order));
        // Filled against the next minute, once it ends.
        market.advance_to(market.now() + std::chrono::seconds(90));
      }
      static_cast<ReadHooked&>(session).before_quote_ = [mode]() {
        if (live_books() == nullptr) {
          return;
        }
        if (mode == 3 || mode == 4) {
          live_books()->give_up("the test's give-up");
        } else if (mode == 2 || mode == 5 || mode == 7) {
          live_books()->put(0, book_of());
        }
      };
    };
    // A run that places stops on the resting order; one that cannot, after 1500 slices.
    const int started = slices_slept().load();
    const auto ran = run_account_child(fixture, before, false, {}, false, true, 0, [started]() {
      return (market_seen != nullptr && !market_seen->working_orders().orders_.empty()) ||
        slices_slept().load() - started > 1500;
    });
    books_mode() = 0;
    INFO("exit " << ran.exit_ << ", reply: " << json::serialize(ran.reply_));
    REQUIRE(!ran.events_.empty());
    const auto& start = ran.events_.front();
    CHECK(start.at("depth_stream").as_string() == "starting");
    const auto said = events_of(ran, "depth_stream");
    REQUIRE(!said.empty());
    CHECK(said.front().at("state").as_string() == "subscribed");
    const auto ends = events_of(ran, "end");
    REQUIRE(ends.size() == 1);
    const auto placed = events_of(ran, "placed");
    const auto refused = events_of(ran, "refused");
    if (mode <= 3 || mode >= 6) {
      CHECK(start.at("depth_record").is_null());
      // Bars from 2024 end before any book of the test's clock: each live bar is without a top, the first said once.
      const auto missing = events_of(ran, "book_missing");
      REQUIRE(missing.size() == 1);
      CHECK(missing.front().at("symbol").as_string() == "005930");
      CHECK(ends.front().at("book_bars").at("attached").as_int64() == 0);
      CHECK(ends.front().at("book_bars").at("missing").as_int64() >= 1);
    }
    if (mode == 1) {
      // Never ready: refused at the boundary, nothing sent, no withdrawal of its own.
      CHECK(placed.empty());
      REQUIRE(!refused.empty());
      CHECK(refused.front().at("reason").as_string() == "depth_stream_not_ready");
      CHECK(ran.reply_.at("stopped").as_string() == "signal");
      CHECK(ends.front().at("depth_stream").as_string() == "subscribed");
    } else if (mode == 6) {
      // Not ready, holding two: the sell of one only reduces the position, so it goes; nothing refused.
      CHECK(held_at_start(ran, "005930") == "2");
      REQUIRE(placed.size() == 1);
      CHECK(placed.front().at("side").as_string() == "sell");
      CHECK(refused.empty());
      CHECK(ran.reply_.at("stopped").as_string() == "signal");
    } else if (mode == 2 || mode == 7) {
      // Ready at the placement: the bar without a top is said before it. Trades nobody asked for hold nothing back (7).
      REQUIRE(placed.size() == 1);
      std::size_t missing_at = 0;
      std::size_t placed_at = 0;
      for (std::size_t i = 0; i < ran.events_.size(); ++i) {
        const auto& kind = ran.events_[i].at("event").as_string();
        missing_at = kind == "book_missing" ? i : missing_at;
        placed_at = kind == "placed" ? i : placed_at;
      }
      CHECK(missing_at < placed_at);
      CHECK(ran.reply_.at("stopped").as_string() == "signal");
      CHECK(ran.reply_.at("outcome").as_string() == "clean");
      CHECK(start.at("trade_stream").is_null());
      CHECK(!ends.front().contains("flow_minutes"));
    } else if (mode == 3) {
      // Given up at the placement: refused, then withdrawn, the give-up said once under a fixed code.
      CHECK(placed.empty());
      REQUIRE(!refused.empty());
      CHECK(refused.front().at("reason").as_string() == "stopping");
      CHECK(ran.reply_.at("stopped").as_string() == "depth_stream_gave_up");
      const auto stops = events_of(ran, "stop");
      REQUIRE(!stops.empty());
      CHECK(stops.front().at("intent").as_string() == "withdraw");
      REQUIRE(said.size() == 2);
      CHECK(said[1].at("state").as_string() == "gave_up");
      CHECK(said[1].at("reason").as_string() == "failed");
      CHECK(ends.front().at("depth_stream").as_string() == "gave_up");
    } else {
      // Only recording: no gate, the give-up said and the run going on; no book counts for a program without books.
      CHECK(placed.size() == 1);
      CHECK(ran.reply_.at("stopped").as_string() == "signal");
      CHECK(!ends.front().contains("book_bars"));
      CHECK(events_of(ran, "book_missing").empty());
      const auto record = fixture.dir() / "books.jsonl";
      if (mode == 4) {
        CHECK(start.at("depth_record").as_string() == record.string());
        CHECK(events_of(ran, "depth_record").empty());
        REQUIRE(std::filesystem::exists(record));
        CHECK(
          (std::filesystem::status(record).permissions() & std::filesystem::perms::all) ==
          (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write)
        );
        const auto line = json::parse(slurp(record).substr(0, slurp(record).find('\n'))).as_object();
        CHECK(line.at("symbol").as_string() == "005930");
        CHECK(line.at("sequence").as_int64() == 1);
        CHECK(line.at("bids").as_array().at(0).as_array().at(0).as_string() == "70000");
        CHECK(line.at("valid_until").is_null());
      } else {
        // A failed open is said once, and the run goes on.
        const auto stopped = events_of(ran, "depth_record");
        REQUIRE(stopped.size() == 1);
        CHECK(stopped.front().at("reason").as_string() == "open");
        CHECK(!std::filesystem::exists(record));
      }
    }
  }
  CHECK(
    std::string(cmdatl::driver::depth_stream_reason("the Kiwoom depth stream has no symbols").code_) == "no_symbols"
  );
  CHECK(std::string(cmdatl::driver::depth_stream_reason("the test's give-up").code_) == "failed");
  // Only a sell of at most a long holding, or a buy of at most a short one, reduces; an unknown position never does.
  atl::OrderRequest sell;
  sell.side_ = atl::OrderSide::SELL;
  sell.quantity_ = atl::Decimal64(2, 0);
  CHECK(cmdatl::driver::reduces_position(sell, atl::Decimal64(2, 0)));
  CHECK(!cmdatl::driver::reduces_position(sell, atl::Decimal64(1, 0)));
  CHECK(!cmdatl::driver::reduces_position(sell, std::nullopt));
  auto buy = sell;
  buy.side_ = atl::OrderSide::BUY;
  CHECK(!cmdatl::driver::reduces_position(buy, atl::Decimal64(2, 0)));
  CHECK(cmdatl::driver::reduces_position(buy, atl::Decimal64(-3, 0)));
}

TEST_CASE("an account run on minute bars warms up on the minutes so far and places on a live bar") {
  // Started at 09:05:30 with a warm-up of ten bars: the first read holds five closed minutes, fed as history; the run
  // decides on the tenth, the 09:09 minute, at the first poll after it ends, polling bars every ten seconds.
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  runtest::script() = runtest::Script{};
  runtest::script().warmup_ = 10;
  runtest::script().decisions_ = {{10, runtest::Decision{1, "0.98"}}};
  const auto ran = run_account_child(fixture, {}, false, {}, false, true);
  CHECK(ran.exit_ == 0);
  REQUIRE(!ran.events_.empty());
  CHECK(ran.events_.front().at("interval").as_string() == "1m");
  const auto placed = events_of(ran, "placed");
  REQUIRE(placed.size() == 1);
  CHECK(placed.front().at("at").as_string() == "2024-03-25T09:10:00+09:00");
  CHECK(ran.reply_.at("outcome").as_string() == "clean");
}

TEST_CASE("an account run refuses a minute decision whose boundary reads cross into the next session") {
  // Both phases permitted. The 08:58 pre-open minute decides at the first poll after 08:59; the boundary's calendar read
  // before the placement ends at 09:00:01, in the regular session: refused there, nothing sent.
  PaperFixture fixture;
  fixture.write_config(kis_config() + "phases = [\"pre_open\", \"open\"]\n");
  fixture.arm();
  runtest::script() = runtest::Script{};
  runtest::script().warmup_ = 9;
  runtest::script().decisions_ = {{9, runtest::Decision{1, "0.98"}}};
  static atl::mock::Market* market_now = nullptr;
  const auto open = std::chrono::system_clock::time_point{} + std::chrono::hours(24 * 19807);
  const auto before = [open](atl::mock::Market& market, atl::mock::MockClient&, auto& session) {
    market_now = &market;
    auto& hooked = static_cast<ReadHooked&>(session);
    auto quoted = std::make_shared<bool>(false);
    hooked.before_quote_ = [quoted]() {
      *quoted = true;
    };
    hooked.before_calendar_ = [quoted, &market, open]() {
      if (*quoted && market.now() < open) {
        market.advance_to(open + std::chrono::seconds(1));
      }
    };
  };
  // Stopped once the run has passed the open.
  const auto on_sleep = [open](std::chrono::nanoseconds) {
    if (market_now != nullptr && market_now->now() > open + std::chrono::minutes(1)) {
      ::raise(SIGINT);
    }
  };
  const auto ran = run_account_child(fixture, before, false, on_sleep, false, true, -10);
  CHECK(ran.exit_ == 0);
  CHECK(events_of(ran, "placed").empty());
  const auto refused = events_of(ran, "refused");
  REQUIRE(refused.size() == 1);
  CHECK(refused.front().at("reason").as_string() == "session");
}

TEST_CASE("an account run signalled while it waits for the account ends 130 with no start and no read") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  const auto dir = kis_account_dir(fixture);
  std::filesystem::create_directories(dir);
  spit(dir / "owner.json", "{\"role\":\"agent\",\"pid\":1,\"what\":\"order plan 005930\"}\n");
  // Another process holds the lock until the test kills it.
  int out[2];
  REQUIRE(::pipe(out) == 0);
  const pid_t holder = ::fork();
  REQUIRE(holder >= 0);
  if (holder == 0) {
    ::dup2(out[1], STDOUT_FILENO);
    ::execl(CMDATL_HOLD_LOCK, CMDATL_HOLD_LOCK, dir.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  ::close(out[1]);
  char held[64] = {};
  REQUIRE(::read(out[0], held, sizeof(held)) > 0);
  ::close(out[0]);
  const auto err = fixture.dir() / "account.stderr";
  const auto ran = run_account_child(fixture, [err](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
    // Any read would answer this fault, and end the run otherwise than interrupted.
    for (const auto call : {atl::mock::Call::WORKING_ORDERS, atl::mock::Call::HOLDINGS}) {
      atl::BrokerError error;
      error.category_ = atl::ErrorCategory::TRANSPORT;
      error.broker_code_ = "read-made";
      client.fail_next(call, error, 5);
    }
    // SIGINT to the thread that waits (this one, which runs the command, SIGINT unblocked), once it says it waits.
    sigset_t interrupt;
    sigemptyset(&interrupt);
    sigaddset(&interrupt, SIGINT);
    ::pthread_sigmask(SIG_UNBLOCK, &interrupt, nullptr);
    std::thread([err, command = ::pthread_self()] {
      while (slurp(err).find("waiting for the account") == std::string::npos) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      ::pthread_kill(command, SIGINT);
    }).detach();
  });
  ::kill(holder, SIGKILL);
  ::waitpid(holder, nullptr, 0);
  CHECK(ran.exit_ == 130);
  CHECK(code_of(ran) == "interrupted");
  CHECK(events_of(ran, "start").empty());
  const auto text = slurp(err);
  CHECK(text.find("waiting for the account") != std::string::npos);
  CHECK(text.find("read-made") == std::string::npos);
  CHECK(!std::filesystem::exists(dir / "journal.jsonl"));
}

TEST_CASE("an account run carries today's order allowance across runs through the account's journal") {
  PaperFixture fixture;
  fixture.write_config(kis_config(1));
  fixture.arm();
  one_decision();
  const auto first = run_account_child(fixture);
  REQUIRE(first.exit_ == 0);
  CHECK(events_of(first, "placed").size() == 1);
  one_decision();
  const auto second = run_account_child(fixture);
  CHECK(second.exit_ == 3);
  CHECK(code_of(second) == "refused.daily_order_limit");
  CHECK(events_of(second, "start").empty());
}

TEST_CASE("an account run refuses to start with an order resting anywhere on the account, and sends nothing") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  const auto ran = run_account_child(
    fixture, [](atl::mock::Market&, atl::mock::MockClient&, atl::BlockingSession<atl::mock::MockClient>& s) {
      atl::OrderRequest order;
      // Another symbol of the account, far below the market: it rests, and the run would not withdraw it.
      order.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, "000660"};
      order.side_ = atl::OrderSide::BUY;
      order.type_ = atl::OrderType::LIMIT;
      order.quantity_ = atl::Decimal64(1, 0);
      order.price_ = atl::Decimal64(60000, 0);
      REQUIRE(s.place(order));
    }
  );
  CHECK(ran.exit_ == 3);
  CHECK(code_of(ran) == "refused.orders_resting");
  CHECK(events_of(ran, "start").empty());
  CHECK(!std::filesystem::exists(kis_account_dir(fixture) / "journal.jsonl"));
}

TEST_CASE("an account run withdraws only its own order at a signal and names the orders it did not place") {
  // Once the run's own buy rests, two orders arrive as from the broker's app, far below the market: one on the run's
  // symbol, one on another. The signal comes half a minute later, after the run has listed them; just before it, the
  // journal is made unreadable when `unreadable` says so.
  const auto run_beside_app_orders = [](const PaperFixture& fixture, bool unreadable) {
    atl::mock::Market* market = nullptr;
    atl::BlockingSession<atl::mock::MockClient>* app = nullptr;
    std::optional<std::chrono::system_clock::time_point> placed_at;
    const auto journal = kis_account_dir(fixture) / "journal.jsonl";
    return run_account_child(
      fixture,
      [&](atl::mock::Market& m, atl::mock::MockClient&, atl::BlockingSession<atl::mock::MockClient>& s) {
        market = &m;
        app = &s;
      },
      false,
      [&](std::chrono::nanoseconds) {
        if (placed_at || market->working_orders().orders_.empty()) {
          return;
        }
        for (const char* symbol : {"005930", "000660"}) {
          atl::OrderRequest order;
          order.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, symbol};
          order.side_ = atl::OrderSide::BUY;
          order.type_ = atl::OrderType::LIMIT;
          order.quantity_ = atl::Decimal64(1, 0);
          order.price_ = atl::Decimal64(60000, 0);
          REQUIRE(app->place(order));
        }
        placed_at = market->now();
      },
      false, false, 0,
      [&] {
        if (!placed_at || market->now() < *placed_at + std::chrono::seconds(30)) {
          return false;
        }
        if (unreadable) {
          std::filesystem::permissions(journal, std::filesystem::perms::none);
        }
        return true;
      }
    );
  };
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  const auto ran = run_beside_app_orders(fixture, false);
  INFO(json::serialize(ran.reply_));
  CHECK(ran.exit_ == 0);
  CHECK(ran.reply_.at("outcome").as_string() == "clean");
  CHECK(ran.reply_.at("stopped").as_string() == "signal");
  CHECK(events_of(ran, "placed").size() == 1);
  CHECK(ran.reply_.at("refused").at("not_owned").as_int64() == 2);
  // Its own buy is withdrawn; the two others rest, named in the reply and the end line.
  CHECK(ran.working_after_ == std::vector<std::string>{"000660", "005930"});
  const auto& left = ran.reply_.at("left_resting").as_array();
  REQUIRE(left.size() == 2);
  std::vector<std::string> named;
  for (const auto& row : left) {
    CHECK(row.at("price").as_string() == "60000");
    CHECK(row.at("currency").as_string() == "KRW");
    named.emplace_back(row.at("symbol").as_string());
  }
  std::sort(named.begin(), named.end());
  CHECK(named == ran.working_after_);
  const auto ends = events_of(ran, "end");
  REQUIRE(ends.size() == 1);
  CHECK(ends.front().at("left_resting") == ran.reply_.at("left_resting"));

  // With the journal unreadable nothing can be shown to be the run's or another's: nothing is withdrawn, and the run
  // ends unknown with nothing named.
  PaperFixture broken;
  broken.write_config(kis_config());
  broken.arm();
  one_decision();
  const auto unknown = run_beside_app_orders(broken, true);
  INFO(json::serialize(unknown.reply_));
  CHECK(unknown.exit_ == 4);
  CHECK(code_of(unknown) == "unknown.closing_incomplete");
  CHECK(unknown.reply_.at("refused").at("not_owned").as_int64() == 3);
  CHECK(unknown.working_after_ == std::vector<std::string>{"000660", "005930", "005930"});
  CHECK(unknown.reply_.at("left_resting").is_null());
}

TEST_CASE("an account run starts holding one of its symbols and sends nothing for a target it holds") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_sell(1);
  const auto ran = run_account_child(fixture, holding("005930", 1));
  CHECK(ran.exit_ == 0);
  CHECK(code_of(ran).empty());
  REQUIRE(!ran.events_.empty());
  CHECK(held_at_start(ran, "005930") == "1");
  CHECK(events_of(ran, "placed").empty());
  CHECK(ran.reply_.at("holdings_at_end").as_object().at("005930").as_string() == "1");
  CHECK(ran.reply_.at("outcome").as_string() == "clean");
}

TEST_CASE("an account run sells shares the account held before it started") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_sell(1);
  const auto ran = run_account_child(fixture, holding("005930", 2));
  CHECK(ran.exit_ == 0);
  REQUIRE(!ran.events_.empty());
  CHECK(held_at_start(ran, "005930") == "2");
  const auto placed = events_of(ran, "placed");
  REQUIRE(placed.size() == 1);
  CHECK(placed.front().at("side").as_string() == "sell");
  CHECK(placed.front().at("quantity").as_string() == "1");
}

TEST_CASE("an account run holding more than its cap sells only by one order that brings it within the cap") {
  PaperFixture fixture;
  fixture.arm();
  const auto placed_sells = [](const auto& ran) {
    std::vector<std::string> quantities;
    for (const auto& event : events_of(ran, "placed")) {
      CHECK(event.at("side").as_string() == "sell");
      quantities.emplace_back(event.at("quantity").as_string());
    }
    return quantities;
  };
  const auto guard_refused = [](const auto& ran) {
    return ran.reply_.at("refused").as_object().at("guard").as_int64();
  };
  // Held 3, capped at 1: a sell to 2 leaves more than the cap, and the guard refuses it.
  fixture.write_config(capped_config("1000000"));
  one_sell(2);
  auto ran = run_account_child(fixture, holding("005930", 3));
  CHECK(ran.exit_ == 0);
  REQUIRE(!ran.events_.empty());
  CHECK(held_at_start(ran, "005930") == "3");
  CHECK(ran.events_.front().at("cap").as_string() == "1");
  CHECK(placed_sells(ran).empty());
  CHECK(guard_refused(ran) >= 1);
  CHECK(ran.held_after_.at("005930").as_string() == "3");

  // To the cap, with room for 2 shares an order: one sell of 2.
  // A fresh account: real brokers never give one number twice a day, as fresh mock markets do.
  PaperFixture fixture_2;
  fixture_2.arm();
  fixture_2.write_config(capped_config("200000"));
  one_sell(1);
  ran = run_account_child(fixture_2, holding("005930", 3));
  CHECK(ran.exit_ == 0);
  CHECK(placed_sells(ran) == std::vector<std::string>{"2"});

  // Flat, with room for 3 shares an order: one sell of 3.
  // A fresh account: real brokers never give one number twice a day, as fresh mock markets do.
  PaperFixture fixture_3;
  fixture_3.arm();
  fixture_3.write_config(capped_config("300000"));
  one_sell(0);
  ran = run_account_child(fixture_3, holding("005930", 3));
  CHECK(ran.exit_ == 0);
  CHECK(placed_sells(ran) == std::vector<std::string>{"3"});

  // To the cap, with room for 1 share an order: no order fits, and nothing is placed.
  // A fresh account: real brokers never give one number twice a day, as fresh mock markets do.
  PaperFixture fixture_4;
  fixture_4.arm();
  fixture_4.write_config(capped_config("100000"));
  one_sell(1);
  ran = run_account_child(fixture_4, holding("005930", 3));
  CHECK(ran.exit_ == 0);
  CHECK(placed_sells(ran).empty());
  CHECK(guard_refused(ran) >= 1);
  CHECK(ran.held_after_.at("005930").as_string() == "3");
}

TEST_CASE("an account run leaves another symbol's holding alone and does not list it") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  const auto ran = run_account_child(fixture, holding("000660", 2));
  CHECK(ran.exit_ == 0);
  REQUIRE(!ran.events_.empty());
  const auto& listed = ran.events_.front().at("holdings_at_start").as_object();
  CHECK(listed.size() == 1);
  CHECK(listed.at("005930").as_string() == "0");
  CHECK(events_of(ran, "placed").size() == 1);
  CHECK(ran.reply_.at("stopped").as_string() == "signal");
  CHECK(ran.held_after_.at("000660").as_string() == "2");
}

TEST_CASE("the start's holdings sum every row of an instrument, are 0 without one, and refuse a sum that overflows") {
  using Tag = atl::BlockingSession<atl::mock::MockClient>::BrokerTag;
  const auto id = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, "005930"};
  const auto other = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, "000660"};
  const auto row = [](const atl::InstrumentId& instrument, const atl::Decimal64& quantity) {
    atl::HoldingPosition position;
    position.instrument_ = instrument;
    position.quantity_ = quantity;
    return position;
  };
  const auto split = cmdatl::driver::net_holdings<Tag>(
    {row(id, atl::Decimal64(60, 0)), row(other, atl::Decimal64(7, 0)), row(id, atl::Decimal64(40, 0))}, {id}
  );
  REQUIRE(split);
  CHECK(split->size() == 1);
  CHECK(split->at("005930").as_string() == "100");
  const auto none = cmdatl::driver::net_holdings<Tag>({row(other, atl::Decimal64(7, 0))}, {id});
  REQUIRE(none);
  CHECK(none->at("005930").as_string() == "0");
  const auto huge = atl::Decimal64(std::numeric_limits<std::int64_t>::max(), 0);
  CHECK(!cmdatl::driver::net_holdings<Tag>({row(id, huge), row(id, huge)}, {id}));
}

namespace {
// A session whose holdings and working orders the test sets, for the books' gate's evidence.
struct EvidenceSession {
  using Caps = void;
  using BrokerTag = atl::BlockingSession<atl::mock::MockClient>::BrokerTag;
  using Traits = void;
  using Ref = int;
  std::optional<std::vector<atl::HoldingPosition>> held_;
  std::optional<std::vector<atl::WorkingOrder<BrokerTag>>> working_;
  atl::Result<atl::HoldingsSnapshot> holdings() {
    if (!held_) {
      return atl::BrokerError{};
    }
    atl::HoldingsSnapshot snapshot;
    snapshot.positions_ = *held_;
    return snapshot;
  }
  atl::Result<atl::WorkingOrders<BrokerTag>> working_orders() {
    if (!working_) {
      return atl::BrokerError{};
    }
    atl::WorkingOrders<BrokerTag> listing;
    listing.orders_ = *working_;
    return listing;
  }
};
} // namespace

TEST_CASE("a reducing order is judged on fresh standing reads, less what is already committed on its side") {
  using Tag = EvidenceSession::BrokerTag;
  const auto id = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, "005930"};
  const auto row = [&](const atl::Decimal64& quantity) {
    atl::HoldingPosition position;
    position.instrument_ = id;
    position.quantity_ = quantity;
    return position;
  };
  const auto order = [&](atl::OrderSide side, std::int64_t quantity) {
    atl::OrderRequest request;
    request.instrument_ = id;
    request.side_ = side;
    request.quantity_ = atl::Decimal64(quantity, 0);
    return request;
  };
  // The wall clock, for what is printed, and the steady clock every age and order is taken on.
  auto wall = std::chrono::system_clock::time_point(std::chrono::hours(1000));
  auto mono = std::chrono::steady_clock::time_point(std::chrono::hours(1000));
  const std::chrono::nanoseconds age = std::chrono::seconds(30);
  EvidenceSession inner;
  cmdatl::driver::LastReads reads;
  cmdatl::driver::RecordingSession<EvidenceSession> session(
    inner, {id},
    [&wall]() {
      return wall;
    },
    reads
  );
  const auto reduces = [&](const atl::OrderRequest& request) {
    return cmdatl::driver::reduces_on_evidence(request, reads.evidence_, mono, age);
  };
  const auto sell = order(atl::OrderSide::SELL, 2);
  // Long 2, nothing working.
  inner.held_ = std::vector<atl::HoldingPosition>{row(atl::Decimal64(2, 0))};
  inner.working_ = std::vector<atl::WorkingOrder<Tag>>{};
  // A run without the books' gate keeps no evidence.
  (void)session.working_orders();
  (void)session.holdings();
  CHECK(!reads.evidence_.held_at_);
  CHECK(!reduces(sell));
  reads.evidence_.mono_ = [&mono]() {
    return mono;
  };
  // A sell of 2 reduces; of 3 it would open a short.
  (void)session.working_orders();
  CHECK(!reduces(sell));
  (void)session.holdings();
  CHECK(reduces(sell));
  CHECK(!reduces(order(atl::OrderSide::SELL, 3)));
  CHECK(!reduces(order(atl::OrderSide::BUY, 1)));
  // Old evidence on the steady clock reduces nothing, whatever the wall clock says.
  mono += std::chrono::seconds(30);
  wall -= std::chrono::seconds(60);
  CHECK(!reduces(sell));
  mono -= std::chrono::seconds(30);
  // The run's own sell, placed after the reads began, is committed: a second one is refused.
  reads.evidence_.placed_.emplace_back(mono, order(atl::OrderSide::SELL, 1));
  CHECK(!reduces(sell));
  CHECK(reduces(order(atl::OrderSide::SELL, 1)));
  // A working sell the broker lists is committed too; a later pair of reads forgets the placement.
  atl::WorkingOrder<Tag> working;
  working.order_.instrument_ = id;
  working.order_.side_ = atl::OrderSide::SELL;
  working.order_.quantity_ = atl::Decimal64(1, 0);
  inner.working_ = std::vector<atl::WorkingOrder<Tag>>{working};
  mono += std::chrono::seconds(1);
  (void)session.working_orders();
  (void)session.holdings();
  CHECK(reads.evidence_.placed_.empty());
  CHECK(!reduces(sell));
  CHECK(reduces(order(atl::OrderSide::SELL, 1)));
  // A working-orders read newer than the holdings read could hide a fill between them: no evidence.
  mono += std::chrono::seconds(1);
  (void)session.working_orders();
  CHECK(!reduces(order(atl::OrderSide::SELL, 1)));
  mono += std::chrono::seconds(1);
  (void)session.holdings();
  CHECK(reduces(order(atl::OrderSide::SELL, 1)));
  // A working row of no positive quantity is no evidence for its symbol.
  working.order_.quantity_ = atl::Decimal64(-2, 0);
  inner.working_ = std::vector<atl::WorkingOrder<Tag>>{working};
  (void)session.working_orders();
  (void)session.holdings();
  CHECK(!reduces(order(atl::OrderSide::SELL, 1)));
  // Nor is one whose amendable quantity is more than is left of it (ordered 1, filled 0, amendable 2).
  working.order_.quantity_ = atl::Decimal64(1, 0);
  working.amendable_quantity_ = atl::Decimal64(2, 0);
  inner.working_ = std::vector<atl::WorkingOrder<Tag>>{working};
  (void)session.working_orders();
  (void)session.holdings();
  CHECK(!reduces(order(atl::OrderSide::SELL, 1)));
  working.amendable_quantity_ = atl::Decimal64(1, 0);
  inner.working_ = std::vector<atl::WorkingOrder<Tag>>{working};
  // A failed read leaves no evidence, not the last good one.
  inner.held_.reset();
  (void)session.working_orders();
  (void)session.holdings();
  CHECK(!reduces(order(atl::OrderSide::SELL, 1)));
  // Short 3: a buy of 3 covers it, a buy of 4 would flip it long; a working buy of 1 leaves 2 to cover.
  inner.held_ = std::vector<atl::HoldingPosition>{row(atl::Decimal64(-3, 0))};
  inner.working_ = std::vector<atl::WorkingOrder<Tag>>{};
  (void)session.working_orders();
  (void)session.holdings();
  CHECK(reduces(order(atl::OrderSide::BUY, 3)));
  CHECK(!reduces(order(atl::OrderSide::BUY, 4)));
  working.order_.side_ = atl::OrderSide::BUY;
  inner.working_ = std::vector<atl::WorkingOrder<Tag>>{working};
  (void)session.working_orders();
  (void)session.holdings();
  CHECK(!reduces(order(atl::OrderSide::BUY, 3)));
  CHECK(reduces(order(atl::OrderSide::BUY, 2)));
  // A net that cannot be represented is no evidence for its symbol.
  const auto huge = atl::Decimal64(std::numeric_limits<std::int64_t>::max(), 0);
  inner.held_ = std::vector<atl::HoldingPosition>{row(huge), row(huge)};
  (void)session.holdings();
  CHECK(reads.evidence_.held_.count("005930") == 0);
  CHECK(!reduces(order(atl::OrderSide::BUY, 2)));
  // A failed working-orders read leaves none either.
  inner.held_ = std::vector<atl::HoldingPosition>{row(atl::Decimal64(-3, 0))};
  (void)session.holdings();
  CHECK(reduces(order(atl::OrderSide::BUY, 2)));
  inner.working_.reset();
  (void)session.working_orders();
  CHECK(!reduces(order(atl::OrderSide::BUY, 2)));
}

TEST_CASE("an account run refuses without the armed file, before reading the account") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  one_decision();
  const auto ran = run_account_child(fixture);
  CHECK(ran.exit_ == 3);
  CHECK(code_of(ran) == "refused.not_armed");
}

TEST_CASE("a login is the operator file's account only with the same number, product code and environment") {
  using cmdatl::driver::account_mismatch;
  CHECK(!account_mismatch("12345678-01", true, "12345678-01", true));
  CHECK(account_mismatch("12345678-01", true, "12345678-01", false));
  CHECK(account_mismatch("12345678-01", false, "12345678-01", true));
  CHECK(account_mismatch("12345678-01", true, "12345678-22", true));
  CHECK(account_mismatch("12345678-01", true, "87654321-01", true));
  // No number in the operator file: the login decides the account; the environment must still agree.
  CHECK(!account_mismatch("", true, "87654321-01", true));
  CHECK(account_mismatch("", false, "87654321-01", true));
}

TEST_CASE("a KIS run reads KRX's tape on every config it builds on demo and on real") {
  using KisBroker = cmdatl::driver::BuiltinAccountBroker<atl::kis::KisBlockingClient, false, false>;
  using cmdatl::driver::BuiltinBrokerTest;
  // Fake keys: identify only reads the documents, and nothing here connects.
  const std::string demo_login =
    R"({"app_key":"fake-key","app_secret":"fake-secret","account_number":"12345678","demo":true})";
  const std::string real_login =
    R"({"app_key":"fake-key","app_secret":"fake-secret","account_number":"87654321","demo":false})";
  cmdatl::OperatorConfig config;
  config.broker_ = "kis";
  {
    config.env_ = "demo";
    KisBroker broker;
    auto effective = config;
    std::string market_data = "own";
    REQUIRE(!broker.identify(json::object{}, config, {demo_login, real_login}, effective, market_data));
    CHECK(effective.number_ == "12345678-01");
    CHECK(BuiltinBrokerTest::trading(broker).market_tape_ == atl::kis::MarketTape::KRX);
    REQUIRE(BuiltinBrokerTest::market(broker));
    CHECK(!BuiltinBrokerTest::market(broker)->is_demo_);
    CHECK(BuiltinBrokerTest::market(broker)->market_tape_ == atl::kis::MarketTape::KRX);
    CHECK(market_data == "kis-real (read only), KRX");
  }
  {
    config.env_ = "real";
    KisBroker broker;
    auto effective = config;
    std::string market_data = "own";
    REQUIRE(!broker.identify(json::object{}, config, {real_login, ""}, effective, market_data));
    CHECK(effective.number_ == "87654321-01");
    CHECK(!BuiltinBrokerTest::trading(broker).is_demo_);
    CHECK(BuiltinBrokerTest::trading(broker).market_tape_ == atl::kis::MarketTape::KRX);
    // The account's own session reads the market data.
    CHECK(!BuiltinBrokerTest::market(broker));
    CHECK(market_data == "own, KRX");
  }
}

/** @brief Whether the market-data session of a built-in broker's account proves its own trading day. */
template <typename Client>
constexpr bool proves_day = atl::live::ProvesTradingDay<
  std::remove_reference_t<decltype(std::declval<cmdatl::BuiltinSessions<Client>&>().market())>
>::value;

TEST_CASE("a Kiwoom account states its holdings scope and reads KRX's tape, from a login that names its account") {
  using KiwoomBroker = cmdatl::driver::BuiltinAccountBroker<atl::kiwoom::KiwoomBlockingClient, false, false>;
  using cmdatl::driver::BuiltinBrokerTest;
  // Fake keys: identify only reads the documents, and nothing here connects.
  const std::string demo =
    R"({"appkey":"fake-key","secretkey":"fake-secret","demo":true,"account_number":"5012345678"})";
  cmdatl::OperatorConfig config;
  config.broker_ = "kiwoom";
  config.env_ = "demo";
  KiwoomBroker broker;
  auto effective = config;
  std::string market_data;
  REQUIRE(!broker.identify(json::object{}, config, {demo}, effective, market_data));
  CHECK(effective.number_ == "5012345678");
  const auto& trading = BuiltinBrokerTest::trading(broker);
  CHECK(trading.market_tape_ == atl::kiwoom::MarketTape::KRX);
  CHECK(trading.holdings_venue_ == atl::Venue::KRX);
  CHECK(trading.holdings_position_scope_ == atl::kiwoom::KiwoomPositionScope::VALUATION_ONLY);
  CHECK(trading.holdings_sellable_scope_ == atl::kiwoom::KiwoomSellableScope::WHOLE_HOLDING);
  CHECK(market_data == "own, KRX");
  CHECK(cmdatl::brokers::order_route_of<atl::BrokerTraits<atl::kiwoom::KiwoomBlockingClient>>() == atl::Venue::KRX);
  // KIS routes an unnamed order to KRX itself, and Alpaca takes none: cmdatl names no venue for them.
  CHECK(cmdatl::brokers::order_route_of<atl::BrokerTraits<atl::kis::KisBlockingClient>>() == atl::Venue::UNSPECIFIED);
  CHECK(
    cmdatl::brokers::order_route_of<atl::BrokerTraits<atl::alpaca::AlpacaBlockingClient>>() == atl::Venue::UNSPECIFIED
  );
  // Both assumptions show in status and on the start line; KIS, which states both, shows none.
  CHECK(
    cmdatl::account_assumptions<atl::BlockingSession<atl::kiwoom::KiwoomBlockingClient>>() ==
    json::array{"trading_day_from_bars", "holdings_valuation_only"}
  );
  CHECK(cmdatl::account_assumptions<atl::BlockingSession<atl::kis::KisBlockingClient>>().empty());
  // Its day is proven only from the open, and Kiwoom takes orders while KRX is shut: only open may be permitted.
  auto wider = config;
  wider.limits_.phases_ = {"open", "post_close"};
  KiwoomBroker phased;
  CHECK(phased.identify(json::object{}, wider, {demo}, effective, market_data));
  static_assert(
    proves_day<atl::kiwoom::KiwoomBlockingClient> && !proves_day<atl::kis::KisBlockingClient>,
    "only the session of a broker without a calendar proves its day"
  );
  // A login stored before cmdatl learned the account is refused with the login to run again.
  KiwoomBroker unnamed;
  CHECK(unnamed.identify(
    json::object{}, config, {R"({"appkey":"fake-key","secretkey":"fake-secret","demo":true})"}, effective, market_data
  ));
}

TEST_CASE("an Alpaca account's number comes from its login, its paper keys save no token and read bars") {
  using AlpacaBroker = cmdatl::driver::BuiltinAccountBroker<atl::alpaca::AlpacaBlockingClient, false, false>;
  // Fake keys: identify only reads the documents, and nothing here connects.
  const std::string paper = R"({"key_id":"fake-key","secret_key":"fake-secret","demo":true})";
  const std::string live = R"({"key_id":"fake-key","secret_key":"fake-secret","demo":false})";
  CHECK(cmdatl::brokers::read_login<atl::alpaca::AlpacaBlockingClient>(paper, "a test").empty());
  cmdatl::OperatorConfig config;
  config.broker_ = "alpaca";
  config.env_ = "demo";
  const auto read = [&config](const std::string& login) {
    atl::alpaca::AlpacaConfig trading;
    atl::alpaca::AlpacaAccount account;
    std::optional<atl::alpaca::AlpacaConfig> market;
    auto effective = config;
    return cmdatl::read_builtin_logins<atl::alpaca::AlpacaBlockingClient>(
      config, {login}, trading, account, market, effective
    );
  };
  // auth login stores the number Alpaca names; a login stored before that is refused with what to run.
  const auto old_login = read(paper);
  REQUIRE(old_login);
  CHECK(old_login->find("run cmdatl auth login --broker alpaca --env demo again") != std::string::npos);
  const std::string numbered =
    R"({"key_id":"fake-key","secret_key":"fake-secret","demo":true,"account_number":"PA0000000001"})";
  CHECK(!read(numbered));
  // The operator file's number, when written, must be the login's.
  config.number_ = "PA0000000002";
  CHECK(read(numbered));
  config.number_ = "PA0000000001";
  CHECK(!read(numbered));
  // A live login in a demo file is refused before anything is sent.
  CHECK(read(R"({"key_id":"fake-key","secret_key":"fake-secret","demo":false,"account_number":"PA0000000001"})"));
  {
    config.number_.clear();
    AlpacaBroker broker;
    auto effective = config;
    std::string market_data;
    REQUIRE(!broker.identify(json::object{}, config, {numbered}, effective, market_data));
    CHECK(effective.number_ == "PA0000000001");
    CHECK(market_data == "own, IEX");
  }
  // A fetch's query for a US symbol is one Alpaca's client takes (no venue), before anything is sent.
  atl::BarQuery query;
  query.instrument_ = cmdatl::replay::instrument_of("SPY", "us").id_;
  query.interval_ = atl::BarInterval{1, atl::BarUnit::DAY};
  query.count_ = 5;
  CHECK(!atl::BrokerTraits<atl::alpaca::AlpacaBlockingClient>::validate_bars(query));
  // A backtest's fetch reads the paper keys, never the live ones; the client's stores go under a scratch cache.
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "cache").string());
  CHECK(cmdatl::brokers::connect_bars<atl::alpaca::AlpacaBlockingClient>(paper, "{}").client_);
  CHECK_THROWS(cmdatl::brokers::connect_bars<atl::alpaca::AlpacaBlockingClient>(live, "{}"));
  // The built driver refuses before it unframes the login, so no broker is called.
  PaperFixture fixture;
  fixture.write_config(
    "[account]\nbroker = \"alpaca\"\nenv = \"demo\"\nnumber = \"PA0000000001\"\n\n[limits]\nsymbols = [\"SPY\"]\n"
    "position = { SPY = 2 }\norder_value = \"1000\"\ndaily_orders = 3\n"
  );
  fixture.arm();
  const auto [exit, reply] = driver_child(fixture, CMDATL_DRIVER_ALPACA, paper, {"run.options={}", "replay.market=us"});
  CHECK(exit == 1);
  CHECK(reply.at("error").at("code") == "config.invalid");
  CHECK(reply.at("env") == "alpaca-demo");
  CHECK(!std::filesystem::exists(fixture.dir() / "state"));
}

TEST_CASE("an Upbit account is its keys, and its run trades the crypto market") {
  // Fake keys: nothing here connects.
  const std::string login = R"({"access_key":"fake-access","secret_key":"fake-secret","account_number":"main"})";
  CHECK(cmdatl::brokers::read_login<atl::upbit::UpbitBlockingClient>(login, "a test").empty());
  cmdatl::OperatorConfig config;
  config.broker_ = "upbit";
  config.env_ = "real";
  atl::upbit::UpbitConfig trading;
  atl::upbit::UpbitAccount account;
  std::optional<atl::upbit::UpbitConfig> market;
  auto effective = config;
  REQUIRE(
    !cmdatl::read_builtin_logins<atl::upbit::UpbitBlockingClient>(config, {login}, trading, account, market, effective)
  );
  CHECK(effective.number_ == "main");
  // A login without the operator's name for the account is upbit's; one whose name is not a path part is refused.
  const auto named = [&](const std::string& name) {
    return cmdatl::read_builtin_logins<atl::upbit::UpbitBlockingClient>(
      config, {R"({"access_key":"fake-access","secret_key":"fake-secret")" + name + "}"}, trading, account, market,
      effective
    );
  };
  CHECK(!named(""));
  CHECK(effective.number_ == "upbit");
  const auto refused = named(R"(,"account_number":"../x")");
  REQUIRE(refused);
  CHECK(refused->find("--account-name NAME") != std::string::npos);
  CHECK(cmdatl::account_market(config).word_ == "crypto");
  // A fetch's query for a KRW market is one Upbit's client takes, before anything is sent.
  atl::BarQuery query;
  query.instrument_ = cmdatl::replay::instrument_of("KRW-ETH", "crypto").id_;
  query.interval_ = atl::BarInterval{4, atl::BarUnit::HOUR};
  query.count_ = 5;
  CHECK(!atl::BrokerTraits<atl::upbit::UpbitBlockingClient>::validate_bars(query));
  // The built driver takes the row's market, as every built-in's: another is refused before the operator file is read.
  PaperFixture fixture;
  const auto [exit, reply] = driver_child(fixture, CMDATL_DRIVER_UPBIT, login, {"run.options={}", "replay.market=kr"});
  CHECK(exit == 2);
  CHECK(reply.at("error").at("code") == "spec.invalid");
  CHECK(reply.at("key") == "replay.market");
  CHECK(!std::filesystem::exists(fixture.dir() / "state"));
}

TEST_CASE("a Binance account is its key and its name, and its run trades the USDT market") {
  // Nothing here connects; the key is Binance's published example, as its one base64 line.
  const std::string login =
    R"({"api_key":"fake-key","secret_key":"MC4CAQAwBQYDK2VwBCIEIIJEYWtGBrhACmb9Dvy+qa8WEf0lQOl1s4CLIAB9m89u",)"
    R"("demo":true,"account_number":"main"})";
  using Client = atl::binance::Client<>;
  CHECK(cmdatl::brokers::read_login<Client>(login, "a test").empty());
  cmdatl::OperatorConfig config;
  config.broker_ = "binance";
  config.env_ = "demo";
  atl::binance::Config trading;
  atl::binance::Account account;
  std::optional<atl::binance::Config> market;
  auto effective = config;
  REQUIRE(!cmdatl::read_builtin_logins<Client>(config, {login}, trading, account, market, effective));
  CHECK(effective.number_ == "main");
  // A real login is read for a real account, and only for it.
  auto real = login;
  real.replace(real.find("true"), 4, "false");
  CHECK(cmdatl::read_builtin_logins<Client>(config, {real}, trading, account, market, effective));
  config.env_ = "real";
  effective = config;
  CHECK(!cmdatl::read_builtin_logins<Client>(config, {real}, trading, account, market, effective));
  CHECK(!trading.is_demo_);
  CHECK(cmdatl::account_market(config).word_ == "crypto-usdt");
  CHECK(cmdatl::account_market(config).currency_ == atl::Currency{"USDT"});
  // The built driver takes the row's market: crypto in won is refused before the operator file is read.
  PaperFixture fixture;
  const auto [exit, reply] =
    driver_child(fixture, CMDATL_DRIVER_BINANCE, login, {"run.options={}", "replay.market=crypto"});
  CHECK(exit == 2);
  CHECK(reply.at("error").at("code") == "spec.invalid");
  CHECK(reply.at("key") == "replay.market");
  CHECK(!std::filesystem::exists(fixture.dir() / "state"));
}

TEST_CASE("the credentials' framing: two documents round trip, and anything else is refused") {
  using cmdatl::sys::frame_credentials;
  using cmdatl::sys::unframe_credentials;
  const auto payload = frame_credentials({"{\"a\":1}", ""});
  REQUIRE(payload);
  const auto back = unframe_credentials(*payload, 2);
  REQUIRE(back);
  CHECK((*back)[0] == "{\"a\":1}");
  CHECK((*back)[1].empty());
  CHECK(!unframe_credentials(*payload, 3));
  CHECK(!unframe_credentials(*payload + "x", 2));
  CHECK(!unframe_credentials(payload->substr(0, payload->size() - 4), 2));
  CHECK(!unframe_credentials(payload->substr(0, 5), 1));
  CHECK(!unframe_credentials("x\n", 1));
  CHECK(!unframe_credentials("", 1));
  CHECK(!frame_credentials({std::string(cmdatl::sys::CREDENTIAL_PAYLOAD_MAX, 'a')}));
}

TEST_CASE(
  "the credentials reach descriptor 3 across an exec boundary, are read to the end, and the descriptor closes"
) {
  std::fflush(nullptr);
  const pid_t pid = ::fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    const auto payload = cmdatl::sys::frame_credentials({"{\"k\":\"v\"}", "{}"});
    if (!payload || cmdatl::sys::stage_credentials(*payload) != 0) {
      ::_exit(10);
    }
    const int flags = ::fcntl(cmdatl::sys::CREDENTIAL_FD, F_GETFD);
    if (flags < 0 || (flags & FD_CLOEXEC) != 0) {
      ::_exit(11);
    }
    const auto read = cmdatl::sys::read_staged_credentials();
    if (!read || *read != *payload) {
      ::_exit(12);
    }
    if (::fcntl(cmdatl::sys::CREDENTIAL_FD, F_GETFD) != -1) {
      ::_exit(13);
    }
    // Nothing staged: refused, not blocked.
    ::_exit(cmdatl::sys::read_staged_credentials() ? 14 : 0);
  }
  int status = 0;
  REQUIRE(::waitpid(pid, &status, 0) == pid);
  REQUIRE(WIFEXITED(status));
  CHECK(WEXITSTATUS(status) == 0);
}

TEST_CASE("the wall clock waits in slices, returns early once on a signal, and waits whole afterwards") {
  std::chrono::steady_clock::time_point t{};
  bool signalled = false;
  int slices = 0;
  cmdatl::driver::WallClock clock(
    [&slices] {
      ++slices;
    },
    [] {
      return std::chrono::system_clock::time_point{};
    },
    [&t] {
      return t;
    },
    [&t](std::chrono::nanoseconds d) {
      t += std::chrono::duration_cast<std::chrono::steady_clock::duration>(d);
    },
    [&signalled] {
      return signalled;
    }
  );
  clock.wait_for(std::chrono::seconds(10));
  CHECK(slices == 10);
  CHECK(t == std::chrono::steady_clock::time_point{} + std::chrono::seconds(10));
  signalled = true;
  clock.wait_for(std::chrono::seconds(10));
  CHECK(slices == 11);
  CHECK(t == std::chrono::steady_clock::time_point{} + std::chrono::seconds(11));
  clock.wait_for(std::chrono::seconds(5));
  CHECK(slices == 16);
  CHECK(t == std::chrono::steady_clock::time_point{} + std::chrono::seconds(16));
}

TEST_CASE(
  "an order's end comes from the closing line appended, partial, booked or held, once and never after a failure"
) {
  using Action = atl::runner::JournalAction;
  using Outcome = atl::runner::JournalOutcome;
  ScratchDir scratch;
  const auto path = (scratch.path() / "journal.jsonl").string();
  atl::runner::FileJournal journal(path, "kis:demo:12345678-01");
  REQUIRE(journal.open());
  const auto line =
    [](
      const std::string& id, Action action, Outcome outcome, const char* quantity, std::optional<const char*> baseline,
      const std::string& order_id
    ) {
      atl::runner::JournalEntry entry;
      entry.id_ = id;
      entry.action_ = action;
      entry.outcome_ = outcome;
      entry.recorded_at_ = std::chrono::system_clock::time_point{} + std::chrono::hours(24 * 19807);
      entry.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::UNSPECIFIED, "005930"};
      entry.quantity_ = atl::Decimal64::parse(quantity);
      entry.price_ = atl::Decimal64::parse("78000");
      if (baseline) {
        entry.baseline_ = atl::Decimal64::parse(*baseline);
      }
      entry.order_id_ = order_id;
      return entry;
    };
  const auto place = Action::PLACE;
  const auto cancel = Action::CANCEL;
  // An earlier run's order already closed, and one it left open.
  REQUIRE(journal.append(line("e-1", place, Outcome::PENDING, "1", "0", "")));
  REQUIRE(journal.append(line("e-1", place, Outcome::ACCEPTED, "1", "0", "1")));
  REQUIRE(journal.append(line("e-1", place, Outcome::CONFIRMED, "1", "1", "1")));
  REQUIRE(journal.append(line("e-2", place, Outcome::PENDING, "10", "0", "")));
  REQUIRE(journal.append(line("e-2", place, Outcome::ACCEPTED, "10", "0", "2")));
  cmdatl::driver::NotifyingJournal ends(journal);
  CHECK(ends.replay().entries_.size() == 5);
  // A cancellation of the same number for another quantity is not this placement's; one for the same order is.
  CHECK(ends.append(line("c-1", cancel, Outcome::PENDING, "5", std::nullopt, "2")));
  CHECK(ends.append(line("c-1", cancel, Outcome::ACCEPTED, "5", std::nullopt, "2")));
  CHECK(ends.append(line("c-2", cancel, Outcome::PENDING, "10", std::nullopt, "2")));
  CHECK(ends.append(line("c-2", cancel, Outcome::ACCEPTED, "10", std::nullopt, "2")));
  // Unbooked, partly filled: its terminal row capped the fill at 4, and holdings showed it.
  CHECK(ends.append(line("e-2", place, Outcome::CONFIRMED, "10", "4", "2")));
  // Booked from its history row.
  CHECK(ends.append(line("e-3", place, Outcome::PENDING, "2", "4", "")));
  CHECK(ends.append(line("e-3", place, Outcome::ACCEPTED, "2", "4", "3")));
  auto booked = line("e-3", place, Outcome::CONFIRMED, "2", "6", "3");
  auto record = std::make_shared<atl::runner::RunRecord>();
  record->run_ = "run-1";
  record->filled_ = atl::Decimal64::parse("2");
  record->amount_ = atl::Money{atl::Decimal64::parse("156000"), atl::Currency::krw()};
  record->fee_ = atl::Decimal64::parse("23");
  record->fee_estimated_ = true;
  booked.run_ = record;
  CHECK(ends.append(booked));
  // Held for the operator: no end.
  CHECK(ends.append(line("e-4", place, Outcome::PENDING, "1", "6", "")));
  CHECK(ends.append(line("e-4", place, Outcome::HELD, "1", "6", "")));
  std::vector<json::object> events;
  const auto collect = [&events](json::object event) {
    events.push_back(std::move(event));
  };
  ends.drain(collect);
  REQUIRE(events.size() == 3);
  CHECK(events[0].at("event").as_string() == "filled");
  CHECK(events[0].at("journal_id").as_string() == "e-2");
  CHECK(events[0].at("quantity").as_string() == "4");
  CHECK(events[0].at("evidence").as_string() == "holdings");
  CHECK(events[0].at("acknowledged").as_bool());
  CHECK(events[1].at("event").as_string() == "ended");
  CHECK(events[1].at("quantity").as_string() == "6");
  CHECK(events[1].at("price").as_string() == "78000");
  CHECK(events[1].at("evidence").as_string() == "broker_row");
  CHECK(events[1].at("cancel_acknowledged").as_bool());
  CHECK(events[2].at("event").as_string() == "filled");
  CHECK(events[2].at("journal_id").as_string() == "e-3");
  CHECK(events[2].at("evidence").as_string() == "broker_row");
  CHECK(events[2].at("amount").as_string() == "156000");
  CHECK(events[2].at("fee").as_string() == "23");
  CHECK(events[2].at("fee_estimated").as_bool());
  CHECK(events[2].at("currency").as_string() == "KRW");
  // A second drain writes nothing again.
  events.clear();
  ends.drain(collect);
  CHECK(events.empty());
  CHECK(!ends.lost());
  // Only a cancellation for another quantity: not this placement's.
  CHECK(ends.append(line("e-6", place, Outcome::PENDING, "3", "6", "")));
  CHECK(ends.append(line("e-6", place, Outcome::ACCEPTED, "3", "6", "6")));
  CHECK(ends.append(line("c-3", cancel, Outcome::ACCEPTED, "2", std::nullopt, "6")));
  CHECK(ends.append(line("e-6", place, Outcome::CONFIRMED, "3", std::nullopt, "6")));
  ends.drain(collect);
  REQUIRE(events.size() == 1);
  CHECK(events[0].at("event").as_string() == "ended");
  CHECK(!events[0].at("cancel_acknowledged").as_bool());
  events.clear();
  // A sink that throws (an event that cannot be serialized): contained, and nothing is reported after.
  CHECK(ends.append(line("e-7", place, Outcome::PENDING, "1", "6", "")));
  CHECK(ends.append(line("e-7", place, Outcome::ACCEPTED, "1", "6", "7")));
  CHECK(ends.append(line("e-7", place, Outcome::CONFIRMED, "1", std::nullopt, "7")));
  CHECK_NOTHROW(ends.drain([](json::object) {
    throw std::bad_alloc();
  }));
  CHECK(ends.lost());
  ends.drain(collect);
  CHECK(events.empty());
  // A later read of the journal that finds a damaged line, as the order poll reads it: the runner gets the same replay,
  // and a closing line after it is not reported.
  cmdatl::driver::NotifyingJournal later(journal);
  CHECK(later.replay().unreadable_lines_ == 0);
  CHECK(later.append(line("e-8", place, Outcome::PENDING, "1", "6", "")));
  CHECK(later.append(line("e-8", place, Outcome::ACCEPTED, "1", "6", "8")));
  {
    std::ofstream damage(path, std::ios::app);
    damage << "not a journal line\n";
  }
  CHECK(later.replay().unreadable_lines_ == 1);
  CHECK(later.lost());
  CHECK(later.append(line("e-8", place, Outcome::CONFIRMED, "1", std::nullopt, "8")));
  later.drain(collect);
  CHECK(events.empty());
  // A journal that cannot write (the file is this one's): the append fails, and tracking stops.
  atl::runner::FileJournal second(path, "kis:demo:12345678-01");
  REQUIRE(!second.open());
  cmdatl::driver::NotifyingJournal refused(second);
  CHECK(!refused.append(line("e-5", place, Outcome::PENDING, "1", "6", "")));
  CHECK(refused.lost());
  refused.drain(collect);
  CHECK(events.empty());
}

TEST_CASE("a fee in its own currency is stated from the order's history row, and what holdings lack did not end") {
  using Action = atl::runner::JournalAction;
  using Outcome = atl::runner::JournalOutcome;
  const auto d = [](const char* text) {
    return atl::Decimal64::parse(text);
  };
  const atl::Currency usdt("USDT");
  ScratchDir scratch;
  const auto path = (scratch.path() / "journal.jsonl").string();
  atl::runner::FileJournal journal(path, "binance:real:binance");
  REQUIRE(journal.open());
  cmdatl::driver::SettlementJournal ends(journal);
  const auto line = [&](const std::string& id, Outcome outcome, const char* quantity, const char* baseline) {
    atl::runner::JournalEntry entry;
    entry.id_ = id;
    entry.action_ = Action::PLACE;
    entry.outcome_ = outcome;
    entry.recorded_at_ = std::chrono::system_clock::time_point{} + std::chrono::hours(24 * 19807);
    entry.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::UNSPECIFIED, "BTCUSDT"};
    entry.quantity_ = d(quantity);
    entry.price_ = d("100000");
    entry.baseline_ = d(baseline);
    entry.order_id_ = id;
    return entry;
  };
  const auto sent = [&](const std::string& id, const char* quantity) {
    REQUIRE(ends.append(line(id, Outcome::PENDING, quantity, "0")));
    REQUIRE(ends.append(line(id, Outcome::ACCEPTED, quantity, "0")));
  };
  std::vector<json::object> events;
  const auto collect = [&events](json::object event) {
    events.push_back(std::move(event));
  };

  // Without a budget, all filled: the holding lacks the fee, and nothing `ended`.
  sent("1", "1");
  atl::runner::OrderSettlement settled{
    d("1"), atl::Money{d("100000"), usdt}, atl::Money{d("0.001"), atl::Currency("BTC")}
  };
  // Through the library's executor, which finds the member by its signature.
  using Recording = atl::runner::RecordingExecutor<atl::runner::DryTag>;
  atl::runner::JournalingExecutor<Recording, cmdatl::driver::SettlementJournal> executor(Recording{}, ends);
  auto closing = line("1", Outcome::CONFIRMED, "1", "0.999");
  CHECK(executor.record(closing, settled));
  ends.drain(collect);
  REQUIRE(events.size() == 1);
  CHECK(events[0].at("event") == "filled");
  CHECK(events[0].at("quantity") == "1");
  CHECK(events[0].at("evidence") == "broker_row");
  CHECK(events[0].at("amount") == "100000");
  CHECK(events[0].at("currency") == "USDT");
  CHECK(events[0].at("fee") == "0.001");
  CHECK(events[0].at("fee_currency") == "BTC");

  // With a budget, a fee in BNB is booked as zero and stated as charged; the rest ended.
  events.clear();
  sent("2", "3");
  auto booked = line("2", Outcome::CONFIRMED, "3", "2");
  auto run = std::make_shared<atl::runner::RunRecord>();
  run->run_ = "run-1";
  run->filled_ = d("2");
  run->amount_ = atl::Money{d("200000"), usdt};
  run->fee_ = d("0");
  booked.run_ = run;
  settled = {d("2"), run->amount_, atl::Money{d("0.2"), atl::Currency("BNB")}};
  CHECK(ends.append(booked, settled));
  ends.drain(collect);
  REQUIRE(events.size() == 2);
  CHECK(events[0].at("fee") == "0.2");
  CHECK(events[0].at("fee_currency") == "BNB");
  CHECK(events[1].at("event") == "ended");
  CHECK(events[1].at("quantity") == "1");

  // A fee in the amount's currency stays as the run booked it, with no currency of its own.
  events.clear();
  sent("3", "2");
  booked.id_ = booked.order_id_ = "3";
  booked.quantity_ = d("2");
  run->fee_ = d("20");
  run->fee_estimated_ = true;
  settled.fee_ = atl::Money{d("15"), usdt};
  CHECK(ends.append(booked, settled));
  ends.drain(collect);
  REQUIRE(events.size() == 1);
  CHECK(events[0].at("fee") == "20");
  CHECK(events[0].at("fee_estimated") == true);
  CHECK(!events[0].contains("fee_currency"));

  // A line the file did not take states nothing.
  events.clear();
  atl::runner::FileJournal second(path, "binance:real:binance");
  REQUIRE(!second.open());
  cmdatl::driver::SettlementJournal refused(second);
  CHECK(!refused.append(line("4", Outcome::CONFIRMED, "1", "1"), settled));
  CHECK(refused.lost());
  refused.drain(collect);
  CHECK(events.empty());
}

TEST_CASE("the operator file takes a KIS account: demo by default, real written out, no [mock], a number optional") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  auto snapshot = cmdatl::load_operator_config();
  REQUIRE(snapshot.state_ == cmdatl::ConfigSnapshot::State::OK);
  CHECK(snapshot.config_->broker_ == "kis");
  CHECK(snapshot.config_->env_ == "demo");
  CHECK(snapshot.config_->scope() == "kis:demo:12345678-01");
  auto text = kis_config();
  text.replace(text.find("number"), 0, "env = \"real\"\n");
  fixture.write_config(text);
  snapshot = cmdatl::load_operator_config();
  REQUIRE(snapshot.state_ == cmdatl::ConfigSnapshot::State::OK);
  CHECK(snapshot.config_->env_ == "real");
  auto unnamed = kis_config();
  unnamed.erase(unnamed.find("number = "), std::string("number = \"12345678-01\"\n").size());
  fixture.write_config(unnamed);
  snapshot = cmdatl::load_operator_config();
  REQUIRE(snapshot.state_ == cmdatl::ConfigSnapshot::State::OK);
  CHECK(snapshot.config_->number_.empty());
  CHECK(snapshot.config_->account_name() == "kis-demo");
  fixture.write_config(kis_config() + "\n[mock]\nbars = \"bars.csv\"\ncash = 1\nstart = \"2024-03-25T09:00\"\n");
  snapshot = cmdatl::load_operator_config();
  CHECK(snapshot.state_ != cmdatl::ConfigSnapshot::State::OK);
  CHECK(snapshot.error_.code_ == "config.invalid");
}

namespace {

/** @brief A credential store in memory, for the run's login reads. */
class Logins : public cmdatl::auth::CredentialStore {
public:
  std::map<std::string, std::string> items_;
  std::vector<std::string> asked_;
  std::string kind() const override {
    return "memory";
  }
  cmdatl::auth::StoreList list() override {
    cmdatl::auth::StoreList out;
    out.status_ = cmdatl::auth::StoreStatus::OK;
    for (const auto& item : items_) {
      out.names_.push_back(item.first);
    }
    return out;
  }
  cmdatl::auth::StoreAnswer get(const std::string& name) override {
    asked_.push_back(name);
    cmdatl::auth::StoreAnswer answer;
    const auto found = items_.find(name);
    answer.status_ = found == items_.end() ? cmdatl::auth::StoreStatus::NOT_FOUND : cmdatl::auth::StoreStatus::OK;
    if (found != items_.end()) {
      answer.value_ = found->second;
    }
    return answer;
  }
  cmdatl::auth::StoreAnswer put(const std::string&, const std::string&) override {
    return {};
  }
  cmdatl::auth::StoreAnswer remove(const std::string&) override {
    return {};
  }
};

/** @brief The store of a system that has none. */
class NoLogins : public Logins {
public:
  cmdatl::auth::StoreAnswer get(const std::string&) override {
    return {cmdatl::auth::StoreStatus::NONE, {}, {}};
  }
};

} // namespace

TEST_CASE("a run on a KIS account reads its own login, and on demo the real one for market data, or refuses") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  const auto demo = cmdatl::load_operator_config();
  REQUIRE(demo.state_ == cmdatl::ConfigSnapshot::State::OK);
  const auto kis = cmdatl::auth::lookup_broker("kis", "");
  Logins store;
  std::vector<std::string> documents;
  auto refused = cmdatl::runs::read_run_logins(*demo.config_, kis, &store, documents);
  REQUIRE(refused);
  CHECK(refused->body_.at("error").as_object().at("code").as_string() == "auth.not_found");
  store.items_["kis/demo"] = "{\"demo\":true}";
  refused = cmdatl::runs::read_run_logins(*demo.config_, kis, &store, documents);
  REQUIRE(refused);
  CHECK(refused->body_.at("error").as_object().at("code").as_string() == "auth.not_found");
  CHECK(
    std::string(refused->body_.at("error").as_object().at("message").as_string()).find("market data") !=
    std::string::npos
  );
  store.items_["kis/real"] = "{\"demo\":false}";
  CHECK(!cmdatl::runs::read_run_logins(*demo.config_, kis, &store, documents));
  REQUIRE(documents.size() == 2);
  CHECK(documents[0] == "{\"demo\":true}");
  CHECK(documents[1] == "{\"demo\":false}");
  NoLogins none;
  refused = cmdatl::runs::read_run_logins(*demo.config_, kis, &none, documents);
  REQUIRE(refused);
  CHECK(refused->body_.at("error").as_object().at("code").as_string() == "auth.no_store");
  auto text = kis_config();
  text.replace(text.find("number"), 0, "env = \"real\"\n");
  fixture.write_config(text);
  const auto real = cmdatl::load_operator_config();
  REQUIRE(real.state_ == cmdatl::ConfigSnapshot::State::OK);
  store.asked_.clear();
  CHECK(!cmdatl::runs::read_run_logins(*real.config_, kis, &store, documents));
  CHECK(store.asked_ == std::vector<std::string>{"kis/real"});
  CHECK(documents[1].empty());
  // Toss has no demo: an operator file that does not write env = "real" is refused before any login is read.
  text = kis_config();
  text.replace(text.find("\"kis\""), 5, "\"toss\"");
  fixture.write_config(text);
  const auto toss = cmdatl::load_operator_config();
  REQUIRE(toss.state_ == cmdatl::ConfigSnapshot::State::OK);
  store.asked_.clear();
  refused = cmdatl::runs::read_run_logins(*toss.config_, cmdatl::auth::lookup_broker("toss", ""), &store, documents);
  REQUIRE(refused);
  CHECK(refused->body_.at("error").as_object().at("code").as_string() == "config.invalid");
  CHECK(
    std::string(refused->body_.at("error").as_object().at("message").as_string())
      .find("toss has no demo environment: ") == 0
  );
  CHECK(store.asked_.empty());
}

TEST_CASE("a run on a broker folder's account reads its own login, bound to the folder, never a data vendor's") {
  const BrokerFolders project;
  const auto acme = project.folder("acme", BROKER_TOML);
  const auto vendor = project.folder("vendor", VENDOR_TOML);
  PaperFixture fixture;
  Logins store;
  std::vector<std::string> documents;
  const auto code = [&]() {
    const auto snapshot = cmdatl::load_operator_config();
    if (snapshot.state_ != cmdatl::ConfigSnapshot::State::OK) {
      return std::string(snapshot.error_.code_);
    }
    const auto found = cmdatl::auth::lookup_broker(snapshot.config_->broker_, snapshot.config_->adapter_);
    const auto refused = cmdatl::runs::read_run_logins(*snapshot.config_, found, &store, documents);
    return refused ? std::string(refused->body_.at("error").as_object().at("code").as_string()) : std::string();
  };
  fixture.write_config(folder_config("acme", "", acme.string()));
  CHECK(code() == "auth.not_found");
  const std::string document = "{\"appKey\":\"k\"}";
  store.items_["acme/real"] = cmdatl::auth::folder_login_text(acme.string(), json::parse(document).as_object());
  store.asked_.clear();
  CHECK(code().empty());
  CHECK(store.asked_ == std::vector<std::string>{"acme/real"});
  CHECK(documents == std::vector<std::string>{document});

  // The same name for another folder, and a login stored before logins were bound: refused, nothing handed on.
  documents.clear();
  const auto copy = project.folder("copy", BROKER_TOML);
  fixture.write_config(folder_config("acme", "", copy.string()));
  CHECK(code() == "auth.adapter_mismatch");
  fixture.write_config(folder_config("acme", "", acme.string()));
  store.items_["acme/real"] = document;
  CHECK(code() == "auth.adapter_mismatch");
  CHECK(documents.empty());

  // The folder named relative to the operator's file.
  store.items_["acme/real"] = cmdatl::auth::folder_login_text(acme.string(), json::parse(document).as_object());
  const auto relative = std::filesystem::relative(acme, fixture.dir()).string();
  fixture.write_config(folder_config("acme", "", relative));
  CHECK(code().empty());

  fixture.write_config(folder_config("vendor", "", vendor.string()));
  CHECK(code() == "unsupported.broker");
  auto text = folder_config("vendor", "", vendor.string());
  text.replace(text.find("env = \"real\""), 12, "env = \"demo\"");
  fixture.write_config(text);
  CHECK(code() == "unsupported.broker");
  const auto plain = project.folder("plain", "display = \"P\"\n[[fields]]\nname = \"k\"\nprompt = \"K\"\n");
  text = folder_config("plain", "", plain.string());
  text.replace(text.find("env = \"real\""), 12, "env = \"demo\"");
  fixture.write_config(text);
  CHECK(code() == "config.invalid");
  fixture.write_config(folder_config("missing", "", (project.root() / "missing").string()));
  CHECK(code() == "adapter.not_found");

  // The operator's file names a broker folder's path for a name that is not built in, and only then.
  text = folder_config("acme", "", acme.string());
  text.erase(text.find("adapter"), text.find("env") - text.find("adapter"));
  fixture.write_config(text);
  CHECK(code() == "config.invalid");
  text = kis_config();
  text.replace(text.find("number"), 0, "adapter = \"" + acme.string() + "\"\n");
  fixture.write_config(text);
  CHECK(code() == "config.invalid");
}

TEST_CASE("a run on a broker folder's account checks the operator file's options against broker.toml first") {
  const BrokerFolders project;
  const auto acme = project.folder(
    "acme",
    BROKER_TOML + "[[options]]\nname = \"exchange\"\ntype = \"string\"\nrequired = true\nchoices = [\"KO\"]\n" +
      "[[options]]\nname = \"lot\"\ntype = \"integer\"\nrequired = false\n" +
      "[[options]]\nname = \"note\"\ntype = \"string\"\nrequired = false\n"
  );
  PaperFixture fixture;
  // [account.options] on line 5 of the operator's file and its keys from 6, `adapter` on line 3.
  const auto with = [&](const std::string& lines) {
    auto text = folder_config("acme", "", acme.string());
    return text.replace(text.find("\n[limits]"), 0, "[account.options]\n" + lines);
  };
  const auto refusal = [&](const std::string& lines, std::string& text) {
    fixture.write_config(with(lines));
    const auto snapshot = cmdatl::load_operator_config();
    REQUIRE(snapshot.state_ == cmdatl::ConfigSnapshot::State::OK);
    const auto found = cmdatl::auth::lookup_broker(snapshot.config_->broker_, snapshot.config_->adapter_);
    REQUIRE(found.folder_);
    const auto refused = cmdatl::runs::account_options(*snapshot.config_, found, text);
    return refused ? refused->body_.at("error").as_object() : json::object{};
  };
  std::string text;
  CHECK(refusal("exchange = \"KO\"\nlot = 10\n", text).empty());
  CHECK(text == R"({"exchange":"KO","lot":10})");
  const std::vector<std::tuple<std::string, std::int64_t, std::string>> cases{
    {"exchange = \"US\"\n", 6, "`account.options.exchange` is one of \"KO\" (broker.toml), not \"US\""},
    {"exchange = \"KO\"\nlot = 1.5\n", 7, "`account.options.lot` is an integer (broker.toml), not 1.5E0"},
    {"exchange = \"KO\"\nlot = true\n", 7, "`account.options.lot` is an integer (broker.toml), not true"},
    {"exchange = \"KO\"\nappKey = \"k\"\n", 7, "`account.options.appKey` is not an option"},
    {"lot = 1\n", 3, "the broker folder acme needs account.options.exchange (required in its broker.toml)"},
    {"exchange = \"KO\"\nnote = \"" + std::string(4100, 'x') + "\"\n", 3, "make more than 4096 bytes of JSON"},
  };
  for (const auto& [lines, line, says] : cases) {
    INFO(lines);
    const auto error = refusal(lines, text);
    REQUIRE(!error.empty());
    CHECK(error.at("code") == "config.invalid");
    CHECK(error.at("file").as_string() == fixture.config().string());
    CHECK(error.at("line").to_number<std::int64_t>() == line);
    CHECK(std::string(error.at("message").as_string()).find(says) != std::string::npos);
  }
  // A folder declaring none takes none.
  const auto plain = project.folder("plain", BROKER_TOML);
  auto config = folder_config("plain", "", plain.string());
  fixture.write_config(config.replace(config.find("\n[limits]"), 0, "[account.options]\nexchange = \"KO\"\n"));
  const auto snapshot = cmdatl::load_operator_config();
  REQUIRE(snapshot.state_ == cmdatl::ConfigSnapshot::State::OK);
  const auto refused = cmdatl::runs::account_options(
    *snapshot.config_, cmdatl::auth::lookup_broker("plain", snapshot.config_->adapter_), text
  );
  REQUIRE(refused);
  CHECK(json::serialize(refused->body_).find("it declares none") != std::string::npos);
}

TEST_CASE("the account and order commands refuse a KIS account, and the reply names it kis-demo") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  const auto status = fixture.json({"status"});
  CHECK(status.exit_ == 1);
  const auto reply = json::parse(status.out_).as_object();
  CHECK(reply.at("env").as_string() == "kis-demo");
  CHECK(reply.at("error").as_object().at("code").as_string() == "unsupported.broker");
}

TEST_CASE("once a stop is latched, the boundary refuses every placement before the broker sees it") {
  PaperFixture fixture;
  const auto series = runtest::bars_of("005930", 5, atl::BarInterval{1, atl::BarUnit::DAY});
  atl::Instrument instrument;
  instrument.id_ = series.instrument_;
  instrument.currency_ = atl::Currency::krw();
  instrument.lot_size_ = atl::Decimal64::parse("1");
  instrument.price_rule_ = algotradelib::krx::equity_price_rule();
  atl::mock::MarketSettings settings;
  settings.cash_ = atl::Money{atl::Decimal64(100000000, 0), atl::Currency::krw()};
  settings.start_ = series.bars_.at(1).timestamp_ + std::chrono::minutes(30);
  atl::mock::Market market({series}, settings, {instrument});
  atl::BlockingSession<atl::mock::MockClient> inner(
    std::make_shared<atl::mock::MockClient>(market), atl::mock::MockAccount{}
  );
  std::vector<std::string> reasons;
  cmdatl::GuardedSession<atl::BlockingSession<atl::mock::MockClient>> guarded(
    inner, cmdatl::PlacementPolicy{},
    [&market] {
      return market.now();
    },
    [&reasons](const cmdatl::PlacementEvent& event) {
      reasons.push_back(event.reason_);
    }
  );
  bool stopping = true;
  guarded.set_stopping([&stopping] {
    return stopping;
  });
  atl::OrderRequest order;
  order.instrument_ = series.instrument_;
  order.side_ = atl::OrderSide::BUY;
  order.type_ = atl::OrderType::LIMIT;
  order.quantity_ = atl::Decimal64(1, 0);
  order.price_ = atl::Decimal64(60000, 0);
  CHECK(!guarded.place(order));
  CHECK(!guarded.place(order));
  CHECK(reasons == std::vector<std::string>{"stopping", "stopping"});
  CHECK(market.working_orders().orders_.empty());
}

TEST_CASE("the boundary cancels only an order recorded today under its whole reference and the rule owns") {
  PaperFixture fixture;
  const auto series = runtest::bars_of("005930", 5, atl::BarInterval{1, atl::BarUnit::DAY});
  atl::Instrument instrument;
  instrument.id_ = series.instrument_;
  instrument.currency_ = atl::Currency::krw();
  instrument.lot_size_ = atl::Decimal64::parse("1");
  instrument.price_rule_ = algotradelib::krx::equity_price_rule();
  atl::mock::MarketSettings settings;
  settings.cash_ = atl::Money{atl::Decimal64(100000000, 0), atl::Currency::krw()};
  settings.start_ = series.bars_.at(1).timestamp_ + std::chrono::minutes(30);
  atl::mock::Market market({series}, settings, {instrument});
  // The mock's session, its list reshaped by the case: another branch's reference, a date the broker did not state.
  struct Reshaped : atl::BlockingSession<atl::mock::MockClient> {
    using atl::BlockingSession<atl::mock::MockClient>::BlockingSession;
    std::function<void(atl::WorkingOrder<atl::mock::Broker>&)> reshape_;
    std::function<void()> on_place_;
    auto place(atl::OrderRequest order) {
      auto answer = atl::BlockingSession<atl::mock::MockClient>::place(std::move(order));
      if (on_place_) {
        on_place_();
      }
      return answer;
    }
    auto working_orders() {
      auto answer = atl::BlockingSession<atl::mock::MockClient>::working_orders();
      if (answer && reshape_) {
        for (auto& row : answer.value().orders_) {
          reshape_(row);
        }
      }
      return answer;
    }
  };
  Reshaped inner(std::make_shared<atl::mock::MockClient>(market), atl::mock::MockAccount{});
  spit(fixture.dir() / "armed", "");
  cmdatl::OwnerLock lock(fixture.dir().string());
  REQUIRE(
    lock.acquire(
      std::chrono::milliseconds(0),
      [] {
        return false;
      },
      [](const std::string&) {}
    ) == cmdatl::OwnerLock::Outcome::HELD
  );
  cmdatl::PlacementPolicy policy;
  policy.armed_ = (fixture.dir() / "armed").string();
  policy.lock_ = &lock;
  policy.collar_ = 1;
  policy.phases_.assign(atl::strategy::all_market_phases.begin(), atl::strategy::all_market_phases.end());
  const auto record = fixture.dir() / "accepted.jsonl";
  policy.accepted_ = record.string();
  policy.scope_ = "kis:demo:12345678-01";
  // The boundary's clock, which the case moves a day on while ownership is read.
  std::chrono::hours shift{0};
  // When set, the clock turns a day once it has been read that many times more.
  int turn_after = 0;
  cmdatl::GuardedSession<Reshaped> guarded(
    inner, policy,
    [&market, &shift, &turn_after] {
      const auto at = market.now() + shift;
      if (turn_after > 0 && --turn_after == 0) {
        shift = std::chrono::hours(24);
      }
      return at;
    },
    {}
  );
  cmdatl::Claims answer;
  cmdatl::Claim each = cmdatl::Claim::NOT_OURS;
  std::function<void()> during;
  guarded.set_ownership([&](const auto& rows) {
    if (during) {
      during();
    }
    answer.rows_.assign(rows.size(), each);
    return answer;
  });
  atl::OrderRequest order;
  order.instrument_ = series.instrument_;
  order.side_ = atl::OrderSide::BUY;
  order.type_ = atl::OrderType::LIMIT;
  order.quantity_ = atl::Decimal64(1, 0);
  order.price_ = atl::Decimal64(60000, 0);
  atl::AmendInstruction whole;
  whole.all_remaining_ = true;
  // Another's order, listed and never recorded: refused whatever the rule says.
  const auto other = inner.place(order);
  REQUIRE(other);
  const auto& ref = other.value().ref_;
  REQUIRE(guarded.working_orders());
  answer.verified_ = true;
  const auto refused = guarded.cancel(ref, whole);
  REQUIRE(!refused);
  CHECK(refused.error().broker_code_ == "not_owned");
  CHECK(!refused.error().reached_broker_);
  CHECK(guarded.withheld(ref.primary_, ref.secondary_));
  answer.verified_ = false;
  each = cmdatl::Claim::UNSURE;
  REQUIRE(guarded.working_orders());
  CHECK(!guarded.cancel(ref, whole));
  CHECK(!guarded.withheld(ref.primary_, ref.secondary_));
  answer.verified_ = true;
  each = cmdatl::Claim::OWNED;
  REQUIRE(guarded.working_orders());
  CHECK(!guarded.cancel(ref, whole));
  CHECK(guarded.not_owned() == 3);
  CHECK(guarded.sends() == 0);
  // Its own placements, recorded: one no listing shows yet goes; a listed one the rule owns goes.
  const auto own = guarded.place(order);
  REQUIRE(own);
  CHECK(guarded.cancel(own.value().ref_, whole));
  const auto listed = guarded.place(order);
  REQUIRE(listed);
  REQUIRE(guarded.working_orders());
  CHECK(guarded.cancel(listed.value().ref_, whole));
  // Listed under another branch's reference with its number: not recorded under that reference.
  const auto mine = guarded.place(order);
  REQUIRE(mine);
  const auto number = mine.value().ref_.primary_;
  inner.reshape_ = [number](auto& row) {
    if (row.ref_.primary_ == number) {
      row.ref_.secondary_ = "other-branch";
    }
  };
  REQUIRE(guarded.working_orders());
  auto substituted = mine.value().ref_;
  substituted.secondary_ = "other-branch";
  CHECK(!guarded.cancel(substituted, whole));
  CHECK(guarded.not_owned() == 4);
  // The day turns between the proof and the send: while the rule reads, after the listing, or after the record is read
  // (during the lock check). Refused each time.
  inner.reshape_ = {};
  for (const int step : {0, 1, 2}) {
    REQUIRE(guarded.working_orders());
    if (step == 0) {
      during = [&shift] {
        shift = std::chrono::hours(24);
      };
    } else if (step == 1) {
      shift = std::chrono::hours(24);
    } else {
      turn_after = 1;
    }
    CHECK(!guarded.cancel(mine.value().ref_, whole));
    during = {};
    shift = std::chrono::hours(0);
    turn_after = 0;
  }
  CHECK(guarded.not_owned() == 7);
  // A record line that cannot be written: the placement's outcome is not known.
  std::filesystem::permissions(record, std::filesystem::perms::owner_read);
  const auto unrecorded = guarded.place(order);
  std::filesystem::permissions(record, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  REQUIRE(!unrecorded);
  CHECK(unrecorded.error().reached_broker_);
  CHECK(unrecorded.error().broker_code_ == "record_unwritten");
  CHECK(guarded.accepted_write_failed());
  // The day turns while the broker takes an order: no record line; its outcome is not known.
  inner.on_place_ = [&shift] {
    shift = std::chrono::hours(24);
  };
  const auto spanning = guarded.place(order);
  inner.on_place_ = {};
  shift = std::chrono::hours(0);
  REQUIRE(!spanning);
  CHECK(spanning.error().broker_code_ == "day_turned");
  CHECK(spanning.error().reached_broker_);
  // The lock replaced while ownership is read: nothing goes.
  during = [&fixture] {
    std::filesystem::remove(fixture.dir() / "lock");
    spit(fixture.dir() / "lock", "");
  };
  REQUIRE(guarded.working_orders());
  const auto lost = guarded.cancel(mine.value().ref_, whole);
  REQUIRE(!lost);
  CHECK(lost.error().broker_code_ == "lock_lost");
  // Resting: another's, its own the boundary refused, the unrecorded one and the one placed as the day turned.
  CHECK(market.working_orders().orders_.size() == 4);
  // The closing discount counts refusals by the whole reference: one number at two branches.
  std::vector<atl::WorkingOrder<atl::mock::Broker>> branches(2);
  branches[0].ref_ = {"0001", "A"};
  branches[1].ref_ = {"0001", "B"};
  const std::function<bool(const std::string&, const std::string&)> b_only =
    [](const std::string&, const std::string& at) {
      return at == "B";
    };
  atl::runner::LoopReport report;
  report.stopped_by_ = atl::runner::StopIntent::WITHDRAW;
  report.closing_rejected_ = 2;
  CHECK(!cmdatl::driver::closing_complete_beside(report, branches, b_only));
  report.closing_rejected_ = 1;
  CHECK(cmdatl::driver::closing_complete_beside(report, branches, b_only));
  // A buy of one at 60,000 sent today whose reply was lost, settled since from a lookalike: rows of its shape stay unsure.
  const auto path = (fixture.dir() / "journal.jsonl").string();
  {
    atl::runner::FileJournal journal(path, policy.scope_);
    REQUIRE(journal.open());
    atl::runner::JournalEntry line;
    line.id_ = "lost-1";
    line.recorded_at_ = market.now();
    line.instrument_ = series.instrument_;
    line.quantity_ = atl::Decimal64(1, 0);
    line.price_ = atl::Decimal64(60000, 0);
    line.baseline_ = atl::Decimal64(0, 0);
    for (
      const auto outcome :
      {atl::runner::JournalOutcome::PENDING, atl::runner::JournalOutcome::INDETERMINATE,
        atl::runner::JournalOutcome::CONFIRMED}
    ) {
      line.outcome_ = outcome;
      REQUIRE(journal.append(line));
    }
    // Yesterday's placement the broker took as the day turned: still unsettled today.
    line.id_ = "across-1";
    line.recorded_at_ = market.now() - std::chrono::hours(24);
    line.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, "000660"};
    line.outcome_ = atl::runner::JournalOutcome::PENDING;
    REQUIRE(journal.append(line));
    line.outcome_ = atl::runner::JournalOutcome::INDETERMINATE;
    line.detail_ = cmdatl::PLACED_ACROSS_DAYS;
    REQUIRE(journal.append(line));
  }
  const auto row = [&](const std::string& number, const std::string& symbol, std::int64_t price) {
    atl::WorkingOrder<atl::mock::Broker> working;
    working.ref_.primary_ = number;
    working.order_.order_id_ = number;
    working.order_.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, symbol};
    working.order_.quantity_ = atl::Decimal64(1, 0);
    working.order_.price_ = atl::Decimal64(price, 0);
    working.order_.ordered_at_ = market.now();
    return working;
  };
  const auto claims = cmdatl::order_claims<atl::mock::Broker>(
    inner, path, policy.scope_, cmdatl::AccountMarket{}, market.now(), {series.instrument_},
    {row("7", "005930", 60000), row("8", "000660", 60000), row("9", "005930", 61000)}
  );
  REQUIRE(claims.verified_);
  CHECK(claims.unresolved_ == std::vector<std::string>{"lost-1", "across-1"});
  CHECK(
    claims.rows_ == std::vector<cmdatl::Claim>{cmdatl::Claim::UNSURE, cmdatl::Claim::UNSURE, cmdatl::Claim::NOT_OURS}
  );
}

TEST_CASE("an account run whose calendar cannot be read at start refuses before anything is sent") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  const auto ran = run_account_child(fixture, [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
    atl::BrokerError error;
    error.category_ = atl::ErrorCategory::TRANSPORT;
    error.reached_broker_ = false;
    error.message_ = "connection refused";
    client.fail_next(atl::mock::Call::CALENDAR, error);
  });
  CHECK(ran.exit_ == 1);
  CHECK(code_of(ran) == "run.reference_unreadable");
  CHECK(events_of(ran, "start").empty());
  CHECK(!std::filesystem::exists(kis_account_dir(fixture) / "journal.jsonl"));
  // Reference data in another currency than the account's (a US share on a Toss account) ends the start too.
  PaperFixture dollars;
  dollars.write_config(kis_config());
  dollars.arm();
  one_decision();
  dollar_reference() = true;
  const auto foreign = run_account_child(dollars);
  dollar_reference() = false;
  INFO(json::serialize(foreign.reply_));
  CHECK(foreign.exit_ == 1);
  CHECK(code_of(foreign) == "run.reference_unreadable");
  const std::string message(foreign.reply_.at("error").at("message").as_string());
  CHECK(message.find(": in USD, not the account's KRW") != std::string::npos);
  CHECK(events_of(foreign, "start").empty());
}
TEST_CASE("a broker folder's run checks the login the adapter connects with against the operator file") {
  PaperFixture fixture;
  std::string number;
  fixture.write_config(folder_config("mockbroker"));
  CHECK(identify_child(fixture, R"({"account":"acct-1"})", number).empty());
  CHECK(number == "acct-1");

  // A demo login on a real account, an account no journal can be kept under, and a login the adapter cannot use.
  CHECK(
    identify_child(fixture, R"({"account":"acct-1","demo":true})", number).at("error").at("code") ==
    "auth.account_mismatch"
  );
  CHECK(identify_child(fixture, R"({"account":"../x"})", number).at("error").at("code") == "auth.account_mismatch");
  CHECK(identify_child(fixture, R"({"account":""})", number).at("error").at("code") == "auth.account_mismatch");
  const auto failed = identify_child(fixture, R"({"fail":"SECRET-TOKEN-123"})", number);
  CHECK(failed.at("error").at("code") == "auth.account_mismatch");
  CHECK(json::serialize(failed).find("SECRET-TOKEN-123") == std::string::npos);

  // The operator file, read again by the driver, names another folder than the one it was built from, or none that
  // exists: refused before the adapter connects (a login it cannot use would answer auth.account_mismatch).
  const std::string fixtures = std::string(CMDATL_SOURCE_DIR) + "/tests/fixtures/adapters/";
  fixture.write_config(folder_config("mockbroker", "", fixtures + "limited/adapter"));
  CHECK(identify_child(fixture, R"({"fail":"x"})", number).at("error").at("code") == "unsupported.broker");
  fixture.write_config(folder_config("mockbroker", "", fixtures + "none"));
  CHECK(identify_child(fixture, R"({"fail":"x"})", number).at("error").at("code") == "unsupported.broker");
  // The same folder written another way is the same folder.
  fixture.write_config(folder_config("mockbroker", "", fixtures + "mockbroker/adapter/../adapter"));
  CHECK(identify_child(fixture, R"({"account":"acct-1"})", number).empty());

  // The operator file's number is a pin.
  fixture.write_config(folder_config("mockbroker", "acct-2"));
  CHECK(identify_child(fixture, R"({"account":"acct-1"})", number).at("error").at("code") == "auth.account_mismatch");
  CHECK(identify_child(fixture, R"({"account":"acct-2"})", number).empty());

  // The operator file's options reach connect: this adapter takes its account from an option.
  auto text = folder_config("mockbroker");
  fixture.write_config(text.replace(text.find("\n[limits]"), 0, "[account.options]\naccount = \"acct-9\"\n"));
  CHECK(identify_child(fixture, R"({"account":"acct-1"})", number).empty());
  CHECK(number == "acct-9");
}

TEST_CASE("a broker folder's run shows none of the adapter's error text") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  const auto ran = run_account_child(
    fixture,
    [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
      atl::BrokerError error;
      error.category_ = atl::ErrorCategory::HTTP;
      error.http_status_ = 401;
      error.broker_code_ = "E401";
      error.message_ = "GET /api/calendar?api_token=SECRET-TOKEN-123 answered 401";
      client.fail_next(atl::mock::Call::CALENDAR, error);
    },
    true
  );
  CHECK(ran.exit_ == 1);
  CHECK(code_of(ran) == "run.reference_unreadable");
  const auto text = json::serialize(ran.reply_);
  CHECK(text.find("SECRET-TOKEN-123") == std::string::npos);
  CHECK(text.find("HTTP 401, code E401") != std::string::npos);
  CHECK(text.find("its text is not shown") != std::string::npos);
  CHECK(slurp(fixture.dir() / "account.stderr").find("SECRET-TOKEN-123") == std::string::npos);
}

TEST_CASE("a broker folder's refused placement shows neither the adapter's text nor a long code") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  // Nothing comes to rest, so the run is stopped by a signal of its own on the bar after its decision.
  runtest::script().actions_[3] = [] {
    ::raise(SIGINT);
  };
  const auto ran = run_account_child(
    fixture,
    [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
      atl::BrokerError error;
      error.category_ = atl::ErrorCategory::INVALID_ARGUMENT;
      error.reached_broker_ = true;
      error.broker_code_ = "https://vendor/error?api_token=SECRET-TOKEN-456";
      error.message_ = "refused for token SECRET-TOKEN-456";
      client.fail_next(atl::mock::Call::PLACE, error, 5);
    },
    true
  );
  std::string text = json::serialize(ran.reply_);
  for (const auto& event : ran.events_) {
    text += json::serialize(event);
  }
  INFO(text);
  // The placement reached the adapter and was refused: its event names a reason, never the long code.
  const auto refused = events_of(ran, "refused");
  REQUIRE(!refused.empty());
  CHECK(refused.front().at("reason").as_string() == "broker");
  CHECK(text.find("SECRET-TOKEN-456") == std::string::npos);
  CHECK(slurp(fixture.dir() / "account.stderr").find("SECRET-TOKEN-456") == std::string::npos);
}

TEST_CASE("a broker folder's driver refuses a client that states none of what a run reads, and another broker's file") {
  PaperFixture fixture;
  fixture.write_config(folder_config("limited"));
  fixture.arm();
  auto [exit, reply] = driver_child(fixture, CMDATL_DRIVER_LIMITED, R"({"account":"a"})");
  CHECK(exit == 1);
  CHECK(reply.at("error").at("code") == "unsupported.capability");
  const auto& missing = reply.at("missing").as_array();
  CHECK(missing.size() == 3);
  CHECK(json::serialize(missing).find("has_calendar") != std::string::npos);
  CHECK(json::serialize(missing).find("has_working_orders") != std::string::npos);
  CHECK(json::serialize(missing).find("has_reference_data") != std::string::npos);

  // A driver built for one broker folder never trades another broker's account.
  fixture.write_config(folder_config("mockbroker"));
  std::tie(exit, reply) = driver_child(fixture, CMDATL_DRIVER_LIMITED, R"({"account":"a"})");
  CHECK(reply.at("error").at("code") == "unsupported.broker");
  fixture.write_config(kis_config());
  std::tie(exit, reply) = driver_child(fixture, CMDATL_DRIVER_LIMITED, R"({"account":"a"})");
  CHECK(reply.at("error").at("code") == "unsupported.broker");

  // Over the mock broker in another process the fixture has no market: connect throws, and its text is not shown.
  fixture.write_config(folder_config("mockbroker"));
  std::tie(exit, reply) = driver_child(fixture, CMDATL_DRIVER_MOCKBROKER, R"({"fail":"SECRET-TOKEN-123"})");
  CHECK(reply.at("error").at("code") == "auth.account_mismatch");
  CHECK(json::serialize(reply).find("SECRET-TOKEN-123") == std::string::npos);
}

TEST_CASE(
  "a spec's driver connects in the environment cmdatl run checked and its account is the login's number or its name"
) {
  PaperFixture fixture;
  fixture.write_config(folder_config("specbroker", "", CMDATL_SPEC_SPECBROKER));
  const auto code = [](const json::object& reply) {
    return std::string(reply.at("error").at("code").as_string());
  };
  const auto message = [](const json::object& reply) {
    return std::string(reply.at("error").at("message").as_string());
  };
  // Without run.env the driver connects in account.env; the fixture throws on a login of another environment.
  const std::string real = R"({"env":"real","account_number":"acct-1"})";
  auto [exit, reply] = driver_child(fixture, CMDATL_DRIVER_SPEC, R"({"env":"demo","account_number":"acct-1"})");
  CHECK(message(reply).find("could not use the stored login") != std::string::npos);
  std::tie(exit, reply) = driver_child(fixture, CMDATL_DRIVER_SPEC, real, {"run.options={}", "run.env=demo"});
  CHECK(code(reply) == "config.invalid");
  CHECK(message(reply).find("account.env") != std::string::npos);
  // The login's number is the account: its state directory, and the operator file's pin checked against it.
  std::tie(exit, reply) = driver_child(
    fixture, CMDATL_DRIVER_SPEC, real, {"run.options={}", "run.env=real", "instrument.x=005930", "orders.type=limit"}
  );
  CHECK(code(reply) == "refused.not_armed");
  const auto accounts = fixture.dir() / "state" / "cmdatl" / "accounts";
  CHECK(std::filesystem::is_directory(accounts / "specbroker-real-acct-1"));
  std::tie(exit, reply) = driver_child(
    fixture, CMDATL_DRIVER_SPEC, R"({"env":"real"})",
    {"run.options={}", "run.env=real", "instrument.x=005930", "orders.type=limit"}
  );
  CHECK(code(reply) == "refused.not_armed");
  CHECK(std::filesystem::is_directory(accounts / "specbroker-real-specbroker"));
  fixture.write_config(folder_config("specbroker", "acct-2", CMDATL_SPEC_SPECBROKER));
  std::tie(exit, reply) = driver_child(fixture, CMDATL_DRIVER_SPEC, real);
  CHECK(code(reply) == "auth.account_mismatch");
  CHECK(message(reply).find("account.number acct-2") != std::string::npos);
}

TEST_CASE("a broker folder's driver connects only with the options cmdatl run checked, read again from the file") {
  PaperFixture fixture;
  fixture.arm();
  auto text = folder_config("mockbroker");
  fixture.write_config(text.replace(text.find("\n[limits]"), 0, "[account.options]\naccount = \"acct-9\"\n"));
  // The file changed after the check (other options, or options where none were checked): refused before connect,
  // which would have answered auth.account_mismatch for this login.
  for (
    const auto& given :
    std::vector<std::vector<std::string>>{{"run.options={\"account\":\"acct-8\"}"}, {"run.options={}"}}
  ) {
    const auto [exit, reply] = driver_child(fixture, CMDATL_DRIVER_MOCKBROKER, R"({"fail":"x"})", given);
    CHECK(exit == 1);
    CHECK(reply.at("error").at("code") == "config.invalid");
    CHECK(std::string(reply.at("error").at("message").as_string()).find("[account.options]") != std::string::npos);
  }
  // The same options: the adapter is reached (with no market in this process, connect throws).
  auto [exit, reply] =
    driver_child(fixture, CMDATL_DRIVER_MOCKBROKER, R"({"fail":"x"})", {"run.options={\"account\":\"acct-9\"}"});
  CHECK(reply.at("error").at("code") == "auth.account_mismatch");
  // Options checked where the file now has none.
  fixture.write_config(folder_config("mockbroker"));
  std::tie(exit, reply) =
    driver_child(fixture, CMDATL_DRIVER_MOCKBROKER, R"({"fail":"x"})", {"run.options={\"account\":\"acct-9\"}"});
  CHECK(reply.at("error").at("code") == "config.invalid");
  // Not given at all, with the file's options lost too: refused, never read as no options.
  std::tie(exit, reply) = driver_child(fixture, CMDATL_DRIVER_MOCKBROKER, R"({"fail":"x"})", {});
  CHECK(reply.at("error").at("code") == "run.failed");
  CHECK(std::string(reply.at("error").at("message").as_string()).find("no run.options") != std::string::npos);
  // What cmdatl run hands the driver: the options on a broker's account only, before the settings.
  CHECK(
    cmdatl::runs::driver_args("d", "r1", true, R"({"a":1})", "demo", {"x=y"}) ==
    std::vector<std::string>{"d", "run.id=r1", R"(run.options={"a":1})", "run.env=demo", "x=y"}
  );
  CHECK(
    cmdatl::runs::driver_args("d", "r1", false, "{}", "demo", {"x=y"}) ==
    std::vector<std::string>{"d", "run.id=r1", "x=y"}
  );
  // Given twice: a usage error.
  std::tie(exit, reply) =
    driver_child(fixture, CMDATL_DRIVER_MOCKBROKER, R"({"fail":"x"})", {"run.options={}", "run.options={}"});
  CHECK(reply.at("error").at("code") == "usage.bad_value");
}

TEST_CASE("a read before the start notes each wait in cmdatl's words first") {
  using cmdatl::driver::StartRead;
  const auto scripted = [](std::vector<atl::Result<int>> answers, std::size_t& reads) {
    return [answers, &reads]() {
      return answers.at(reads++);
    };
  };
  const auto t0 = std::chrono::system_clock::time_point(std::chrono::hours(1000));

  SECTION("the note comes before the wait and a rate refusal waits 2 s") {
    atl::runner::ManualClock clock(t0);
    std::vector<std::chrono::system_clock::time_point> noted;
    std::size_t reads = 0;
    cmdatl::driver::StartBudget budget;
    const auto answer = cmdatl::driver::read_at_start(
      scripted({atl::Result<int>(rate_refusal()), atl::Result<int>(7)}, reads), clock,
      [&](const std::string& line) {
        noted.push_back(clock.now());
        CHECK(line.find("request rate; reading again in 2 s (2 of 3)") != std::string::npos);
      },
      budget
    );
    REQUIRE(answer.answer_);
    CHECK(answer.answer_.value() == 7);
    CHECK(answer.refused_ == StartRead::NONE);
    CHECK(reads == 2);
    CHECK(noted == std::vector<std::chrono::system_clock::time_point>{t0});
    CHECK(clock.now() == t0 + std::chrono::seconds(2));
  }

  SECTION("a retry_after of 5 s waits 5 s") {
    atl::runner::ManualClock clock(t0);
    std::size_t reads = 0;
    cmdatl::driver::StartBudget budget;
    auto refused = rate_refusal();
    refused.retry_after_ = std::chrono::seconds(5);
    std::string noted;
    const auto answer = cmdatl::driver::read_at_start(
      scripted({atl::Result<int>(refused), atl::Result<int>(7)}, reads), clock,
      [&](const std::string& line) {
        noted = line;
      },
      budget
    );
    CHECK(answer.answer_);
    CHECK(clock.now() == t0 + std::chrono::seconds(5));
    CHECK(noted.find("reading again in 5 s") != std::string::npos);
  }

  CHECK(cmdatl::driver::start_read_next(StartRead::LONG_WAIT, "") == cmdatl::START_LONG_WAIT_NEXT);
}

TEST_CASE("an account run reads the account again after a rate refusal and gives up naming the wait") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  auto ran = run_account_child(fixture, [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
    client.fail_next(atl::mock::Call::HOLDINGS, rate_refusal());
  });
  CHECK(ran.exit_ == 0);
  REQUIRE(!ran.events_.empty());
  CHECK(ran.events_.front().at("event").as_string() == "start");
  CHECK(events_of(ran, "placed").size() == 1);
  const auto noted = slurp(fixture.dir() / "account.stderr");
  CHECK(
    noted.find("cmdatl: the broker refused a read for its request rate; reading again in 2 s") != std::string::npos
  );

  PaperFixture refused;
  refused.write_config(kis_config());
  refused.arm();
  one_decision();
  ran = run_account_child(
    refused,
    [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
      client.fail_next(atl::mock::Call::HOLDINGS, rate_refusal(), 3);
    },
    false, sleeps_before_start(refused)
  );
  CHECK(ran.exit_ == 1);
  CHECK(code_of(ran) == "run.account_unreadable");
  CHECK(next_of_reply(ran) == cmdatl::START_RATE_NEXT);
  CHECK(events_of(ran, "start").empty());
  CHECK(slept_before_start(refused) == 4);
  CHECK(!std::filesystem::exists(kis_account_dir(refused) / "journal.jsonl"));
}

TEST_CASE("a signal during an iteration is taken at its next broker call, before a placement and the next sleep") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  const auto dir = fixture.dir();
  // The signal arrives inside an iteration, on the bar whose decision would place.
  runtest::script() = runtest::Script{};
  runtest::script().decisions_ = {{3, runtest::Decision{1, "1"}}};
  runtest::script().actions_[3] = [dir] {
    std::ofstream(dir / "raised") << "raised";
    ::raise(SIGINT);
  };
  // Any sleep after the signal comes after the stop line.
  const auto ran = run_account_child(fixture, {}, false, [dir](std::chrono::nanoseconds) {
    if (
      std::filesystem::exists(dir / "raised") &&
      slurp(dir / "account.reply").find("\"event\":\"stop\"") == std::string::npos
    ) {
      std::ofstream(dir / "slept-before-stop") << "slept";
    }
  });
  CHECK(ran.exit_ == 0);
  CHECK(std::filesystem::exists(dir / "raised"));
  CHECK(!std::filesystem::exists(dir / "slept-before-stop"));
  CHECK(events_of(ran, "stop").size() == 1);
  CHECK(events_of(ran, "placed").empty());
  CHECK(ran.reply_.at("stopped").as_string() == "signal");
  CHECK(ran.reply_.at("refused").as_object().at("signal").as_int64() == 1);
  CHECK(ran.reply_.at("outcome").as_string() == "clean");
  CHECK(slurp(dir / "account.stderr").find(", closing wait ") != std::string::npos);
}

TEST_CASE("a run's last holdings read is read again after a rate refusal, a signal noted, and names why it failed") {
  const auto series = runtest::bars_of("005930", 10, atl::BarInterval{1, atl::BarUnit::DAY});
  atl::mock::MarketSettings settings;
  settings.start_ = series.bars_.at(2).timestamp_ + std::chrono::minutes(30);
  atl::mock::Market market({series}, settings);
  auto client = std::make_shared<atl::mock::MockClient>(market);
  atl::BlockingSession<atl::mock::MockClient> session(client, atl::mock::MockAccount{});
  std::chrono::steady_clock::time_point t{};
  cmdatl::driver::WallClock clock(
    {},
    [] {
      return std::chrono::system_clock::time_point{};
    },
    [&t] {
      return t;
    },
    [&t](std::chrono::nanoseconds d) {
      t += std::chrono::duration_cast<std::chrono::steady_clock::duration>(d);
    },
    [] {
      return false;
    }
  );
  std::vector<std::string> notes;
  const auto note = [&notes](const std::string& line) {
    notes.push_back(line);
  };
  const std::vector<atl::InstrumentId> symbols{cmdatl::kr("005930")};
  // The signal that stopped the run is still noted: the waits run all the same.
  cmdatl::interruption = 1;
  client->fail_next(atl::mock::Call::HOLDINGS, rate_refusal());
  auto end = cmdatl::driver::holdings_at_end(session, symbols, clock, note);
  CHECK(end.held_.at("005930").as_string() == "0");
  CHECK(end.error_.is_null());
  CHECK(notes.size() == 1);
  CHECK(t == std::chrono::steady_clock::time_point{} + std::chrono::seconds(2));
  client->fail_next(atl::mock::Call::HOLDINGS, rate_refusal(), 3);
  end = cmdatl::driver::holdings_at_end(session, symbols, clock, note);
  CHECK(end.held_.at("005930").is_null());
  CHECK(end.error_ == json::value("EGW00201"));
  CHECK(t == std::chrono::steady_clock::time_point{} + std::chrono::seconds(6));
  // A failure without a broker code is named by its kind; KIS's token minute is not waited out at the end.
  atl::BrokerError lost;
  lost.category_ = atl::ErrorCategory::TRANSPORT;
  lost.message_ = "connection reset";
  client->fail_next(atl::mock::Call::HOLDINGS, lost);
  end = cmdatl::driver::holdings_at_end(session, symbols, clock, note);
  CHECK(end.held_.at("005930").is_null());
  CHECK(end.error_ == json::value("transport"));
  client->fail_next(atl::mock::Call::HOLDINGS, token_refusal());
  end = cmdatl::driver::holdings_at_end(session, symbols, clock, note);
  CHECK(end.error_ == json::value("EGW00133"));
  CHECK(t == std::chrono::steady_clock::time_point{} + std::chrono::seconds(6));
  cmdatl::interruption = 0;
}

TEST_CASE("an account run waits out KIS's token minute once per session then starts or names the minute") {
  SECTION("one token refusal: the run waits 61 s and starts") {
    PaperFixture fixture;
    fixture.write_config(kis_config());
    fixture.arm();
    one_decision();
    const auto ran = run_account_child(
      fixture,
      [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
        client.fail_next(atl::mock::Call::WORKING_ORDERS, token_refusal());
      },
      false, sleeps_before_start(fixture)
    );
    CHECK(ran.exit_ == 0);
    REQUIRE(!ran.events_.empty());
    CHECK(ran.events_.front().at("event").as_string() == "start");
    CHECK(slept_before_start(fixture) == 61);
    const auto noted = slurp(fixture.dir() / "account.stderr");
    CHECK(
      noted.find("KIS issues one access token a minute and refused this one; reading again in 61 s") !=
      std::string::npos
    );
  }
  SECTION("a second token refusal on the same read or a later one returns at once and names the minute") {
    for (const auto second : {atl::mock::Call::WORKING_ORDERS, atl::mock::Call::HOLDINGS}) {
      PaperFixture fixture;
      fixture.write_config(kis_config());
      fixture.arm();
      one_decision();
      const auto ran = run_account_child(
        fixture,
        [second](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
          client.fail_next(atl::mock::Call::WORKING_ORDERS, token_refusal());
          client.fail_next(second, token_refusal());
        },
        false, sleeps_before_start(fixture)
      );
      CHECK(ran.exit_ == 1);
      CHECK(code_of(ran) == "run.account_unreadable");
      CHECK(next_of_reply(ran) == cmdatl::START_TOKEN_NEXT);
      CHECK(events_of(ran, "start").empty());
      CHECK(slept_before_start(fixture) == 61);
    }
  }
  SECTION("the market-data session has its own wait on a demo account and shares the trading one's otherwise") {
    for (const bool own : {true, false}) {
      PaperFixture fixture;
      fixture.write_config(kis_config());
      fixture.arm();
      one_decision();
      const auto ran = run_account_child(
        fixture,
        [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
          client.fail_next(atl::mock::Call::WORKING_ORDERS, token_refusal());
          client.fail_next(atl::mock::Call::CALENDAR, token_refusal());
        },
        false, sleeps_before_start(fixture), own
      );
      if (own) {
        CHECK(ran.exit_ == 0);
        REQUIRE(!ran.events_.empty());
        CHECK(ran.events_.front().at("event").as_string() == "start");
        CHECK(slept_before_start(fixture) == 122);
      } else {
        CHECK(ran.exit_ == 1);
        CHECK(code_of(ran) == "run.reference_unreadable");
        CHECK(next_of_reply(ran) == cmdatl::START_TOKEN_NEXT);
        CHECK(slept_before_start(fixture) == 61);
      }
    }
  }
}

TEST_CASE("a run's token folder is under the cache and private and its store refuses one that is not") {
  ScratchDir dir;
  {
    const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "cache").string());
    const auto folder = dir.path() / "cache" / "cmdatl" / "tokens";
    CHECK(cmdatl::token_folder() == folder.string());
    const auto store = cmdatl::run_client_stores().tokens_;
    const auto id = atl::network::token_identity("kis", "demo", "KEY");
    {
      const auto held = store->lock(id);
      REQUIRE(held);
      REQUIRE(!store->publish(id, {"fake-token", std::chrono::system_clock::now() + std::chrono::hours(1)}));
    }
    for (const auto& made : {dir.path() / "cache", dir.path() / "cache" / "cmdatl", folder}) {
      INFO(made);
      REQUIRE(std::filesystem::is_directory(made));
      CHECK(
        (std::filesystem::status(made).permissions() & std::filesystem::perms::all) == std::filesystem::perms::owner_all
      );
    }
    const auto token_file = folder / (id + ".token");
    CHECK(
      (std::filesystem::status(token_file).permissions() & std::filesystem::perms::all) ==
      (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write)
    );
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all | std::filesystem::perms::group_read);
    const auto refused = cmdatl::run_client_stores().tokens_->lock(id);
    REQUIRE(!refused);
    CHECK(refused.error().broker_code_ == "token_store");
    const auto next = cmdatl::driver::read_failure_next(refused.error(), "otherwise");
    CHECK(next.find("chmod 700") != std::string::npos);
    CHECK(next.find(folder.string()) != std::string::npos);
    CHECK(next.find("fake-token") == std::string::npos);
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
  }
  {
    const ScopedVariable cache("XDG_CACHE_HOME", "relative");
    const ScopedVariable home("HOME", dir.path().string());
    CHECK(cmdatl::token_folder() == (dir.path() / ".cache" / "cmdatl" / "tokens").string());
  }
  {
    const ScopedVariable cache("XDG_CACHE_HOME", std::nullopt);
    const ScopedVariable home("HOME", std::nullopt);
    CHECK(!cmdatl::token_folder());
    // No folder named: the store refuses at its first use, before a client could request a token.
    const auto refused = cmdatl::run_client_stores().tokens_->lock(atl::network::token_identity("kis", "demo", "KEY"));
    REQUIRE(!refused);
    CHECK(refused.error().broker_code_ == "token_store");
  }
  atl::BrokerError other = token_refusal();
  CHECK(cmdatl::driver::read_failure_next(other, "otherwise") == "otherwise");
  const auto waited =
    cmdatl::driver::read_failure_next(atl::network::token_store_error("token store: lock not obtained in time"), "");
  CHECK(waited.find("chmod") == std::string::npos);
  CHECK(waited.find("nothing was sent") == 0);
}

TEST_CASE("an account run refused by the token store at a start read names the reason and chmod only for privacy") {
  const std::vector<std::pair<atl::mock::Call, std::string>> reads{
    {atl::mock::Call::WORKING_ORDERS, "run.account_unreadable"},
    {atl::mock::Call::HOLDINGS, "run.account_unreadable"},
    {atl::mock::Call::CALENDAR, "run.reference_unreadable"},
  };
  const std::vector<std::pair<bool, std::string>> reasons{
    {true, "token store: the folder is not private (owner or permissions)"},
    {false, "token store: lock not obtained in time"},
  };
  for (const auto& [call, expected] : reads) {
    for (const auto& [privacy, reason] : reasons) {
      INFO(expected << " " << reason);
      PaperFixture fixture;
      fixture.write_config(kis_config());
      fixture.arm();
      one_decision();
      const auto ran = run_account_child(
        fixture,
        [call = call, reason = reason](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
          client.fail_next(call, atl::network::token_store_error(reason));
        },
        false, sleeps_before_start(fixture)
      );
      CHECK(ran.exit_ == 1);
      CHECK(code_of(ran) == expected);
      const auto message = std::string(ran.reply_.at("error").as_object().at("message").as_string());
      CHECK(message.find(reason) != std::string::npos);
      const auto next = next_of_reply(ran);
      CHECK(next.find("nothing was sent") == 0);
      CHECK((next.find("chmod") != std::string::npos) == privacy);
      CHECK(events_of(ran, "start").empty());
      CHECK(slept_before_start(fixture) == 0);
    }
  }
}

TEST_CASE("an account run reads reference data again after a rate refusal and notes the wait while it waits") {
  PaperFixture fixture;
  fixture.write_config(kis_config());
  fixture.arm();
  one_decision();
  const auto dir = fixture.dir();
  auto ran = run_account_child(
    fixture,
    [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
      client.fail_next(atl::mock::Call::INSTRUMENT, rate_refusal());
    },
    false,
    [dir](std::chrono::nanoseconds) {
      if (!std::filesystem::exists(dir / "first-sleep")) {
        const bool noted = slurp(dir / "account.stderr").find("request rate") != std::string::npos;
        std::ofstream(dir / "first-sleep") << (noted ? "noted" : "silent");
      }
    }
  );
  CHECK(ran.exit_ == 0);
  REQUIRE(!ran.events_.empty());
  CHECK(ran.events_.front().at("event").as_string() == "start");
  CHECK(slurp(dir / "first-sleep") == "noted");

  PaperFixture refused;
  refused.write_config(kis_config());
  refused.arm();
  one_decision();
  ran = run_account_child(refused, [](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
    client.fail_next(atl::mock::Call::INSTRUMENT, rate_refusal(), 3);
  });
  CHECK(ran.exit_ == 1);
  CHECK(code_of(ran) == "run.reference_unreadable");
  CHECK(next_of_reply(ran) == cmdatl::START_RATE_NEXT);
  CHECK(events_of(ran, "start").empty());
}

TEST_CASE("a signal during a wait before the start answers interrupted with nothing started or placed") {
  for (const auto call : {atl::mock::Call::WORKING_ORDERS, atl::mock::Call::INSTRUMENT}) {
    PaperFixture fixture;
    fixture.write_config(kis_config());
    fixture.arm();
    one_decision();
    const auto ran = run_account_child(
      fixture,
      [call](atl::mock::Market&, atl::mock::MockClient& client, auto&) {
        client.fail_next(call, call == atl::mock::Call::INSTRUMENT ? rate_refusal() : token_refusal());
      },
      false,
      [](std::chrono::nanoseconds) {
        ::raise(SIGINT);
      }
    );
    CHECK(ran.exit_ == 130);
    CHECK(code_of(ran) == "interrupted");
    CHECK(events_of(ran, "start").empty());
    CHECK(events_of(ran, "placed").empty());
  }
}
#endif

namespace {

/** @brief C++17 detection of a member function: a fetch's session may have `bars` and none of the others. */
template <typename T, typename = void>
struct HasBars : std::false_type {};
template <typename T>
struct HasBars<T, std::void_t<decltype(&T::bars)>> : std::true_type {};
template <typename T, typename = void>
struct HasPlace : std::false_type {};
template <typename T>
struct HasPlace<T, std::void_t<decltype(&T::place)>> : std::true_type {};
template <typename T, typename = void>
struct HasCancel : std::false_type {};
template <typename T>
struct HasCancel<T, std::void_t<decltype(&T::cancel)>> : std::true_type {};
template <typename T, typename = void>
struct HasHoldings : std::false_type {};
template <typename T>
struct HasHoldings<T, std::void_t<decltype(&T::holdings)>> : std::true_type {};
template <typename T, typename = void>
struct HasWorkingOrders : std::false_type {};
template <typename T>
struct HasWorkingOrders<T, std::void_t<decltype(&T::working_orders)>> : std::true_type {};

} // namespace

TEST_CASE("a built-in bar source binds an account that cannot trade where its broker has one and reaches only bars") {
  using History = cmdatl::replay::BarsOnly<atl::BlockingSession<atl::kis::KisBlockingClient>>;
  static_assert(
    HasBars<History>::value && !HasPlace<History>::value && !HasCancel<History>::value &&
      !HasHoldings<History>::value && !HasWorkingOrders<History>::value,
    "a fetch reaches only bars"
  );
  // KIS declares an account that cannot trade; Kiwoom, whose key is its account, declares none.
  static_assert(
    cmdatl::brokers::HasNoAccount<atl::kis::KisBlockingClient>::value &&
      !cmdatl::brokers::HasNoAccount<atl::kiwoom::KiwoomBlockingClient>::value,
    "no_account() is detected where the traits declare it"
  );
  ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "cache").string());
  // Made-up keys: building a client sends nothing.
  const std::string kis_login = R"({"app_key":"fake-key","app_secret":"fake-secret","account_number":"12345678")";
  const auto kis = cmdatl::brokers::connect_bars<atl::kis::KisBlockingClient>(kis_login + R"(,"demo":false})", "{}");
  CHECK(kis.client_ != nullptr);
  CHECK(kis.account_.account_number_.empty());
  CHECK(kis.account_id_.empty());
  // The KIS client states no config to read back: the tape is checked on the setting connect_bars applies.
  atl::kis::KisConfig tape;
  atl::krx::use_krx_tape(tape);
  CHECK(tape.market_tape_ == atl::kis::MarketTape::KRX);
  const auto kiwoom = cmdatl::brokers::connect_bars<atl::kiwoom::KiwoomBlockingClient>(
    R"({"appkey":"k","secretkey":"s","demo":false})", "{}"
  );
  CHECK(kiwoom.client_->config().market_tape_ == atl::kiwoom::MarketTape::KRX);
  CHECK_THROWS(cmdatl::brokers::connect_bars<atl::kis::KisBlockingClient>(kis_login + R"(,"demo":true})", "{}"));
  CHECK_THROWS(cmdatl::brokers::connect_bars<atl::kis::KisBlockingClient>(kis_login + "}", R"({"x":1})"));
}
