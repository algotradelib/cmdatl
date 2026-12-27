// The run driver's entry: the program atlc generated, its data read and the strategy built by cmdatl's replay module,
// run on the mock market by cmdatl's driver. `program.hpp` is written for each build and names the program's struct.

#include "program.hpp"

#include <cmdatl/driver/run.hpp>
#include <cmdatl/replay/replay.hpp>
#if defined(CMDATL_DRIVER_BUILTIN)
// The built-in broker this driver trades, written by cmdatl run: `BuiltinClient` and its library header.
#include "broker.hpp"

#include <cmdatl/brokers/derive.hpp>
#include <cmdatl/driver/builtin_account.hpp>

// A header, a type and a name that disagree do not compile, and neither does a broker cmdatl does not permit as an
// account, whatever reaches the build.
static_assert(
  cmdatl::brokers::facts_of<BuiltinClient>().name_ == CMDATL_DRIVER_BROKER &&
    cmdatl::brokers::facts_of<BuiltinClient>().account_,
  "the driver's broker.hpp names another broker than CMDATL_DRIVER_BROKER, or one cmdatl does not permit as an account"
);

#if defined(CMDATL_ORDER_STREAM) || defined(CMDATL_DEPTH_STREAM)
// `build.order_stream` or `build.depth_stream`: the library's stream, masked, where the broker has one; else none.
#include <cmdatl/driver/stream.hpp>

namespace {

/** @brief `NoOrderStream` for a broker without a stream. */
template <typename Stream, bool = algotradelib::is_order_stream<Stream>>
struct BuiltinStreamOf {
  using type = cmdatl::driver::NoOrderStream;
};

/** @brief `MaskedStream` over the library's stream. */
template <typename Stream>
struct BuiltinStreamOf<Stream, true> {
  using type = cmdatl::driver::MaskedStream<Stream>;
};

} // namespace

#if defined(CMDATL_DEPTH_STREAM)
// `build.depth_stream`: the broker's stream that also carries books. `cmdatl run` refuses the key for a broker without a
// supported feed before building.
using BuiltinBooks = algotradelib::depth_stream_t<algotradelib::BlockingSession<BuiltinClient>>;
static_assert(
  algotradelib::is_depth_stream<BuiltinBooks>, "build.depth_stream on a broker whose session has no depth stream"
);
static_assert(
  cmdatl::brokers::facts_of<BuiltinClient>().depth_stream_,
  "build.depth_stream on a broker cmdatl does not stream books for"
);
static_assert(
  cmdatl::brokers::facts_of<BuiltinClient>().depth_symbols_ == BuiltinBooks::max_symbols,
  "cmdatl's depth symbol limit differs from the broker stream's"
);
#if defined(CMDATL_TRADE_STREAM)
static_assert(
  algotradelib::is_trade_stream<BuiltinBooks>,
  "build.trade_stream with build.depth_stream on a broker whose depth "
  "stream carries no trades"
);
#endif
using BuiltinStream = cmdatl::driver::MaskedStream<BuiltinBooks>;
#elif defined(CMDATL_TRADE_STREAM)
// `build.trade_stream`: the broker's stream that also carries trades. `cmdatl run` refuses the key for a broker without
// a supported feed before building.
using BuiltinTrades = algotradelib::trade_stream_t<algotradelib::BlockingSession<BuiltinClient>>;
static_assert(
  algotradelib::is_trade_stream<BuiltinTrades>, "build.trade_stream on a broker whose session has no trade stream"
);
using BuiltinStream = cmdatl::driver::MaskedStream<BuiltinTrades>;
#else
using BuiltinStream = BuiltinStreamOf<algotradelib::order_stream_t<algotradelib::BlockingSession<BuiltinClient>>>::type;
#endif
inline constexpr bool ASKED_STREAM = true;
#else
#if defined(CMDATL_TRADE_STREAM)
#error "build.trade_stream implies build.order_stream: CMDATL_TRADE_STREAM needs CMDATL_ORDER_STREAM"
#endif
using BuiltinStream = cmdatl::driver::NoOrderStream;
inline constexpr bool ASKED_STREAM = false;
#endif
// What the run asked for, which may be less than its stream carries.
#if defined(CMDATL_TRADE_STREAM)
inline constexpr bool ASKED_TRADES = true;
#else
inline constexpr bool ASKED_TRADES = false;
#endif
#if defined(CMDATL_DEPTH_STREAM)
inline constexpr bool ASKED_DEPTH = true;
#else
inline constexpr bool ASKED_DEPTH = false;
#endif
#elif defined(CMDATL_DRIVER_USER)
// A broker folder's adapter, copied into the build by cmdatl run, before the folder's part of the run.
#include "adapter/adapter.hpp"

#include <cmdatl/driver/user_account.hpp>

#if defined(CMDATL_ORDER_STREAM)
inline constexpr bool ASKED_STREAM = true;
#else
inline constexpr bool ASKED_STREAM = false;
#endif
#endif

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace atl = algotradelib;
namespace replay = cmdatl::replay;

/**
 * @brief The settings from the run's `key=value` arguments, as `cmdatl::replay::main` reads its command line.
 * @param args The arguments.
 * @return The settings.
 */
cmdatl::replay::Settings settings_of(const std::vector<std::string>& args) {
  std::vector<std::string> owned{"driver"};
  owned.insert(owned.end(), args.begin(), args.end());
  std::vector<char*> argv;
  for (auto& arg : owned) {
    argv.push_back(arg.data());
  }
  return cmdatl::replay::Settings::from_args(static_cast<int>(argv.size()), argv.data());
}

