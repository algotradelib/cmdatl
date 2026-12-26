# Broker logins

`cmdatl auth login` keeps a broker's key and secret in the system's credential store; `cmdatl run` reads them for a KIS account.

```sh
cmdatl auth login # asks for the broker, demo or real, and the broker's fields
cmdatl auth login --broker kis --env demo # skips those two questions
cmdatl auth login --broker myvendor --adapter adapters/myvendor # a broker folder's login
cmdatl auth status # the stored logins, masked
cmdatl auth logout --broker kis --env demo
```

- On a terminal it asks for what the flags leave out: the broker; demo or real, for a broker with a demo (KIS, Kiwoom, Alpaca, whose paper trading is its demo, and Binance, whose Spot testnet is its demo and its only environment; Toss and Upbit are real only); then the broker's fields, secrets without echo (KIS: app key, app secret, account number, product code and an optional HTS ID; Kiwoom: app key and secret key; Toss: client id and client secret; Alpaca: API key ID and secret key; Upbit: access key, secret key and the account's name; Binance: API key, the base64 line of its Ed25519 private key and the account's name; its full PEM text goes through `--with-secret` or `BINANCE_SECRET_KEY`).
- KIS's HTS ID is read without echo, and Enter leaves it out: only a run with the [order stream](runs.md#the-order-stream) uses it, and on demo it is the demo login's.
  `auth status` shows it masked under `hts_id` (`null` without one).
  Add it to a stored login with `auth login --force`, which removes the saved token first: the next run takes a new one, and KIS issues one a minute.
