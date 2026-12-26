#pragma once

// A run's order stream as cmdatl wraps and reports it. Names no library stream API, so a driver without
// `build.order_stream` builds against an algotradelib that has none; the inbox's text is never printed. The trades'
// minute counts name the library's `FlowGap`, so they are compiled only with `CMDATL_TRADE_STREAM`; the books' record
// names `DepthSnapshot::valid_until_`, so it is compiled only with `CMDATL_DEPTH_STREAM`.

#include "../system/process.hpp"
#include "./events.hpp"

#include <boost/json.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#if defined(CMDATL_TRADE_STREAM) || defined(CMDATL_DEPTH_STREAM)
#include <algotradelib/core>
#endif

#if defined(CMDATL_RUN_TEST_HOOKS)
#include <future>
#include <thread>
#endif

#if !defined(_WIN32)
#include <pthread.h>
#include <signal.h>
#endif

namespace cmdatl {
namespace driver {

namespace json = boost::json;

/** @brief A run without a stream. */
struct NoOrderStream {};

/**
 * @brief Whether a run's stream carries the broker's order notices: every stream does but `NoOrderStream` (no broker's
 *   books-only stream is supported yet).
 */
template <typename S>
constexpr bool has_order_notices = !std::is_same<S, NoOrderStream>::value;

/** @brief Why an opted-in built-in broker's run has no stream. */
inline constexpr const char* NO_BROKER_STREAM = "this broker has no order stream in this algotradelib";
/** @brief Why an opted-in broker folder's run has no stream. */
inline constexpr const char* NO_FOLDER_STREAM = "a broker folder has none";

/** @brief Blocks SIGINT, SIGTERM and SIGHUP on this thread for its life; restores the mask on every path. */
class StopSignalsBlocked {
public:
  /** @brief Blocks. */
  StopSignalsBlocked() noexcept {
#if !defined(_WIN32)
    const auto blocked = stop_signals();
    restore_ = ::pthread_sigmask(SIG_BLOCK, &blocked, &saved_) == 0;
#endif
  }

  StopSignalsBlocked(const StopSignalsBlocked&) = delete;
  StopSignalsBlocked& operator=(const StopSignalsBlocked&) = delete;

  /** @brief Restores. */
  ~StopSignalsBlocked() {
#if !defined(_WIN32)
    if (restore_) {
      ::pthread_sigmask(SIG_SETMASK, &saved_, nullptr);
    }
#endif
  }

private:
#if !defined(_WIN32)
  sigset_t saved_{};
  bool restore_{false};
#endif
};

/**
 * @brief A library stream whose `start()` and `prepare()` run with the stop signals blocked, so every thread it starts
 *   inherits the mask and signals reach only the run thread.
 * @tparam S The library's stream type.
 */
template <typename S>
class MaskedStream {
public:
  /** @brief The stream's own. */
  static constexpr std::remove_cv_t<decltype(S::settle)> settle = S::settle;

  /** @brief Builds the stream from `args`; nothing starts. */
  template <typename... Args>
  explicit MaskedStream(Args&&... args) : stream_(std::forward<Args>(args)...) {}

  MaskedStream(const MaskedStream&) = delete;
  MaskedStream& operator=(const MaskedStream&) = delete;

  /** @brief Starts, masked. */
  void start() {
    const StopSignalsBlocked blocked;
    stream_.start();
  }

  /** @brief Prepares, masked. */
  void prepare() {
    const StopSignalsBlocked blocked;
    stream_.prepare();
  }

  /** @brief Stops. */
  void stop() {
    stream_.stop();
  }

  /** @brief The stream's inbox. */
  auto& inbox() noexcept {
    return stream_.inbox();
  }

  /** @brief The stream's trade flow, where it carries trades. */
  template <typename T = S>
  auto flow() -> decltype(std::declval<T&>().flow()) {
    return stream_.flow();
  }

  /** @brief Gives the stream its lanes, where it carries trades; before `start()`. */
  template <typename Universe, typename T = S>
  auto set_trades(const Universe& universe) -> decltype(std::declval<T&>().set_trades(universe)) {
    return stream_.set_trades(universe);
  }

  /** @brief The stream's books, where it carries them. */
  template <typename T = S>
  auto books() -> decltype(std::declval<T&>().books()) {
    return stream_.books();
  }