/**
 * @brief The program's data values for the run's mock vendor; none for a program without `data {}`, or from an atlc
 *   that states no `atls_reads_data` (a template, so such a program never names `atls_data`).
 * @tparam P The program.
 * @param s The settings.
 * @param symbols The run's symbols.
 * @param market The market, for the instruments' ids.
 * @return The values, in time order.
 */
template <typename P>
std::vector<cmdatl::driver::DataPoint> data_points(
  const replay::Settings& s, const std::vector<std::string>& symbols, const std::string& market
) {
  std::vector<cmdatl::driver::DataPoint> points;
  if constexpr (replay::reads_data<P>::value) {
    for (const auto& row : replay::load_data(s, P::atls_data(), symbols)) {
      cmdatl::driver::DataPoint point;
      point.at_ = row.known_at_;
      point.name_ = row.name_;
      if (row.symbol_) {
        point.instrument_ = replay::instrument_of(*row.symbol_, market).id_;
      }
      point.value_ = row.value_;
      points.push_back(std::move(point));
    }
  } else {
    static_cast<void>(s);
    static_cast<void>(symbols);
    static_cast<void>(market);
  }
  return points;
}

/**
 * @brief The market's inputs, as `cmdatl::replay::main` reads them: the data, its events by the replay's own dispatch,
 *   regrouped per instrument; the instruments, the cash and the costs.
 * @param args The run's arguments.
 * @return The inputs.
 */
[[maybe_unused]] cmdatl::driver::Loaded load(const std::vector<std::string>& args) {
  const auto s = settings_of(args);
  const auto symbols = replay::symbols_of<Program>(s);
  const auto data = replay::load(s, symbols);
  if (std::string(Program::atls_mode) == "single" && data.symbols_.size() != 1) {
    throw std::invalid_argument(
      "a single-instrument program trades one symbol, and the data holds " + std::to_string(data.symbols_.size()) +
      ": name it in [instruments]"
    );
  }
  const auto market = replay::market_of(s);
  const bool wide = data.series_.empty() && !data.close_.names_.empty();
  const auto feed = wide ? replay::events(data, market, false) : replay::bar_events(data, market, false);
  const auto config = replay::replay_config(s, data);
  cmdatl::driver::Loaded loaded;
  loaded.symbols_ = data.symbols_;
  loaded.instruments_ = config.instruments_;
  loaded.cash_ = config.cash_;
  // The run's fill model: costs only, since a run refuses a market-price rule (its fills are the market's).
  loaded.fills_ = program_fills(replay::fill_model(s));
  std::vector<bool> started(loaded.instruments_.size(), false);
  for (const auto& instrument : loaded.instruments_) {
    atl::BarSeries series;
    series.instrument_ = instrument.id_;
    series.currency_ = instrument.currency_;
    loaded.series_.push_back(std::move(series));
  }
  for (const auto& event : feed) {
    std::size_t at = 0;
    while (at < loaded.series_.size() && !(loaded.series_[at].instrument_ == event.instrument_)) {
      ++at;
    }
    if (at == loaded.series_.size()) {
      throw std::invalid_argument("a bar of " + event.instrument_.symbol_ + ", which the run does not trade");
    }
    auto& series = loaded.series_[at];
    if (!started[at]) {
      started[at] = true;
      series.interval_ = event.interval_;
      series.stamp_ = event.stamp_;
    } else if (series.interval_ != event.interval_ || series.stamp_ != event.stamp_) {
      throw std::invalid_argument(event.instrument_.symbol_ + "'s bars change their interval or stamp");
    }
    series.bars_.push_back(event.bar_);
  }
  loaded.data_ = data_points<Program>(s, data.symbols_, market);
  return loaded;
}

/**
 * @brief The strategy, as `cmdatl::replay::main` builds it: for the instruments, its parameters, then its pricing.
 * @param args The run's arguments.
 * @param ids The instruments.
 * @return The strategy.
 */
Program make(const std::vector<std::string>& args, const std::vector<atl::InstrumentId>& ids) {
  const auto s = settings_of(args);
  Program strategy(ids);
  replay::set_params(strategy, s);
  // After the final parameter values, though `set` keeps the pricing.
  replay::set_pricing(strategy, s);
  return strategy;
}

} // namespace

/**
 * @brief Runs the program on its own mock market; see `cmdatl::driver::run_main`.
 * @param argc The count.
 * @param argv `run.id=ID`, then atlc's arguments.
 * @return The run's exit.
 */
int main(int argc, char** argv) {
#if defined(CMDATL_DRIVER_BUILTIN)
  // A built-in broker's account: the bars come from the broker, so only the symbols and the strategy are read from the
  // arguments.
  return cmdatl::driver::builtin_account_main<
    Program, BuiltinClient, ASKED_TRADES, ASKED_DEPTH, BuiltinStream, ASKED_STREAM
  >(
    argc, argv,
    [](const std::vector<std::string>& args) {
      return replay::symbols_of<Program>(settings_of(args));
    },
    make
  );
#elif defined(CMDATL_DRIVER_USER)
  // A broker folder's account: as a built-in broker's account, through the folder's adapter.
  return cmdatl::driver::user_account_main<Program, ASKED_STREAM>(
    argc, argv,
    [](const std::vector<std::string>& args) {
      return replay::symbols_of<Program>(settings_of(args));
    },
    make
  );
#else
  return cmdatl::driver::run_main<Program>(argc, argv, load, make);
#endif
}
