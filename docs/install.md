# What backtests and runs need

Backtests and runs compile each strategy at run time, so they also need CMake and a C++17 compiler, the algotradelib cmdatl was built against, and `atlc`, the atls compiler, on `PATH` or named by `CMDATL_ATLC` ([its install](https://github.com/algotradelib/atlc#install): `cargo install --git https://github.com/algotradelib/atlc`, with a Rust toolchain).
Those builds find algotradelib where cmdatl was built against it.
When it is not there, as with a downloaded cmdatl, CMake searches for exactly the same version, also beside each `bin` folder on `PATH`: with `~/.local/bin` on `PATH`, in `~/.local/lib/cmake/algotradelib`.
Neither goes through `CMAKE_PREFIX_PATH`: of the variables that locate packages they pass on only `OPENSSL_ROOT_DIR`, `BOOST_ROOT`, `Boost_ROOT` and `Eigen3_ROOT` (and `DUCKDB_ROOT` for a store).
Export them, for a build of cmdatl from source and for every backtest and run, only when OpenSSL, Boost or Eigen live outside the library's prefix and the system's paths.
Install Eigen if a strategy uses `roll_ols` with `build.indicators = "naive"`, or if a run spec's header includes Eigen.
A fresh build finds Eigen in `Eigen3_ROOT`, then in the prefix algotradelib is installed in, then in CMake's usual locations.
The Homebrew tap's cmdatl installs Eigen as a dependency, which CMake's usual search finds.
A changed `Eigen3_ROOT` builds the program in a new cache entry, and `cmdatl cache clean` makes the next build look for Eigen again; either finds it only where it is installed.
atlc only translates a program to C++; cmdatl builds that once per program, keeps the build, and replays it.
A backtest that reads a Parquet store also needs DuckDB's C library, named by the `[build]` table's `duckdb` or by `DUCKDB_ROOT`.
`cmdatl strategy reference` needs atlc only; `cmdatl strategy new` needs neither.
A broker named by an [atlbroker spec](brokers.md#a-broker-named-by-its-spec) also needs [atlbroker](https://github.com/algotradelib/atlbroker), on `PATH`, named by `CMDATL_ATLBROKER`, or by the operator's file's `atlbroker` key.

## Windows

On Windows 10 version 1903 or later, this version of cmdatl backtests and evaluates strategies on bars from CSV files.

- These work: `cmdatl strategy new`, `strategy reference`, `strategy backtest`, `strategy evaluate`, `cache dir`, `env`, `guide`, `schema` and `help`.
- These do not work yet and answer `unavailable.platform`: `cmdatl run`, `status`, `account`, `quote`, `clock`, the `order` commands, `cache size`, `cache clean`, and bars from stdin, a Parquet store or a broker.
- `cmdatl auth login` keeps no login: this version has no credential store on Windows.

There is no package or installer for Windows yet.
Build cmdatl from source with Microsoft's C++ compiler, against an installed algotradelib, Boost and OpenSSL:

```powershell
$env:CMAKE_PREFIX_PATH = "C:/algotradelib;C:/vcpkg/installed/x64-windows-static-md-release"
cmake -S . -B build -DCMDATL_FETCH_DEPS=ON
cmake --build build --config Release
```

The second folder is Boost's, here from vcpkg, whose static Boost needs this triplet; keep the variable set for every backtest.
Builds are cached in `%LOCALAPPDATA%\cmdatl`; delete that folder, while no backtest runs, to clear them.
