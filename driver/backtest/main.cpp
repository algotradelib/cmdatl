#include "program.hpp"

#if defined(CMDATL_FETCH_ADAPTER)
#include "adapter/adapter.hpp"
#elif defined(CMDATL_FETCH_BUILTIN)
#include "broker.hpp"

#include <cmdatl/brokers/connect.hpp>

static_assert(
  cmdatl::brokers::facts_of<BuiltinClient>().name_ == CMDATL_DRIVER_BROKER,
  "the driver's broker.hpp names another broker than CMDATL_DRIVER_BROKER"
);
#endif
#if defined(CMDATL_FETCH_ADAPTER) || defined(CMDATL_FETCH_BUILTIN)
#include <cmdatl/replay/fetch.hpp>
#include <cmdatl/system/credential_pipe.hpp>
#endif

#include <cmdatl/replay/replay.hpp>

#include <optional>
#include <string>

/**
 * @brief Replays the program; see `cmdatl::replay::main` (and `cmdatl::replay::fetch_main` with an adapter).
 * @param argc The count.
 * @param argv The settings, each `key=value`.
 * @return 0 after printing the report, 1 with an `error:` line, 3 when a fetch failed, 5 for a program that reads the
 *   book without `replay.undefined_book = true` (`cmdatl::replay::book_refusal`), having read and fetched nothing.
 */
int main(int argc, char** argv) {
#if defined(CMDATL_FETCH_ADAPTER) || defined(CMDATL_FETCH_BUILTIN)
  // The login first, whatever happens next: the descriptor is closed once read; `strategy backtest` frames one.
  const auto payload = cmdatl::sys::read_staged_credentials();
  const auto documents = payload ? cmdatl::sys::unframe_credentials(*payload, 1) : std::nullopt;
  const auto login = documents ? std::optional<std::string>(documents->front()) : std::nullopt;
  if (const int refused = cmdatl::replay::book_refusal<Program>(argc, argv)) {
    return refused;
  }
  return cmdatl::replay::fetch_main<Program>(
    argc, argv, program_fills, program_measures,
    [](const std::string& document, const std::string& options, const std::string& env) {
#if defined(CMDATL_FETCH_ADAPTER) && defined(CMDATL_ADAPTER_SPEC)
      return cmdatl_adapter::connect(document, options, env);
#elif defined(CMDATL_FETCH_ADAPTER)
      (void)env;
      return cmdatl_adapter::connect(document, options);
#else
      (void)env;
      return cmdatl::brokers::connect_bars<BuiltinClient>(document, options);
#endif
    },
    login
  );
#else
  if (const int refused = cmdatl::replay::book_refusal<Program>(argc, argv)) {
    return refused;
  }
  return cmdatl::replay::main<Program>(argc, argv, program_fills, program_measures);
#endif
}