- `--with-secret` reads the broker's JSON credential document from standard input instead, as algotradelib's `from_json` reads a file; without a terminal nothing is asked, and a missing flag is exit 2.
- One login per broker and environment, in the macOS keychain; on other systems this version has no store, and `auth login` refuses (a cmdatl built with `CMDATL_AUTH_ENV` reads logins from [environment variables](#logins-from-environment-variables) instead).
  A login replaces a stored one only when you answer yes, or with `--force`.
- The document is checked with algotradelib's loaders, not with the broker: `auth status` shows `checked: false` until a run first uses the key.
- A broker or vendor cmdatl was not built for is a [broker folder](brokers.md): `--adapter PATH` names it, its `broker.toml` says what is asked, and the login is stored unchecked, bound to that folder's path, for the adapter to read at a backtest or a run that names the same folder.
  `--adapter` also takes an [atlbroker spec](brokers.md#a-broker-named-by-its-spec), a `.toml` file: the spec's fields are asked, and the login is bound to the spec's path.
  On a terminal without `--broker`, only the built-in brokers are offered.
- A built-in broker as a backtest's bar source (`bars.source = "kis"`) reads that broker's real login (Alpaca's paper login, `alpaca/demo`, whose keys read the same bars and cannot spend real money; Binance's testnet login, `binance/demo`), a trading login, on the same descriptor-3 path a broker folder's fetch uses, into a driver that also compiles the C++ a run spec names (its `header` and market-price rule): run only specs you trust.
- No command prints a secret.
  Without a terminal, or without a graphical session, cmdatl never waits on the keychain's own dialog: it answers `auth.store_locked`.
- A run saves each key's access token in `$XDG_CACHE_HOME/cmdatl/tokens/`, else `~/.cache/cmdatl/tokens/` (on Windows `%LOCALAPPDATA%\cmdatl\tokens`): one file per broker, environment and key, and every run on that key uses it until the token expires.
- An Alpaca, Kiwoom or Toss login also stores the number of the account its keys trade, which `auth login` asks the broker for (one read); a login the broker refuses, or one for the other environment, is not stored (`auth.account_unread`).
  A Kiwoom login stored before this, which has no number, is refused when its account is used, with the `auth login` to run again.
- A broker that names no account number (Upbit, Binance) takes the account's name instead: `--account-name NAME`, asked on a terminal when not given, 1 to 64 lowercase letters, digits, `_` or `-` (so no two names share a folder on a case-insensitive disk).
  The name is the account's number everywhere cmdatl uses one: its folder (`upbit-real-main`, `binance-demo-main`), its journal, the operator file's `account.number` and `auth status` (shown whole).
  Without a terminal, or with `--with-secret`, the flag is needed (exit 2); a login stored without a name is refused when its account is used, with the `auth login` to run again.
- Toss keys that list several accounts are refused, and nothing is stored.
  Toss's account read takes an access token of its own, which revokes the saved one: the next command or run takes a new token after one refusal.
- Alpaca has no access token: both keys go on every request as headers, and nothing of it is saved in the token folder.
- A token is a bearer credential: whoever can read its file can use the account until the token expires, a day at most on KIS.
  On macOS and Linux the folder and its files are yours alone (modes 700 and 600), and a run refuses them when anyone else has any permission on them.
  On Windows the folder's own permissions decide, so `XDG_CACHE_HOME` must name a folder only you can open.
- `auth logout` removes the login's saved token when it can, then the login; `auth login` replacing a login removes the old login's token first in the same way.
  When the token cannot be removed (the login cannot be read, or the folder refuses), the login is removed or replaced all the same, and the reply's `token_warning` says the token may remain usable until it expires, and where the folder is.
- `auth logout` does not stop a run already going: that run keeps its token, and may save a new one when it renews it.

## Logins from environment variables

A cmdatl built with `-DCMDATL_AUTH_ENV=ON` reads every login from environment variables instead of the keychain, for a shell that cannot open the keychain (one started over SSH).
It is off by default, and the Homebrew build never has it.

| Broker | Variables |
| --- | --- |
| KIS | `KIS_APP_KEY`, `KIS_APP_SECRET`, `KIS_CANO` (account number), `KIS_ACNT_PRDT_CD` (product code; `01` when unset), `KIS_HTS_ID` (optional) |
| Kiwoom | `KIWOOM_APP_KEY`, `KIWOOM_SECRET_KEY` |
| Toss | `TOSS_CLIENT_ID`, `TOSS_CLIENT_SECRET` |
| Alpaca | `ALPACA_KEY`, `ALPACA_SECRET` |
| Upbit | `UPBIT_ACCESS_KEY`, `UPBIT_SECRET_KEY`, `UPBIT_ACCOUNT_NAME` (the account's name) |
| Binance | `BINANCE_API_KEY`, `BINANCE_SECRET_KEY` (the Ed25519 private key's PEM text, or its base64 line), `BINANCE_ACCOUNT_NAME` (the account's name) |

- The variables are the fields `auth login` asks for, and Upbit's and Binance's account names; an empty one counts as unset.
  Binance's hold testnet values: Binance is the Spot testnet only, so they make a `binance/demo` login and no real one.
- They hold keys only: demo or real is the operator file's `env`, as for a keychain login, and no `*_DEMO` variable is read.
  Keys for the other environment are refused by the broker; real orders still need `env = "real"` and the armed file.
- KIS's account number comes from `KIS_CANO`.
  An Alpaca, Kiwoom or Toss account's number is asked of the broker each time a command or `cmdatl run` reads the login (one account read, on the saved token, then a pause of 1.5 s), as `auth login` asks it; `account.number` in the operator file, when written, must match it.
- A KIS demo account is refused: it also reads market data with the real login, and one set of variables holds one set of keys.
- A broker folder has no variables: its login is refused.
- `auth login` and `auth logout` are refused (`auth.no_store`), and nothing is stored; `auth status` shows the logins the variables make (`store: "environment"`, every value shown only as `****`, but for Upbit's and Binance's account names) and which variables were set.
- A run's `start` event and the account's folder name the account in full, as for a keychain login: `account` is `<broker>-<env>-<number>` (KIS: `KIS_CANO`'s digits, `-`, the product code).
- cmdatl copies the variables when it starts and removes them from its environment, values overwritten, before it starts anything: atlc, CMake, the compiler and a run's driver never see them.
  The shell that started cmdatl still holds them: set them for one command or in a wrapper script, never in a shell profile.
