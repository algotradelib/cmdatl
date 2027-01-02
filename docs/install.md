# What backtests and runs need

Backtests and runs compile each strategy at run time, so they also need CMake and a C++17 compiler, the algotradelib cmdatl was built against, and `atlc`, the atls compiler, on `PATH` or named by `CMDATL_ATLC` ([its install](https://github.com/algotradelib/atlc#install): `cargo install --git https://github.com/algotradelib/atlc`, with a Rust toolchain).
Those builds find algotradelib where cmdatl was built against it.
When it is not there, as with a downloaded cmdatl, CMake searches for exactly the same version, also beside each `bin` folder on `PATH`: with `~/.local/bin` on `PATH`, in `~/.local/lib/cmake/algotradelib`.
CMake finds Boost, OpenSSL and Eigen in the prefix algotradelib is installed in, in `CMAKE_PREFIX_PATH`, and in the system's paths.
Export `CMAKE_PREFIX_PATH`, for a build of cmdatl from source and for every backtest and run, only when they live elsewhere; a changed value builds each strategy once more.
`OPENSSL_ROOT_DIR`, `BOOST_ROOT`, `Boost_ROOT` and `Eigen3_ROOT` (and `DUCKDB_ROOT` for a store) each name one package's folder.
Install Eigen if a strategy uses `roll_ols` with `build.indicators = "naive"`, or if a run spec's header includes Eigen.
The Homebrew tap's cmdatl installs Eigen as a dependency, which CMake's usual search finds.
A changed `Eigen3_ROOT` builds the program in a new cache entry, and `cmdatl cache clean` makes the next build look for Eigen again.
atlc only translates a program to C++; cmdatl builds that once per program, keeps the build, and replays it.
A backtest that reads a Parquet store also needs DuckDB's C library, named by the `[build]` table's `duckdb` or by `DUCKDB_ROOT`.
`cmdatl strategy reference` needs atlc only; `cmdatl strategy new` needs neither.
A broker named by an [atlbroker spec](brokers.md#a-broker-named-by-its-spec) also needs [atlbroker](https://github.com/algotradelib/atlbroker), on `PATH`, named by `CMDATL_ATLBROKER`, or by the operator's file's `atlbroker` key.

On Linux, `cmdatl auth login` needs libsecret (`libsecret-1-0` on Debian and Ubuntu) and a keyring such as GNOME Keyring, which desktops usually bring.

## Windows

On Windows 10 version 1903 or later, cmdatl backtests, reads accounts, places orders and runs strategies as on macOS and Linux.

- `cmdatl auth login` keeps [broker logins](logins.md) in Credential Manager.
- [Broker folders and atlbroker specs](brokers.md) do not work yet.
- Stop a run with Ctrl-C or Ctrl-Break, and wait for its reply.
  Closing the window gives it about 5 seconds, and `taskkill /F` none, so its orders can stay: `cmdatl order list` shows them.
- The accounts' state is in `cmdatl\state` in an absolute `XDG_STATE_HOME`, else in `%LOCALAPPDATA%`, the builds in `%LOCALAPPDATA%\cmdatl`, and the access tokens in `%LOCALAPPDATA%\algotradelib`.
  Clear the builds with `cmdatl cache clean`, never by deleting their folder.
- When you set `XDG_CACHE_HOME`, name a folder only you can open, since the access tokens are kept there.

The [installer](https://github.com/algotradelib/install) puts the `windows-x64` package of cmdatl, atlc and algotradelib in one folder.
The package needs Microsoft's Visual C++ runtime (x64), which comes with Visual Studio.
Backtests and runs also need Visual Studio's C++ compiler, CMake, Boost and OpenSSL 3.2 or later.

To build cmdatl from source instead, against an installed algotradelib, Boost and OpenSSL:

```powershell
$env:CMAKE_PREFIX_PATH = "C:/algotradelib;C:/vcpkg/installed/x64-windows-static-md-release"
cmake -S . -B build -DCMDATL_FETCH_DEPS=ON
cmake --build build --config Release
```

The second folder is Boost's, here from vcpkg, whose static Boost needs this triplet; keep the variable set for every backtest and run.
