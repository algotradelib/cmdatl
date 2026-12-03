#pragma once

// A run's order stream, as cmdatl wraps and reports it: `NoOrderStream` for a run without one, `MaskedStream`, which
// keeps the stop signals on the run thread, and what the events say of it.
//
// Nothing here names the library's stream API: a driver built without `build.order_stream` includes this file too and
// builds against an algotradelib that has none. Only `driver/main.cpp` picks the library's stream type, under
// `CMDATL_ORDER_STREAM`.
//
// The library's inbox keeps the text a stream gave up with, which can be an exception's (`what()`). It is never
// printed: `stream_reason` maps the library's fixed reasons, by exact text, to cmdatl's codes, and anything else to
// `failed`.

#include "../system/process.hpp"
#include "./events.hpp"

#include <boost/json.hpp>

#include <chrono>
#include <string>
#include <type_traits>
#include <utility>

#if defined(CMDATL_RUN_TEST_HOOKS)
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

#if !defined(_WIN32)
#include <pthread.h>
#include <signal.h>
#endif

namespace cmdatl {
namespace driver {

namespace json = boost::json;

/** @brief A run's stream when it has none: `trade_on_rails` then builds the library's source without one. */
struct NoOrderStream {};

/** @brief Why an opted-in run on a built-in broker has no stream: the library gives that broker none. */
inline constexpr const char* NO_BROKER_STREAM = "this broker has no order stream in this algotradelib";
/** @brief Why an opted-in run on a broker folder's account has no stream. */
inline constexpr const char* NO_FOLDER_STREAM = "a broker folder has none";

/**
 * @brief Blocks SIGINT, SIGTERM and SIGHUP on the calling thread for its life, and restores the thread's mask on every
 *   path; a signal that arrives meanwhile stays pending and reaches the thread at the restore.
 */
class StopSignalsBlocked {
public:
  /** @brief Blocks them. */
  StopSignalsBlocked() noexcept {
#if !defined(_WIN32)
    const auto blocked = stop_signals();
    restore_ = ::pthread_sigmask(SIG_BLOCK, &blocked, &saved_) == 0;
#endif
  }

  StopSignalsBlocked(const StopSignalsBlocked&) = delete;
  StopSignalsBlocked& operator=(const StopSignalsBlocked&) = delete;

  /** @brief Restores the mask it found. */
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
 * @brief A broker's order stream whose threads never take a stop signal: `start()` and `prepare()` run with SIGINT,
 *   SIGTERM and SIGHUP blocked, so the worker and any helper thread they start (Asio's resolver, KIS's approval
 *   request) inherit the blocked mask. The handler's flag then has one writer, the run thread, and a signal still
 *   interrupts the run thread's write to a full output.
 * @tparam S The library's stream type.
 */
template <typename S>
class MaskedStream {
public:
  /** @brief How long after a notice the broker's REST reads show it: the stream's own. */
  static constexpr std::remove_cv_t<decltype(S::settle)> settle = S::settle;

  /**
   * @brief Builds the stream; nothing starts.
   * @tparam Args What the stream is built from.
   * @param args The TLS context, the client and the account, for the library's streams.
   */
  template <typename... Args>
  explicit MaskedStream(Args&&... args) : stream_(std::forward<Args>(args)...) {}

  MaskedStream(const MaskedStream&) = delete;
  MaskedStream& operator=(const MaskedStream&) = delete;

  /** @brief Starts the stream with the stop signals blocked. */
  void start() {
    const StopSignalsBlocked blocked;
    stream_.start();
  }

  /** @brief The stream's step between REST calls, with the stop signals blocked. */
  void prepare() {
    const StopSignalsBlocked blocked;
    stream_.prepare();
  }

  /** @brief Stops the stream (also its destructor's). */
  void stop() {
    stream_.stop();
  }

  /**
   * @brief The stream's inbox.
   * @return It.
   */
  auto& inbox() noexcept {
    return stream_.inbox();
  }

private:
  S stream_;
};

/** @brief Why a stream gave up, as a run says it: a fixed code and a fixed sentence. */
struct StreamReason {
  /** @brief The code. */
  const char* code_;
  /** @brief The sentence. */
  const char* message_;
};

/** @brief What a run says when the reason is not one it knows. */
inline constexpr StreamReason STREAM_FAILED{"failed", "the order stream stopped; the run polls as before"};

/**
 * @brief The library's fixed reason, by its exact text, as a run says it; `STREAM_FAILED` for any other text, so the
 *   text itself is never shown.
 * @param text The inbox's reason.
 * @return The code and the sentence.
 */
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
 * @brief The start line's order-stream fields: `order_stream` null when the run spec did not ask; `starting` with
 *   `order_stream_warning` (the broker's exclusive use, or null); `none` with `order_stream_reason`.
 * @param asked `""` (not asked), `"starting"` or `"none"`.
 * @param text The warning or the reason.
 * @param start The start line.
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
 * @brief What a run has said of its stream: `subscribed` at the first readiness it observes (the inbox can clear it
 *   between samples), `gave_up` once, with a fixed reason; and the state the heartbeat shows.
 */
class StreamReport {
public:
  /**
   * @brief A report for a run.
   * @param asked `""` (not asked), `"starting"` or `"none"`, as the start line says.
   */
  explicit StreamReport(const std::string& asked)
  : state_(
      asked == "starting" ?
        "connecting" :
        asked == "none" ?
        "none" :
        ""
    ) {}

  /**
   * @brief Samples the stream's inbox, and writes the event its change calls for.
   * @tparam Inbox The library's inbox: `is_ready()`, `given_up()`, `reason()`.
   * @tparam Emit A callable taking an event.
   * @param inbox The inbox.
   * @param at Now.
   * @param emit Writes the event.
   */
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

  /**
   * @brief The heartbeat's field: `connecting`, `subscribed`, `gave_up` or `none`; empty when the run spec did not
   *   ask.
   * @return It.
   */
  const std::string& state() const noexcept {
    return state_;
  }

private:
  std::string state_;
  bool subscribed_{false};
  bool gave_up_{false};
};

#if defined(CMDATL_RUN_TEST_HOOKS)
/**
 * @brief Test-only: a stream whose worker thread waits idle until `stop()`, so a mock run's driver has a thread that
 *   must not take the stop signals (`run_main`). Compiled only where `CMDATL_RUN_TEST_HOOKS` is defined.
 */
class IdleStream {
public:
  /** @brief Unused: the stream raises no notice. */
  static constexpr std::chrono::seconds settle{1};

  IdleStream() = default;
  IdleStream(const IdleStream&) = delete;
  IdleStream& operator=(const IdleStream&) = delete;

  /** @brief Stops the worker. */
  ~IdleStream() {
    stop();
  }

  /** @brief Starts the worker, once. */
  void start() {
    if (worker_.joinable()) {
      return;
    }
    worker_ = std::thread([this] {
      std::unique_lock<std::mutex> lock(mutex_);
      woken_.wait(lock, [this] {
        return stopping_;
      });
    });
  }

  /** @brief Nothing to hand over. */
  void prepare() {}

  /** @brief Wakes the worker and joins it. */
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

private:
  std::mutex mutex_;
  std::condition_variable woken_;
  bool stopping_{false};
  std::thread worker_;
};
#endif

} // namespace driver
} // namespace cmdatl
