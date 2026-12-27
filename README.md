# cmdatl

<!-- badges: start -->
[![Release](https://img.shields.io/github/v/release/algotradelib/cmdatl)](https://github.com/algotradelib/cmdatl/releases/latest)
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

`cmdatl run` and the account and order commands also work on a broker's account, demo or real: see [Runs](docs/runs.md).
Nothing is placed on any account until the operator creates its [armed file](docs/mock-account.md).

## Install

On Linux and macOS:

```sh
curl -fsSL https://raw.githubusercontent.com/algotradelib/install/main/install.sh | sh
```

On Windows, in PowerShell:

```powershell
irm https://raw.githubusercontent.com/algotradelib/install/main/install.ps1 | iex
```

This installs cmdatl with the atlc and algotradelib it needs.
The [installer](https://github.com/algotradelib/install) has the supported systems, the options and what else to install.
[Broker logins](docs/logins.md) are in the system's store (the macOS keychain, the Linux keyring or Windows' Credential Manager), or in environment variables.
What to know on Windows: [Windows](docs/install.md#windows).

## Documentation

- [Strategies](docs/strategies.md) and their [run settings](docs/run-spec.md)
- [Runs](docs/runs.md), on a mock market or a broker's account
- [Orders](docs/orders.md) and [the mock account](docs/mock-account.md)
- [Broker logins](docs/logins.md)
- [Your own broker or data vendor](docs/brokers.md)
- [Guides for AI agents and strategies](docs/guides.md)
- [Output](docs/output.md), [your own replay](docs/replay.md) and [what backtests and runs need](docs/install.md)

![cmdatl and algotradelib](docs/architecture.png)

## Acknowledgements

This project was developed with the assistance of generative AI tools.

## Disclaimer

cmdatl is released under the MIT license; see [LICENSE](LICENSE).
The software is provided as is, without warranty of any kind, and the authors are not liable for any loss, including trading losses, arising from its use.
Nothing in this repository is investment advice.
