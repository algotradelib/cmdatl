#pragma once

// The account's record of what the broker accepted from cmdatl: one line per acknowledged placement, with the whole
// reference the broker gave (its number, and on KIS its branch), which the library's journal does not keep. A run and
// `order cancel` withdraw an order only when this record and the journal both show it acknowledged today.

#include "../system/files.hpp"
#include "../system/lock.hpp"

#include <algotradelib/broker>

#include <boost/json.hpp>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace cmdatl {

namespace atl = algotradelib;

/**
 * @brief One placement the broker accepted, as the record keeps it.
 * @tparam Tag The broker's tag.
 */
template <typename Tag>
struct AcceptedOrder {
  /** @brief The account's market day it was accepted on, as days from 1970-01-01. */
  std::int64_t day_{0};
  /** @brief The reference the broker gave it. */
  atl::OrderRef<Tag> ref_;
  /** @brief The instrument's symbol. */
  std::string symbol_;
  /** @brief The side. */
  atl::OrderSide side_{atl::OrderSide::BUY};
  /** @brief The quantity. */
  atl::Decimal64 quantity_;
  /** @brief The limit, when it had one. */
  std::optional<atl::Decimal64> price_;
};

/**
 * @brief The record as read: every line, or `ok_` false when the file could not be read whole or a line is not one of
 *   this account's (then nothing is owned by it).
 * @tparam Tag The broker's tag.
 */
template <typename Tag>
struct AcceptedRecord {
  /** @brief Whether the file was absent, or read whole with every line valid. */
  bool ok_{false};
  /** @brief The lines, in the file's order. */
  std::vector<AcceptedOrder<Tag>> orders_;
};

/** @brief The largest record read, in bytes. */
inline constexpr std::size_t ACCEPTED_RECORD_MAX = std::size_t(64) << 20;

/**
 * @brief One acknowledged placement as the record's line, with its newline.
 * @tparam Tag The broker's tag.
 * @param scope The account's journal scope.
 * @param order The placement.
 * @return The line.
 */
template <typename Tag>
std::string accepted_line(const std::string& scope, const AcceptedOrder<Tag>& order) {
  boost::json::object line{
    {"v", 1},
    {"scope", scope},
    {"day", order.day_},
    {"primary", order.ref_.primary_},
    {"secondary", order.ref_.secondary_},
    {"symbol", order.symbol_},
    {"side", order.side_ == atl::OrderSide::BUY ? "buy" : "sell"},
    {"quantity", order.quantity_.str()},
  };
  line["price"] = order.price_ ? boost::json::value(order.price_->str()) : boost::json::value(nullptr);
  return boost::json::serialize(line) + "\n";
}

/**
 * @brief Appends one acknowledged placement to the record and flushes it to disk, while the account's lock is still
 *   the one held: the file is created private, never followed through a link, and must be a regular file with one name.
 * @tparam Tag The broker's tag.
 * @param path The record.
 * @param scope The account's journal scope, written on the line.
 * @param lock The account's lock, held.
 * @param order The placement.
 * @return Whether the whole line reached the disk.
 */
template <typename Tag>
bool append_accepted(
  const std::string& path, const std::string& scope, const OwnerLock& lock, const AcceptedOrder<Tag>& order
) {
  if (!lock.still_at_path()) {
    return false;
  }
  const auto text = accepted_line(scope, order);
  const int fd = open_lifted(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    return false;
  }
  int error = 0;
  std::size_t written = 0;
  const bool ok =
    single_regular(fd, error) && write_whole(fd, text.data(), text.size(), written) == 0 && sys::fsync(fd) == 0;
  ::close(fd);
  return ok;
}

/**
 * @brief Reads the record: an absent file is an empty record; a file that is not a regular file with one name, cannot
 *   be read whole, or holds a line that is not a whole, valid line of this scope is not `ok_`.
 * @tparam Tag The broker's tag.
 * @param path The record.
 * @param scope The account's journal scope.
 * @return The record.
 */
template <typename Tag>
AcceptedRecord<Tag> read_accepted(const std::string& path, const std::string& scope) {
  AcceptedRecord<Tag> record;
  const int fd = open_lifted(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    record.ok_ = errno == ENOENT;
    return record;
  }
  std::string text;
  int error = 0;
  const bool whole =
    single_regular(fd, error) && read_whole(fd, ACCEPTED_RECORD_MAX, text).status_ == FileRead::Status::OK;
  ::close(fd);
  if (!whole || (!text.empty() && text.back() != '\n')) {
    return record;
  }
  std::size_t start = 0;
  while (start < text.size()) {
    const auto end = text.find('\n', start);
    boost::system::error_code ec;
    const auto parsed = boost::json::parse(text.substr(start, end - start), ec);
    start = end + 1;
    const auto* line = parsed.if_object();
    if (ec || line == nullptr) {
      return record;
    }
    const auto text_of = [line](const char* key) -> const boost::json::string* {
      const auto* found = line->if_contains(key);
      return found == nullptr ? nullptr : found->if_string();
    };
    const auto* version = line->if_contains("v");
    const auto* day = line->if_contains("day");
    const auto* price = line->if_contains("price");
    const auto* side = text_of("side");
    const auto* quantity = text_of("quantity");
    if (
      version == nullptr || !version->is_int64() || version->as_int64() != 1 || text_of("scope") == nullptr ||
      *text_of("scope") != scope || day == nullptr || !day->is_int64() || text_of("primary") == nullptr ||
      text_of("primary")->empty() || text_of("secondary") == nullptr || text_of("symbol") == nullptr ||
      side == nullptr || (*side != "buy" && *side != "sell") || quantity == nullptr || price == nullptr ||
      !(price->is_null() || price->is_string())
    ) {
      return record;
    }
    AcceptedOrder<Tag> order;
    order.day_ = day->as_int64();
    order.ref_.primary_ = std::string(*text_of("primary"));
    order.ref_.secondary_ = std::string(*text_of("secondary"));
    order.symbol_ = std::string(*text_of("symbol"));
    order.side_ = *side == "buy" ? atl::OrderSide::BUY : atl::OrderSide::SELL;
    try {
      order.quantity_ = atl::Decimal64::parse(std::string(*quantity));
      if (price->is_string()) {
        order.price_ = atl::Decimal64::parse(std::string(price->as_string()));
      }
    } catch (const std::exception&) {
      return record;
    }
    record.orders_.push_back(std::move(order));
  }
  record.ok_ = true;
  return record;
}

} // namespace cmdatl
