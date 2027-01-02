# Broker logins

`cmdatl auth login` keeps a broker's key and secret in the system's credential store; `cmdatl run` reads them for a KIS account.

```sh
cmdatl auth login # asks for the broker, demo or real, and the broker's fields
cmdatl auth login --broker kis --env demo # skips those two questions
cmdatl auth login --broker myvendor --adapter adapters/myvendor # a broker folder's login
cmdatl auth status # the logins, masked
cmdatl auth logout --broker kis --env demo
```

- On a terminal it asks for what the flags leave out: the broker; demo or real, for a broker with a demo (KIS, Kiwoom, Alpaca, whose paper trading is its demo, and Binance, whose Spot testnet is its demo; Toss and Upbit are real only); then the broker's fields, secrets without echo (KIS: app key, app secret, account number, product code and an optional HTS ID; Kiwoom: app key and secret key; Toss: client id and client secret; Alpaca: API key ID and secret key; Upbit: access key and secret key; Binance: API key and the base64 line of its Ed25519 private key; its full PEM text goes through `--with-secret` or its [variable](#logins-from-environment-variables)).
- KIS's HTS ID is read without echo, and Enter leaves it out: only a run with the [order stream](runs.md#the-order-stream) uses it, and on demo it is the demo login's.
  `auth status` shows it masked under `hts_id` (`null` without one).
  Add it to a stored login with `auth login --force`, which removes the saved token first: the next run takes a new one, and KIS issues one a minute.
- `--with-secret` reads the broker's JSON credential document from standard input instead, as algotradelib's `from_json` reads a file; without a terminal nothing is asked, and a missing flag is exit 2.
- One login per broker and environment, in the macOS keychain, the default keyring on Linux, or Windows' Credential Manager.
  Without a stored login, cmdatl reads the broker's [environment variables](#logins-from-environment-variables).
  A login replaces a stored one only when you answer yes, or with `--force`.
