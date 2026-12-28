#pragma once

#include <algotradelib/backtest>

inline std::optional<algotradelib::Decimal64> decision_close(const algotradelib::backtest::MarketPriceInput& in) {
  return in.decision_price_ ? in.decision_price_ : in.next_.bar_.open_;
}