  /** @brief Gives the stream its book lanes, where it carries books; before `start()`. */
  template <typename Universe, typename T = S>
  auto set_books(const Universe& universe) -> decltype(std::declval<T&>().set_books(universe)) {
    return stream_.set_books(universe);
  }

private:
  S stream_;
};

/** @brief A give-up as a run says it: fixed code and sentence. */
struct StreamReason {
  const char* code_;
  const char* message_;
};

/** @brief Any reason not known. */
inline constexpr StreamReason STREAM_FAILED{"failed", "the order stream stopped; the run polls as before"};

/** @brief The library's fixed reason `text`, matched exactly, as a run says it; `STREAM_FAILED` for any other. */
inline StreamReason stream_reason(const std::string& text) {
  struct Known {
    const char* text_;
    StreamReason reason_;
  };
  static constexpr Known KNOWN[]{
    {"no HTS ID (KIS_HTS_ID or \"hts_id\"), so no KIS order stream",
      {"no_hts_id", "the KIS login has no HTS ID, so the run has no order stream; the run polls as before"}},
    {"KIS refused the HTS ID for order notices (OPSP0017)",
      {"hts_id_refused", "KIS refused the login's HTS ID for order notices; the run polls as before"}},
    {"another connection already receives this app key's order notices (OPSP8996)",
      {"key_in_use", "another connection already receives this key's order notices; the run polls as before"}},
    {"the KIS approval-key request failed, so no KIS order stream",
      {"approval_failed", "KIS gave no approval key for the order stream; the run polls as before"}},
    {"Alpaca refused the keys or the trade_updates stream",
      {"refused", "the broker refused the order stream; the run polls as before"}},
    {"Kiwoom refused the order-notice registration (REG)",
      {"refused", "the broker refused the order stream; the run polls as before"}},
    {"Upbit refused the myOrder subscription",
      {"refused", "the broker refused the order stream; the run polls as before"}},
    {"Binance refused the user data stream subscription",
      {"refused", "the broker refused the order stream; the run polls as before"}},
    {"Toss refused the order-notice subscription",
      {"refused", "the broker refused the order stream; the run polls as before"}},
    {"Toss refused the subscription declaration",
      {"refused", "the broker refused the order stream; the run polls as before"}},
    {"the KIS order stream reconnected 5 times without holding a subscription",
      {"reconnect_limit", "the order stream lost its connection too often; the run polls as before"}},
    {"the Alpaca order stream reached its reconnect cap",
      {"reconnect_limit", "the order stream lost its connection too often; the run polls as before"}},
    {"the Kiwoom order stream reached its reconnect limit",
      {"reconnect_limit", "the order stream lost its connection too often; the run polls as before"}},
    {"the Upbit order stream reached its reconnect cap",
      {"reconnect_limit", "the order stream lost its connection too often; the run polls as before"}},
    {"the Binance order stream reached its reconnect cap",
      {"reconnect_limit", "the order stream lost its connection too often; the run polls as before"}},
    {"the Toss order stream reached its reconnect cap",
      {"reconnect_limit", "the order stream lost its connection too often; the run polls as before"}},
    {"the client has no rate-limit budget, so the reads a notice triggers could not be paced",
      {"unpaced", "the trading client is not paced, so the order stream did not start; the run polls as before"}},
  };
  for (const auto& known : KNOWN) {
    if (text == known.text_) {
      return known.reason_;
    }
  }
  return STREAM_FAILED;
}

/** @brief Any trades' give-up not known. */
inline constexpr StreamReason TRADES_FAILED{"failed", "the trade stream stopped; the run withdraws"};

/** @brief The library's fixed reason `text` for the trades, matched exactly, as a run says it; `TRADES_FAILED` else. */
inline StreamReason trade_stream_reason(const std::string& text) {
  struct Known {
    const char* text_;
    StreamReason reason_;
  };
  static constexpr Known KNOWN[]{
    {"the Kiwoom trade stream has no symbols", {"no_symbols", "the run has no symbols to stream; the run withdraws"}},
    {"more symbols than Kiwoom streams on one session (200)",
      {"too_many_symbols", "more symbols than the broker streams on one connection; the run withdraws"}},
    {"the client reads another tape than KRX, the one the trade stream carries",
      {"tape", "the run's bars come from another tape than the trades; the run withdraws"}},
    {"Kiwoom refused the trade registration (REG of 0B)",
      {"refused", "the broker refused the trade subscription; the run withdraws"}},
    {"Kiwoom refused the order-notice registration (REG)",
      {"refused", "the broker refused the stream's registration; the run withdraws"}},
    {"the Kiwoom stream reached its reconnect limit",
      {"reconnect_limit", "the stream lost its connection too often; the run withdraws"}},
  };
  for (const auto& known : KNOWN) {
    if (text == known.text_) {
      return known.reason_;
    }
  }
  return TRADES_FAILED;
}

/** @brief Any books' give-up not known. */
inline constexpr StreamReason BOOKS_FAILED{"failed", "the depth stream stopped"};

/** @brief The library's fixed reason `text` for the books, matched exactly, as a run says it; `BOOKS_FAILED` else. */
inline StreamReason depth_stream_reason(const std::string& text) {
  struct Known {
    const char* text_;
    StreamReason reason_;
  };
  static constexpr Known KNOWN[]{
    {"the Kiwoom depth stream has no symbols", {"no_symbols", "the run has no symbols to stream books for"}},
    {"more symbols than Kiwoom streams on one session (200)",
      {"too_many_symbols", "more symbols than the broker streams on one connection"}},
    {"a symbol is not a Kiwoom domestic code, the only kind the depth stream carries",
      {"refused", "the broker's depth stream does not take one of the run's symbols"}},
    {"Kiwoom refused the book registration (REG of 0D)", {"refused", "the broker refused the book subscription"}},
    {"Kiwoom refused the order-notice registration (REG)", {"refused", "the broker refused the stream's registration"}},
    {"the Kiwoom stream reached its reconnect limit", {"reconnect_limit", "the stream lost its connection too often"}},
  };
  for (const auto& known : KNOWN) {
    if (text == known.text_) {
      return known.reason_;
    }
  }
  return BOOKS_FAILED;
}

/**
 * @brief Writes `depth_stream` and `depth_record` into `start`: `starting` for a run with books, else null; the record
 *   file's path, else null.
 */
inline void depth_start_fields(bool books, const std::string& record, json::object& start) {
  start["depth_stream"] = books ? json::value("starting") : json::value(nullptr);
  start["depth_record"] = record.empty() ? json::value(nullptr) : json::value(record);
}

/**
 * @brief A book-reading run's bars so far, kept by value so the end and a pending `book_missing` outlive the source:
 *   the intraday bars delivered live with a top of book and without one, and the first without one.
 */
struct BookCounts {
  /** @brief Delivered with a top. */
  std::uint64_t attached_{0};
  /** @brief Delivered without one. */
  std::uint64_t missing_{0};
  /** @brief The first delivered without one: its symbol and its period end. */
  std::optional<std::pair<std::string, std::chrono::system_clock::time_point>> first_missing_;