- The document is checked with algotradelib's loaders, not with the broker: `auth status` shows `checked: false` until a run first uses the key.
- A broker or vendor cmdatl was not built for is a [broker folder](brokers.md): `--adapter PATH` names it, its `broker.toml` says what is asked, and the login is stored unchecked, bound to that folder's path, for the adapter to read at a backtest or a run that names the same folder.
  `--adapter` also takes an [atlbroker spec](brokers.md#a-broker-named-by-its-spec), a `.toml` file: the spec's fields are asked, and the login is bound to the spec's path.
  On a terminal without `--broker`, only the built-in brokers are offered.
- A built-in broker as a backtest's bar source (`bars.source = "kis"`) reads that broker's real login (Alpaca's paper login, `alpaca/demo`, whose keys read the same bars and cannot spend real money; Binance's testnet login, `binance/demo`), a trading login, on the same descriptor-3 path a broker folder's fetch uses, into a driver that also compiles the C++ a run spec names (its `header` and market-price rule): run only specs you trust.
- No command prints a secret.
  Without a terminal, or without a graphical session, cmdatl never waits on the store's own dialog: it answers `auth.store_locked`.
- On Linux the keyring is the Secret Service (GNOME Keyring, KWallet), reached through `libsecret-1.so.0`.
  Without that library, a session bus or the service there is no store, and `auth login` refuses.
  Where no dialog can be shown, any locked keyring answers `auth.store_locked` for a login that is not found, and before a change.
  A login kept in two keyrings is refused: remove one with the keyring's own program.
- On Windows a login holds at most 2,560 bytes, and a session without credentials (some SSH logins) has no store.
- A run saves each key's access token in `$XDG_CACHE_HOME/algotradelib/tokens/`, else `~/.cache/algotradelib/tokens/` (on Windows `%LOCALAPPDATA%\algotradelib\tokens`): one file per broker, environment and key, and every run on that key uses it until the token expires, in pyatl and ratl too.
- An Alpaca, Kiwoom or Toss login also stores the number of the account its keys trade, which `auth login` asks the broker for (one read); a login the broker refuses, or one for the other environment, is not stored (`auth.account_unread`).
  A Kiwoom login stored before this, which has no number, is refused when its account is used, with the `auth login` to run again.
- A broker that names no account number (Upbit, Binance) has the account named by its word, `upbit` or `binance`.
  The name is the account's number everywhere cmdatl uses one: its folder (`upbit-real-upbit`, `binance-demo-binance`), its journal, the operator file's `account.number` and `auth status` (shown whole).
  A second account takes a name of its own with `--account-name NAME`, 1 to 64 lowercase letters, digits, `_` or `-` (so no two names share a folder on a case-insensitive disk).
  Two accounts without names share a folder: the second goes on with the first one's journal, orders and limits' counts.
  An atlbroker spec's login that names no account takes the name given to `--broker` the same way.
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

A login that is not stored is read from its environment variables, as on a server without a keyring.

| Broker | Real | Demo |
| --- | --- | --- |
| KIS | `KIS_API_KEY`, `KIS_SECRET_KEY`, `KIS_ACCOUNT_NUMBER`, `KIS_ACCOUNT_PRODUCT_CODE` (`01` when unset), `KIS_HTS_ID` (optional) | `KIS_DEMO_API_KEY`, `KIS_DEMO_SECRET_KEY`, `KIS_DEMO_ACCOUNT_NUMBER`, `KIS_DEMO_ACCOUNT_PRODUCT_CODE`, `KIS_DEMO_HTS_ID` |
| Kiwoom | `KIWOOM_API_KEY`, `KIWOOM_SECRET_KEY` | `KIWOOM_DEMO_API_KEY`, `KIWOOM_DEMO_SECRET_KEY` |
| Toss | `TOSS_API_KEY` (the client id), `TOSS_SECRET_KEY` | none |
| Alpaca | `ALPACA_API_KEY`, `ALPACA_SECRET_KEY` | `ALPACA_DEMO_API_KEY`, `ALPACA_DEMO_SECRET_KEY` (paper) |
| Upbit | `UPBIT_API_KEY` (the access key), `UPBIT_SECRET_KEY` | none |
| Binance | `BINANCE_API_KEY`, `BINANCE_SECRET_KEY` (the Ed25519 private key's PEM text, or its base64 line) | `BINANCE_DEMO_API_KEY`, `BINANCE_DEMO_SECRET_KEY` (testnet) |

The library lists every name on [its header's page](https://algotradelib.github.io/algotradelib/login__variables_8hpp.html).

- The stored login is used first, and the variables only where it is absent or the system has no store.
  A store that is locked or fails stops the command, also when the variables are set.
- An empty variable counts as unset, and a login needs every variable of its row but the optional ones.
- Demo or real is the operator file's `env`, as for a stored login, and each reads its own variables.
  Real orders still need `env = "real"` and the armed file.
- A KIS demo account also reads market data with the real login: set `KIS_API_KEY` and `KIS_SECRET_KEY` beside the demo variables.
  That login, and a backtest's bars, need no `KIS_ACCOUNT_NUMBER`; a real account does.
- An Alpaca, Kiwoom or Toss account's number is asked of the broker each time a command or `cmdatl run` reads the login from variables (one account read, on the saved token, then a pause of 1.5 s), as `auth login` asks it; `account.number` in the operator file, when written, must match it.
- An Upbit or Binance account from variables is named by the broker's word (`upbit`, `binance`), as a login stored without `--account-name` is.
- A broker folder or an atlbroker spec has the variables [it names](brokers.md#its-environment-variables), if any; `auth status` does not show them.
- `auth login` and `auth logout` change the store only: after a logout, the variables' login is used where they are set.
- `auth status` shows a login from variables with `store: "environment"` and every value as `****`, and in `environment_variables` which variables were set, those of an incomplete login too.
- A run's `start` event and the account's folder name the account in full, as for a stored login: `account` is `<broker>-<env>-<number>` (KIS: the account number's digits, `-`, the product code).
- cmdatl removes the variables of every built-in broker from its environment when it starts, values overwritten, before it starts anything: atlc, CMake, the compiler and a run's driver never see them.
  An adapter's variables, demo and real, are removed once a backtest, an evaluation or a run has read its folder or spec: atlc's version and check, and atlbroker, start before that and see them; the build, the compiler and the driver do not.
  Any other command leaves them as they are.
  The shell that started cmdatl still holds them: set them for one command or in a wrapper script, never in a shell profile.
