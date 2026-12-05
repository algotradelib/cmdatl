#pragma once

// The account drivers' program header: the hand-written test program, stating `atls_reads_data` as atlc does for every
// program, since an account driver refuses one that does not (`tests/no-data-facts` keeps the program without it).

#include "../run-strategy.hpp"

#include <algotradelib/backtest>

#include <utility>
#include <vector>

/** @brief The test program, stating that it has no data {}. */
struct Program : runtest::Program {
  using runtest::Program::Program;
  /** @brief Whether it has data {}: no. */
  static constexpr bool atls_reads_data = false;
};

/**
 * @brief The fill model, as atlc's header gives it: unchanged.
 * @param model The model.
 * @return The model.
 */
inline algotradelib::backtest::NextBarFillModel program_fills(algotradelib::backtest::NextBarFillModel model) {
  return model;
}

/**
 * @brief The program's measures: none.
 * @return None.
 */
inline std::vector<std::pair<const char*, double (*)(const algotradelib::backtest::MeasureInput&)>> program_measures() {
  return {};
}