  /** @brief `{"attached": n, "missing": n}`. */
  json::object fields() const {
    return json::object{{"attached", attached_}, {"missing", missing_}};
  }
};

/** @brief Writes `trade_stream` into `start`: `starting` for a run with a trade stream, else null. */
inline void trade_start_fields(bool trades, json::object& start) {
  start["trade_stream"] = trades ? json::value("starting") : json::value(nullptr);
}

/**
 * @brief Writes `order_stream` into `start`: null when `asked` is empty, `starting` with `order_stream_warning`, or
 *   `none` with `order_stream_reason`, either from `text`.
 */
inline void stream_start_fields(const std::string& asked, const std::string& text, json::object& start) {
  if (asked.empty()) {
    start["order_stream"] = nullptr;
    return;
  }
  start["order_stream"] = asked;
  if (asked == "none") {
    start["order_stream_reason"] = text;
  } else {
    start["order_stream_warning"] = text.empty() ? json::value(nullptr) : json::value(text);
  }
}

/**
 * @brief Says `subscribed` at the first readiness seen and `gave_up` once, as events named `event`; keeps the
 *   heartbeat's state.
 */
class StreamReport {
public:
  /**
   * @brief For `asked`: empty, `starting` or `none`.
   * @param asked What the start line said.
   * @param event The events' name: `order_stream`, or `trade_stream` for the trades.
   * @param reason_of The fixed reason of a give-up's text.
   */
  explicit StreamReport(
    const std::string& asked, const char* event = "order_stream",
    StreamReason (*reason_of)(const std::string&) = stream_reason
  )
  : state_(
      asked == "starting" ?
        "connecting" :
        asked == "none" ?
        "none" :
        ""
    ),
    event_(event),
    reason_of_(reason_of) {}

