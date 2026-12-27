# Your own broker or data vendor

A broker or data vendor cmdatl was not built for is a broker folder, kept where you like: in your project beside your strategies, or in a git submodule of it.
You name the folder by its path: `bars.adapter` in a run spec, `account.adapter` in the operator's file, and `--adapter` for `auth login`.
The same keys take an [atlbroker spec](#a-broker-named-by-its-spec), a `.toml` file cmdatl generates the adapter from.
The folder holds `broker.toml`, what `auth login` asks and which options the adapter takes, and `adapter.hpp`, an algotradelib broker adapter cmdatl compiles into a run's or a backtest's driver, with the headers it includes by a relative path inside the folder.

```text
my-project/
  dip.atls
  daily.toml        # [bars] source = "myvendor", adapter = "adapters/myvendor"
  adapters/         # a folder, or a git submodule holding one folder per adapter
    myvendor/
      broker.toml
      adapter.hpp
      src/client.hpp
```

```toml
display = "My vendor"
data_only = true # a market-data vendor: a backtest's bars, never an account
demo = false # whether it has a demo environment
variables = "MYVENDOR" # optional: what its login's environment variables start with
[[fields]]
name = "api_token" # the key in the stored login
prompt = "API token: "
secret = true # asked without echo, never shown
variable = "API_TOKEN" # with variables: MYVENDOR_API_TOKEN
[[options]]
name = "exchange" # the key in [bars.options] or [account.options]
type = "string" # string, integer, number or boolean
required = true # a run that leaves it out is refused
choices = ["US", "KO"] # optional, for a string or an integer
```

```cpp
// adapter.hpp: algotradelib and the Boost.JSON its target carries (no other include path or library), in namespace cmdatl_adapter
namespace cmdatl_adapter {
using Client = my::Client; // a blocking client with algotradelib::BrokerTraits<Client>
struct Connection {
  std::shared_ptr<Client> client_;
  algotradelib::BrokerTraits<Client>::Account account_;
  std::string account_id_; // the account the login drives, stable and never a credential (empty for a vendor)
  bool demo_{false};
};
// The stored login's JSON, and the options' (a JSON object); throws on what it cannot use.
Connection connect(const std::string& login, const std::string& options);
}
```

```toml
# daily.toml
strategy = "dip.atls"
[bars]
source = "myvendor"
adapter = "adapters/myvendor" # relative to this file
count = 500
store_root = "store"
[bars.options]
exchange = "US" # declared in broker.toml
[instruments]
stock = "AAPL"
[replay]
market = "us"
```

```sh
cmdatl auth login --broker myvendor --adapter adapters/myvendor # asks broker.toml's fields
cmdatl strategy backtest daily.toml
```

- The name (`myvendor`) is what the login is stored under and what replies show; the folder's own name does not matter.
- A path is relative to the file that writes it (`--adapter`: to the working directory); `..` and links in it are resolved by the system.
- `bars.adapter` is written in the run spec, never on the command line: it selects code cmdatl compiles.
  A name that is not built in needs it, and a built-in source refuses it.
- A backtest or an evaluation with `bars.source = "NAME"` fetches through the adapter into the Parquet store, then replays the bars received ([Run settings](run-spec.md)); the built-in brokers `kis`, `kiwoom`, `toss`, `alpaca`, `upbit` and `binance` are bar sources the same way, with no folder.
- The adapter returns bars with times as UTC instants and the stamp the vendor actually uses (`open` or `close`); cmdatl drops a bar not finished when the fetch began, and checks the series' shape, not what its numbers mean.
- A run trades a broker folder's account when the operator's file says `[account] broker = "NAME"` and `adapter = "PATH"` (relative to that file), as a [KIS account](runs.md#runs-on-a-kis-account) (demo by default; `env = "real"` written out); a data vendor's folder is never an account.
  A client that does not state a trading calendar, a working-order listing and reference data (`BrokerTraits`) is refused before anything is read.
  As on a KIS account, a run trades KRX shares (`replay.market = "kr"`), and no account run polls price bands.
  The client's reference data and quotes must state their currency (`KRW`): an instrument in another currency, or with none, ends a run's start (`run.reference_unreadable`), and its orders are refused before sending.
  A run that is not on a KIS account does not wait out KIS's one-access-token-a-minute refusal (`EGW00133`) as a KIS account's run does: such a refusal ends the start with nothing sent.
- The built-in names (`mock`, `paper`, `kis`, `kiwoom`, `toss`, `alpaca`, `upbit`, `binance`, `csv`, `wide`, `store`, `stdin`) and the built-in brokers' store partitions (`kis-krx`, `kiwoom-krx`, `alpaca-iex`, `binance-testnet`) cannot be taken, and a built-in broker takes no `adapter`; a login stored earlier under a store partition's name is still listed and removed by `auth status` and `auth logout`.

## Options

What an adapter would otherwise decide itself (an exchange, a currency, a symbol table) is an option, given in the TOML; the adapter declares each one in `broker.toml`.

- `[[options]]` declares one option: `name` (a letter or `_`, then letters, digits or `_`), `type` (`string`, `integer`, `number` or `boolean`), `required` (`true` or `false`, always written), and optionally `choices` (for a string or an integer, the values it may take).
  An adapter declares at most 32 options, and none with the `name` of one of the login's `[[fields]]`: a credential is never an option.
- A backtest gives the values in the run spec's `[bars.options]`, or on the command line as `bars.options.NAME=VALUE`, which wins over the file, in any order.
  A command-line value is typed by the declaration: a declared string stays a string (`bars.options.code=005930` is `"005930"`), an integer takes integer syntax, a boolean `true` or `false`.
- A run on a folder's account gives them in the operator's file, `[account.options]`; they have no command-line form, as the rest of the operator's file has none.
- There are no defaults: a value the adapter needs is written in the TOML, or the run is refused.
- cmdatl checks the values against the declarations before anything is built, without running the adapter: an option not declared (also when none is), a value of another type, a value outside its choices, a required option left out, a table (an empty one too) or an array in place of a value.
  Each is refused at its file and line: `spec.invalid` (exit 2) for the run spec or the command line, `config.invalid` (exit 1) for the operator's file.
  An options table beside a built-in source or broker, or in a run on a broker's account, is refused too, even an empty one.
  Beside a broker folder an empty table gives no options: `{}`, or the refusal of a required option left out.
- The adapter receives the values as a JSON object's text, keys sorted: a string, an integer kept whole (never rounded through a double), a number (an integer when written as one), `true` or `false`; `{}` when none is given.
- Options are settings, not secrets: they may appear in replies (`settings_given`) and in the driver's arguments, as other settings do.
- Options are the run's data, not its build: changing one compiles nothing.
- A run's driver reads the operator's file again and connects only with the options `cmdatl run` checked; a file changed in between is refused before anything is read or sent.
- Bars are raw: cmdatl asks the adapter for unadjusted prices and refuses an answer marked adjusted.
  An option such as `adjusted` is not one cmdatl honours: whatever an adapter declares, it returns raw bars.

A declaration cannot state a string's form (a code's length, a symbol table's syntax): an adapter checks a value it cannot use itself, in `connect`, before any request.
Its message is never shown, so what the user sees of a refusal is the error's category and its code (`broker_code_`, kept when short and plain); a `connect` that throws is reported as a login or options it could not use.

An adapter reads its options as it reads the login:

```cpp
inline Connection connect(const std::string& login, const std::string& options) {
  const auto given = boost::json::parse(options).as_object();
  Connection connection;
  connection.client_ = std::make_shared<Client>();
  connection.client_->token_ = std::string(boost::json::parse(login).as_object().at("api_token").as_string());
  // Required in broker.toml, so always given, and one of its choices.
  connection.client_->exchange_ = std::string(given.at("exchange").as_string());
  return connection;
}
```

```sh
cmdatl strategy backtest daily.toml bars.options.exchange=KO # the Korean listing instead, for this backtest only
```

## The login and its folder

- The login is kept in the credential store, as a built-in broker's is: no credential goes into a TOML file, into the folder, onto the command line or into a reply.
- `auth login --adapter PATH` binds the login to the folder's canonical path, links resolved.
  A backtest or a run hands the login to the adapter only when it names that same folder; another folder, even one holding the same files, is refused (`auth.adapter_mismatch`) before anything is built.
- So a copy of the folder elsewhere, even under the same name, is not handed your login.
  To use the same vendor's code for two accounts, keep two folders under two names (say `vendor-main` and `vendor-test`) and log in for each: one login is kept per name, bound to its own folder.
  A run spec that names this folder itself, by any path, does fetch with your login, through your adapter.
- The rule is about the folder's place, not its contents: an edit inside the folder you logged in for, or a submodule update there, is trusted without a new login.
- Nor is it a sandbox: the adapter is native code that runs with your login and your permissions; read a folder before you log in for it.
- The same holds for any other C++ a run spec names, such as a market-price rule of your own: cmdatl compiles it into the same driver and runs it as you, so run only specs you trust.
- After moving the folder, log in again with its new path.
  A login stored by an earlier cmdatl is bound to no folder, and is refused until you log in again.
- `auth status` lists a folder's login without reading it, so its `adapter` is null; `auth logout --broker NAME` removes it, with or without its folder.

### Its environment variables

- Where no login is stored, a backtest, an evaluation or a run reads the login from the variables its `broker.toml` or [spec](#a-broker-named-by-its-spec) names.
  A field's variable is `variables`, `_` and the field's `variable`; a demo login's has `_DEMO_` between them.
  [Logins from environment variables](logins.md#logins-from-environment-variables) has the order and what an empty variable means.
- Each of the two is a capital, then capitals, digits or `_`, and `variables` needs a field with `variable`.
  Once one field has a `variable`, every field without a `default` needs one, and no variable may be named twice, demo and real together.
- A variable is not bound to a folder as a stored login is: any adapter that names it gets its value.
- An adapter that names a built-in broker's variable, such as `KIS_API_KEY`, gets nothing in cmdatl: those are read for cmdatl's own broker only.

## What cmdatl checks

- cmdatl refuses a folder, or a directory or file in it, that another user could change (by its mode or, on macOS, an access control list that allows anything), and a link in it.
- Every directory on the way to the folder must be yours or root's, and not writable by its group or others unless its sticky bit is set (as `/tmp`'s is); a link on the way must be yours or root's.
  Files and directories made under a umask of 002 (common on Linux) are writable by their group and refused: `chmod -R go-w` on the project fixes them.
  The directories above the project are checked too, so one of them writable by its group or by others is refused whatever the project's own modes are; on macOS a directory with an access control list that allows anything is refused as well.
- It reads the folder once, checks the login against that folder, compiles the files as it read them, and names the folder and a fingerprint of its files when it builds.
- A run's driver reads the operator's file again and refuses it when it names another folder than the one the driver was built from.
- An adapter's error text and exception text are never shown (a vendor may put its token in a URL): a reply gives the error's category, HTTP status and code.
- A folder's adapter gives no order stream: `order_stream = true` in a run spec's `[build]` on its account starts the run, which polls and says `order_stream: "none"` ([The order stream](runs.md#the-order-stream)).

## A broker named by its spec

A file whose name ends in `.toml` is an [atlbroker](https://github.com/algotradelib/atlbroker) spec: the broker's hosts, calls and fields in TOML, with no C++ of your own.
cmdatl runs `atlbroker build --cmdatl --info` on the spec in its own cache and compiles the header atlbroker writes as a folder's `adapter.hpp`.

```toml
# the operator's file
[account]
broker = "kisgen" # any name that is not built in
adapter = "brokers/kis.toml" # atlbroker's examples/kis.toml, relative to this file
env = "real"
```

```sh
cmdatl auth login --broker kisgen --env real --adapter brokers/kis.toml
```

- What a folder's `broker.toml` says comes from atlbroker's `info`: the login's fields (each asked by its name), the options, the environments and the market.
- cmdatl finds atlbroker as it finds atlc: `CMDATL_ATLBROKER`, else the operator's file's `atlbroker` key, else `atlbroker` on `PATH`; `cmdatl env` shows the one found.
- A spec atlbroker refuses is `adapter.invalid`, with atlbroker's diagnostics in `stderr`; nothing is built and no login is read.
- The login is bound to the spec's path, one per environment the spec declares; a spec with a demo only (Binance's testnet) takes demo, and real is refused.
- A fetch reads the real login where the spec has a real environment, else the demo one.
- The account is the login's `account_number`; for a spec whose login has none (Upbit's), the broker's name in your file, or the one given at `auth login --account-name NAME`.
  Without a stored login, a second account is a second broker name: other keys under the same name go on with the first account's journal.
- A run trades a spec's account only on KRX's market (`kr`), and not on a demo whose spec reads market data with a real login (KIS's): trade its real account.
- A run takes over no order resting on the account at its start, an earlier run's included, since the client cancels only the orders it placed: such a start is refused (`refused.orders_resting`).
- A fetch's `[replay] market` must be the spec's market.
  A fetch by count may return one session only, where the broker pages that interval by day.
- A spec's run has no order stream (`order_stream: "none"`).
