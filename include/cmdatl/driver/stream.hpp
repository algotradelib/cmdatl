#pragma once

// A run's order stream as cmdatl wraps and reports it. Names no library stream API, so a driver without
// `build.order_stream` builds against an algotradelib that has none; the inbox's text is never printed.

#include "../system/process.hpp"
#include "./events.hpp"

#include <boost/json.hpp>

#include <chrono>
#include <string>
#include <type_traits>
#include <utility>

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
    {"the KIS order stream reconnected 5 times without holding a subscription",
      {"reconnect_limit", "the order stream lost its connection too often; the run polls as before"}},
    {"the Alpaca order stream reached its reconnect cap",
      {"reconnect_limit", "the order stream lost its connection too often; the run polls as before"}},
    {"the Kiwoom order stream reached its reconnect limit",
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

/** @brief Says `subscribed` at the first readiness seen and `gave_up` once; keeps the heartbeat's state. */
class StreamReport {
public:
  /** @brief For `asked`: empty, `starting` or `none`. */
  explicit StreamReport(const std::string& asked)
  : state_(
      asked == "starting" ?
        "connecting" :
        asked == "none" ?
        "none" :
        ""
    ) {}

  /** @brief Samples `inbox` and hands `emit` the event a change calls for, stamped `at`. */
  template <typename Inbox, typename Emit>
  void sample(const Inbox& inbox, std::chrono::system_clock::time_point at, Emit&& emit) {
    if (gave_up_) {
      return;
    }
    if (inbox.given_up()) {
      gave_up_ = true;
      state_ = "gave_up";
      const auto reason = stream_reason(inbox.reason());
      emit(
        json::object{
          {"event", "order_stream"}, {"at", at_text(at)}, {"state", "gave_up"}, {"reason", reason.code_},
          {"message", reason.message_}
        }
      );
      return;
    }
    if (!inbox.is_ready()) {
      state_ = "connecting";
      return;
    }
    state_ = "subscribed";
    if (!subscribed_) {
      subscribed_ = true;
      emit(json::object{{"event", "order_stream"}, {"at", at_text(at)}, {"state", "subscribed"}});
    }
  }

  /** @brief `connecting`, `subscribed`, `gave_up`, `none`, or empty when not asked. */
  const std::string& state() const noexcept {
    return state_;
  }

private:
  std::string state_;
  bool subscribed_{false};
  bool gave_up_{false};
};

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