  /** @brief Samples `inbox` and hands `emit` the event a change calls for, stamped `at`. */
  template <typename Inbox, typename Emit>
  void sample(const Inbox& inbox, std::chrono::system_clock::time_point at, Emit&& emit) {
    observe(
      inbox.given_up(),
      [&inbox]() {
        return std::string(inbox.reason());
      },
      inbox.is_ready(), at, std::forward<Emit>(emit)
    );
  }

  /**
   * @brief Takes the stream's state and hands `emit` the event a change calls for, stamped `at`.
   * @param given_up Whether it gave up for the run.
   * @param reason Gives the give-up's text.
   * @param ready Whether it is subscribed (for trades: every lane acknowledged).
   * @param at The instant.
   * @param emit Takes an event.
   */
  template <typename Reason, typename Emit>
  void observe(bool given_up, Reason&& reason, bool ready, std::chrono::system_clock::time_point at, Emit&& emit) {
    if (gave_up_) {
      return;
    }
    if (given_up) {
      gave_up_ = true;
      state_ = "gave_up";
      const auto said = reason_of_(reason());
      emit(
        json::object{
          {"event", event_}, {"at", at_text(at)}, {"state", "gave_up"}, {"reason", said.code_},
          {"message", said.message_}
        }
      );
      return;
    }
    if (!ready) {
      state_ = "connecting";
      return;
    }
    state_ = "subscribed";
    if (!subscribed_) {
      subscribed_ = true;
      emit(json::object{{"event", event_}, {"at", at_text(at)}, {"state", "subscribed"}});
    }
  }

  /** @brief `connecting`, `subscribed`, `gave_up`, `none`, or empty when not asked. */
  const std::string& state() const noexcept {
    return state_;
  }

private:
  std::string state_;
  const char* event_;
  StreamReason (*reason_of_)(const std::string&);
  bool subscribed_{false};
  bool gave_up_{false};
};

#if defined(CMDATL_TRADE_STREAM)
/**
 * @brief The trades' minutes so far, for the heartbeat and the end: `attached` got flow, `missing` did not, counted
 *   at each symbol's REST read of a one-minute bar (the library's `FlowBuckets::count`).
 * @param flow The stream's buckets.
 * @return `{"attached": n, "missing": n}`.
 */
template <typename Flow>
json::object flow_minutes(const Flow& flow) {
  static_assert(static_cast<int>(algotradelib::FlowGap::NONE) == 0, "the gaps after NONE are the missing minutes");
  std::size_t missing = 0;
  for (std::size_t gap = 1; gap < algotradelib::flow_gap_count; ++gap) {
    missing += flow.count(static_cast<algotradelib::FlowGap>(gap));
  }
  return json::object{
    {"attached", static_cast<std::uint64_t>(flow.count(algotradelib::FlowGap::NONE))},
    {"missing", static_cast<std::uint64_t>(missing)},
  };
}
#endif

#if defined(CMDATL_DEPTH_STREAM)
/**
 * @brief Writes the books a run samples to `books.jsonl`, one line per book new since the last sample, at most once a
 *   second between broker calls: books in between are skipped, and a gap in `sequence` counts them. A failed open or
 *   write is said once, as a `depth_record` event, and recording stops; the run goes on.
 */
class BookRecorder {
public:
  /**
   * @brief For the lanes' symbols, in lane order; nothing is opened, and nothing is kept unless asked.
   * @param asked Whether the run records its books.
   * @param run_dir The run's directory, the file `books.jsonl` in it; empty, when asked, if it is not known (the open
   *   fails).
   * @param symbols The run's symbols, lane `i` being `symbols[i]`.
   */
  BookRecorder(bool asked, const std::string& run_dir, const std::vector<std::string>& symbols) : asked_(asked) {
    if (asked_) {
      path_ = run_dir.empty() ? std::string() : run_dir + "/books.jsonl";
      symbols_ = symbols;
      recorded_.assign(symbols_.size(), 0);
    }
  }

  BookRecorder(const BookRecorder&) = delete;
  BookRecorder& operator=(const BookRecorder&) = delete;

  /** @brief Closes the file. */
  ~BookRecorder() {
    close();
  }

