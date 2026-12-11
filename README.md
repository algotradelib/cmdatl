# cmdatl

<!-- badges: start -->
[![cmake-check](https://github.com/algotradelib/cmdatl/actions/workflows/cmake-check.yaml/badge.svg?branch=main)](https://github.com/algotradelib/cmdatl/actions/workflows/cmake-check.yaml?query=branch%3Amain)
[![codecov](https://codecov.io/gh/algotradelib/cmdatl/graph/badge.svg)](https://codecov.io/gh/algotradelib/cmdatl)
<!-- badges: end -->

cmdatl is [algotradelib](https://github.com/algotradelib/algotradelib) from the command line.
Write a strategy in [atls](https://github.com/algotradelib/atlc), describe the run in a TOML file, and backtest it or run it with one command, without writing C++.
An AI agent can use the same commands to read an account and place orders one at a time, inside limits the operator sets.

## Quick start

From a clone, with cmdatl and atlc installed ([Install](#install)).

Backtest a strategy:

```sh
cmdatl strategy backtest examples/mean-reversion.toml
```

Read the example mock account and plan an order:

```sh
export CMDATL_CONFIG=$PWD/examples/mock.toml
cmdatl status
cmdatl order plan AAA --target 10 --limit 102 # sends nothing; replies with a plan id
```

Run a strategy on a mock market:

```sh
cmdatl run examples/run.toml # its events, then its reply
```

Placing a plan and following it to its fill are in [Orders](docs/orders.md) and [The mock account](docs/mock-account.md); a strategy of your own starts with `cmdatl strategy new` ([Strategies](docs/strategies.md)).

## Notes

- The account and order commands (`status`, `order`, ...) work on a mock account: a market simulated from stored daily bars, with no broker and no network.
- `cmdatl run` also trades a KIS, Kiwoom or Toss account the operator's file names, a demo account (모의투자) unless the file says otherwise (Toss has no demo: `env = "real"`, real money); see [Runs](docs/runs.md).
  On such an account `status`, `account`, `quote` and `order list` read the account, and the order commands work, of which only `order place` and `order cancel` send (real orders on `env = "real"`); `clock` answers `unsupported.broker`.
- On an Alpaca account (paper trading unless `env = "real"`) the same commands work.
  Alpaca states no buying power, so without `limits.budget` it takes sells only and `cmdatl run` is refused; with it, runs start and buys go ahead within the run's cash (see [A run budget](docs/runs.md#a-run-budget)).
- On an Upbit account (KRW markets, real money only: `env = "real"`) the same commands and runs work, in whole units (see [An Upbit account](docs/runs.md#an-upbit-account)).
- On a Binance Spot testnet account (USDT markets, test money only: `env = "demo"`) the same commands and runs work, in whole units (see [A Binance account](docs/runs.md#a-binance-account)).
- Nothing is placed until the operator creates the armed file.
- Broker logins are kept in the macOS keychain, so a run on a broker's account, a command on a built-in broker's account, or a backtest that fetches its bars through a broker or a broker folder, needs macOS.
  A cmdatl built with `CMDATL_AUTH_ENV` reads them from environment variables instead, on macOS and on Linux, where it is untested with a broker; not on Windows ([Broker logins](docs/logins.md#logins-from-environment-variables)).
  Everything else works on Linux too.

## Architecture

How cmdatl's parts use algotradelib's modules and atlc:

![cmdatl and algotradelib](docs/architecture.png)

## Install

cmdatl needs a C++17 compiler, CMake 3.20 or later, and algotradelib [as an installed package](https://github.com/algotradelib/algotradelib/blob/main/doxygen/index.md#as-an-installed-package), with the Boost 1.87 and OpenSSL 3.0 it was built with installed too.
It is built and tested on Linux and macOS; Windows is not supported yet.

```sh
export OPENSSL_ROOT_DIR=$(brew --prefix openssl@3) # macOS only: Homebrew's OpenSSL 3 is not on the default paths
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/path/to/algotradelib/prefix
cmake --build build
cmake --install build --prefix /your/prefix # bin/cmdatl, include/cmdatl/replay/, share/cmdatl/skills/
```

`-DCMDATL_FETCH_DEPS=ON` downloads CLI11 and toml++ when they are not installed.
Backtests and runs also need CMake, a C++17 compiler and atlc at run time: see [What backtests and runs need](docs/install.md).

## Documentation

- [What backtests and runs need](docs/install.md): atlc, CMake and the variables a strategy's build passes on.
- [Strategies](docs/strategies.md): new programs, backtests and the examples.
- [Run settings](docs/run-spec.md): every setting of a run spec, also `cmdatl strategy reference run-spec`.
- [The mock account](docs/mock-account.md): the operator's file, the armed file, the account's state, and when orders fill.
- [Orders](docs/orders.md): plans, placements, cancels, reconciling and releasing.
- [Runs](docs/runs.md): a strategy on the live runner, on a mock market or a KIS account.
- [Broker logins](docs/logins.md): `cmdatl auth`.
- [Your own broker or data vendor](docs/brokers.md): broker folders in your project, named by their path.
- [Output](docs/output.md): formats, fields and exit codes.
- [Your own replay](docs/replay.md): the installed replay headers.
- [Guides and skills](docs/guides.md): the agent and strategy guides.

## Acknowledgements

This project was developed with the assistance of generative AI tools.

## Disclaimer

cmdatl is released under the MIT license; see [LICENSE](LICENSE).
The software is provided as is, without warranty of any kind, and the authors are not liable for any loss, including trading losses, arising from its use.
Nothing in this repository is investment advice.