  /** @brief The file's path, or empty when the run records nothing. */
  std::string path() const {
    return asked_ ? path_ : std::string();
  }

  /**
   * @brief Creates the file, readable by its owner only; it must not exist.
   * @param at The instant, for the event.
   * @param emit Takes the event of a failed open.
   */
  template <typename Emit>
  void open(std::chrono::system_clock::time_point at, Emit&& emit) {
    if (!asked_ || file_ != nullptr || stopped_) {
      return;
    }
    file_ = path_.empty() ? nullptr : std::fopen(path_.c_str(), "wbx");
    std::error_code ec;
    if (file_ != nullptr) {
      using std::filesystem::perms;
      std::filesystem::permissions(path_, perms::owner_read | perms::owner_write, ec);
    }
    if (file_ == nullptr || ec) {
      stop("open", at, std::forward<Emit>(emit));
    }
  }

  /**
   * @brief Writes each lane's book that is new since the last one written.
   * @param books The stream's books.
   * @param at The instant, for the event.
   * @param emit Takes the event of a failed write.
   */
  template <typename Books, typename Emit>
  void sample(const Books& books, std::chrono::system_clock::time_point at, Emit&& emit) {
    for (std::size_t lane = 0; lane < symbols_.size() && file_ != nullptr; ++lane) {
      const auto book = books.latest(lane, recorded_[lane]);
      if (!book) {
        continue;
      }
      recorded_[lane] = book->sequence_;
      const auto line = line_of(symbols_[lane], *book) + "\n";
      if (std::fwrite(line.data(), 1, line.size(), file_) != line.size() || std::fflush(file_) != 0) {
        stop("write", at, emit);
      }
    }
  }

  /**
   * @brief One book's line.
   * @param symbol The lane's symbol.
   * @param book The book.
   * @return The line, without its newline.
   */
  static std::string line_of(const std::string& symbol, const algotradelib::DepthSnapshot& book) {
    const auto levels = [](const std::vector<algotradelib::DepthLevel>& side) {
      json::array out;
      for (const auto& level : side) {
        out.push_back(json::array{json::value(level.price_.str()), json::value(level.quantity_.str())});
      }
      return out;
    };
    return json::serialize(
      json::object{
        {"symbol", symbol},
        {"venue", std::string(algotradelib::venue_name(book.instrument_.venue_))},
        {"sequence", book.sequence_},
        {"received_at", at_text(book.received_at_)},
        {"exchange_time", book.exchange_time_ ? json::value(at_text(*book.exchange_time_)) : json::value(nullptr)},
        {"indicative", book.indicative_},
        {"valid_until", book.valid_until_ ? json::value(at_text(*book.valid_until_)) : json::value(nullptr)},
        {"bids", levels(book.bids_)},
        {"asks", levels(book.asks_)},
      }
    );
  }

private:
  template <typename Emit>
  void stop(const char* reason, std::chrono::system_clock::time_point at, Emit&& emit) {
    close();
    stopped_ = true;
    emit(json::object{{"event", "depth_record"}, {"at", at_text(at)}, {"state", "stopped"}, {"reason", reason}});
  }

  void close() noexcept {
    if (file_ != nullptr) {
      std::fclose(file_);
      file_ = nullptr;
    }
  }

  bool asked_{false};
  std::string path_;
  std::vector<std::string> symbols_;
  std::vector<std::uint64_t> recorded_;
  std::FILE* file_{nullptr};
  bool stopped_{false};
};
#endif

#if defined(CMDATL_RUN_TEST_HOOKS)
/** @brief Test-only: a stream whose worker idles until `stop()`, for the mock run's driver. */
class IdleStream {
public:
  /** @brief Unused. */
  static constexpr std::chrono::seconds settle{1};

  /** @brief Stops. */
  ~IdleStream() {
    stop();
  }

  /** @brief Starts the worker; called once. */
  void start() {
    worker_ = std::thread([stopped = stopped_.get_future()] {
      stopped.wait();
    });
  }

  /** @brief Nothing. */
  void prepare() {}

  /** @brief Wakes and joins the worker. */
  void stop() {
    if (worker_.joinable()) {
      stopped_.set_value();
      worker_.join();
    }
  }

private:
  std::promise<void> stopped_;
  std::thread worker_;
};
#endif

} // namespace driver
} // namespace cmdatl
