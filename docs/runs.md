# Runs

A run trades a strategy through algotradelib's live runner, the code that would trade a broker's account, on a mock market built from the run spec's data, or on a [KIS](#runs-on-a-kis-account), [Kiwoom](#a-kiwoom-account), [Upbit](#an-upbit-account) or [Binance](#a-binance-account) account the operator's file names.
The account and order commands also work on an [Alpaca account](#an-alpaca-account), where a run and a buy need a [run budget](#a-run-budget).

```sh
cmdatl run dip.toml # builds the program once, then runs it in the foreground: events as JSON lines, the reply last
cmdatl run dip.toml params.lookback=30 > run.jsonl # the same, into a file
```

- A run's market is the library's mock broker, inside the run's own process: each run is a fresh market with its own journal, and nothing is shared with the [mock account](mock-account.md) or with another run.
  The agent commands do not see a run's orders, and a run's holdings at its end are a result, not an account anything can trade.
- The run's settings describe the market, read exactly as `cmdatl strategy backtest` reads them: the bars, `[replay] cash`, the costs, the instruments.
  The operator's file describes what may be placed: `limits.symbols`, the position caps (a run with several symbols gets the smallest of their caps), `order_value`, `daily_orders` (per run, per 24 hours of market time), `order_type`, `collar` and `phases`; no setting loosens them.
- A run on the mock market needs `[replay] market = "kr"`, daily bars from a file (not a store), `[orders] type = "limit"` with an `offset` within `limits.collar`, symbols in `limits.symbols`, and the armed file: each missing one is refused before anything is built.
  It also needs a program without `on_fill`, a warm-up of at most 10,000 bars, and daily bars: those are refused by the run itself, after the program is built and before anything is placed.
  Every refusal says what to do in `error.next`.
- A run on any market refuses a program with `on_open` or `on_close`: `run` learns it from `atlc check --info` and answers `program.live_unsupported` before anything is built.
- Every placement is checked once more as the last step before the market: the armed file, a limit inside the collar of the last price, and a permitted phase, closing orders included.
  Daily bars from date-only rows end at 09:00 KST, in `open`; bars stamped at the 15:30 close fall in `post_close`, so a run of those trades only when the operator permits `post_close`.
- The run starts at the first bar and steps through the data 15 market minutes at a time, as fast as the machine allows; at the end it withdraws whatever rests and confirms it before it reports.
  A run's fills are those of `cmdatl strategy backtest` on the same spec when the program trades whole quantities (a run on the mock account does), decides from bars alone, the bars end on that step (date-only rows do), it makes no `buy` or `sell` while another order on the symbol is open (a run drops it), and none of the operator's limits, the cash or the order budget refuses an order the backtest makes, since the backtest applies none of them.
- The output is JSON lines whatever the output format: events (each with `event`: `start`, `placed`, `filled`, `canceled`, `expired`, `refused`, `stop`, `clock`, `end`; a run on a broker's account writes `ended` and `heartbeat` in place of `canceled`, `expired` and `clock`, [`order_stream`](#the-order-stream) when it asks for its broker's order stream, [`trade_stream`](#trade-flow) when it asks for its trades, and [`depth_stream`, `book_missing` and `depth_record`](#depth) when it asks for its books), then the reply as the last line, and the command exits with the run's exit.
  A `start` field that names a stream is `null` when the run did not ask for it.
  The reply's `refused` counts orders refused by the operator's limits or the market (`boundary`), by the library's guard (`guard`) and targets atlc could not price (`pricing`); a run with any that otherwise ended clean is `outcome: refused_orders`.
  A run keeps the sellable check on (it refuses `[replay] shorts`): a sale larger than what may be sold, as a target below zero asks for, is refused whole when it reaches the library's guard, and counted under `guard`, with no `refused` event.
  That check flattens nothing by itself: a target between -1 and 0 truncates to 0 and only asks for a flat position, with a sell that can expire unfilled; a negative target can stop at pricing or at the planning of its order, before the guard; a sell resting from an earlier target can still fill; a broker folder's lot can round the sale down to the holding; and a pair program's other leg is placed, refused or left unfilled on its own, so a run can hold one leg alone, or both long after the spread turns.
  A run whose outcome is unknown (a journal write failed, an order it could not confirm) exits 4; its market ended with its process and no account was affected.
- Ctrl-C, SIGTERM and SIGHUP (a closed terminal), on Windows only Ctrl-C and Ctrl-Break, withdraw the run: no new placements, its resting orders cancelled and confirmed, then the reply; so does a closed output, and a stopped run whose output nobody reads gives up writing after a second (on Windows it waits for its reader).
  A run stopped this way exits 0 with `stopped: signal`; 130 is for a command stopped before anything could be sent.
  Placements refused once a stop is noted are counted under `signal` in the reply's `refused` and leave the run clean.
  Removing the armed file stops every run's placements at its next step.
  For a run that outlives its terminal, start it with `nohup` and redirect its output: a SIGHUP ignored when cmdatl starts stays ignored.
  `--fields` and `--value` do not apply to `run`, which prints every event and its whole reply.
- A run needs CMake and a C++17 compiler: `run` builds a program once per shape under `$XDG_CACHE_HOME/cmdatl/drivers` (else `~/.cache/cmdatl/drivers`); a later run of an unchanged program builds nothing, and a change to the program, atlc or algotradelib builds again.
  `cmdatl cache clean` clears the builds no other cmdatl is building, and the next run builds again; `drivers/` is reserved for cmdatl's builds ([The build](run-spec.md#the-build) says what a clean matches).
  After a build was killed with SIGKILL, let its children (atlc, CMake and the compiler) end before cleaning.

### Runs on a KIS account

`cmdatl run` trades a KIS account when the operator's file names one; every account and order command but `clock` and `clock advance` works on it too, and of those only `order place` and `order cancel` send (see [Commands on a KIS account](#commands-on-a-kis-account)).
A demo account (모의투자) is the default, and the code is the same for a real one: only `env` differs.
What cmdatl cannot stop a process of the operator's own user from changing is under [Commands on a KIS account](#commands-on-a-kis-account).

```toml
[account]
broker = "kis"
env = "demo" # the default; "real" only when written out
# number = "12345678-01" # optional: the login names the account; written, it must match the login
```

```sh
cmdatl auth login --broker kis --env demo # the account's login
cmdatl auth login --broker kis --env real # on a demo account, read for market data only
cmdatl run probe.toml > run.jsonl # in the foreground: tmux, nohup or a launchd job keep it running
```

- The run is real time: it reads the account on the wall clock during the market's hours, as a person's program would, and lasts until it is stopped.
- A KIS demo host refuses reference data and the holiday calendar, so a demo run reads market data with the real login, through a session with no account, which cannot place an order.
  Without a real login a demo run refuses to start.
- The account is the login's (one login per broker and environment); a `number` in `[account]` pins it, and a login for another account is then refused before anything connects.
- The logins are read by `cmdatl`, the stored ones first, else those of the [environment variables](logins.md#logins-from-environment-variables) it took at start (an adapter's, once its folder or spec is read), and handed to the run on a pipe, never on its command line or in its environment.
- The run spec names the symbols in `[instruments]`, and of `[bars]` takes only `interval`: the bars come from the broker, one more than the program's warm-up each read.
  `interval` is `1d` (the default) or `1m` on KIS and Kiwoom; `1m`, `5m`, `15m`, `30m`, `1h` or `1d` on Alpaca; another is refused before any login is read (`spec.invalid`, `key: bars.interval`), and so is any but `1m` to `4h` and `1d` on every broker: a run reads bars too seldom for seconds, and a bar of a week or longer cannot be told finished while it is read; for a broker folder, the run's driver checks what its adapter serves, after the build and before its login is used.
  Daily bars are read once a minute, intraday bars about every ten seconds: a symbol's newest intraday bar is used only once it ended before the read began, so with short reads a minute's bar reaches the program up to about 25 seconds after the minute ends (a slower read adds its own length); the `start` event's `interval` names it.
- On intraday bars a decision belongs to its session: a bar the run reads only sends when it began in the phase the market is in now, on the same day, and that phase is in `limits.phases`; a decision refused for the phase, or still waiting when the phase changes (for fresh holdings, the broker's rate limit), is dropped, reducing ones included, not placed in the next session.
  With the default `limits.phases = ["open"]` that is the regular session only. `limits.phases` decides what cmdatl lets through; adding `"pre_open"` or `"post_close"` lets decisions on bars outside the regular session reach the broker, but the brokers still refuse them there: KIS takes cmdatl's regular-session limit orders only in the regular session, and Alpaca's adapter refuses an order while Alpaca's clock does not say the regular session (`market_closed`).
- On intraday bars a decision is withheld while the holdings or the order list it is sized against are older than `limits.portfolio_age` at the moment it is made, and made again with the next fresh reads; a run whose bar reads always take longer than that places nothing, and its stderr summary counts the plans withheld. If the market's session ends while a decision is being sent (a slow withdrawal, a read across the close), what is left of it is not sent; the boundary checks again after its own quote and calendar reads, and refuses a placement whose reads ended in another session (the `refused` event's reason `session`, or `phase` when the new phase is not in `limits.phases`), whatever `limits.phases` allows. Daily runs keep the earlier rule: the age is measured when the iteration's reads begin.
- KIS minute bars come from today only (KIS serves earlier days a day at a time): the first read holds today's bars since 09:00, and the program decides nothing until it has seen its warm-up, so a run started at 09:05 with a 20-bar warm-up can place at about 09:20, one started later on its first read.
  Each read asks for the warm-up plus one bar, 30 bars a request at one request a second, so a read costs a request per symbol per 30 bars, and one more when today's rows run short of the warm-up; on a real account the account reads share that pace.
  Keep the reads within `limits.portfolio_age`, or nothing is placed: a warm-up within 29 bars takes one request per symbol (two when today's rows run short of it), and a larger one or more symbols can still fit when the age allows the extra requests.
  When a read is late by more than a bar (a token wait, a rate refusal), the bars it missed that the read returned are shown to the program as history and only the newest may send; after a gap longer than the read, the bars before what it returned are not shown.
- KIS's same-day minute bars include flat, zero-volume bars for minutes without a trade, 15:20-15:29 among them: the closing auction, in which an order the run places is matched at 15:30 or not at all.
  The 15:29 bar ends at the 15:30 close, so nothing decided on it is sent; stop a minute run by 15:20 unless orders in the closing auction are wanted.
  Two things a run cannot make atomic: a replacement's cancellation can reach KIS just before 15:30, removing an order that could have matched in the auction, and the replacement be refused after the close; and the phase is read just before an order is forwarded, not when the broker receives it.
- The run reads KRX's prices, not KRX and NXT combined: a daily bar closes at KRX's 15:30 close, as KRX-close histories (Yahoo's, for one) do, and NXT's trades before 09:00 and after 15:30 are in neither its bars nor its quotes.
  Orders go where they always did; the `start` event's `market_data` names the tape (`KRX`).
- On daily bars: KIS has once restated the previous day's bar between midnight and 06:00 KST, and a run takes each day's bar at its first read after midnight and keeps it: start a run after 06:00 KST, and expect a run kept overnight to decide on the bar as first read.
- It reads the trading calendar before it starts and refuses when it cannot (nothing is sent).
  The calendar KIS gave that day in Seoul is kept in `$XDG_CACHE_HOME/algotradelib/calendars` (else `~/.cache/algotradelib/calendars`), so a later run or read that day makes no holiday inquiry of its own; two that start together can each make one.
- A read before the start that KIS refuses for its request rate is read again twice at most, a few seconds apart.
  A broker that asks for more than 61 seconds before the next read is not waited for: the run fails at once, and `next` names the wait.
  When KIS refuses the run's access token because it issues one a minute, the run waits 61 seconds once for each login and reads again.
  Each wait is written to stderr when it begins, and Ctrl-C during it stops the run with nothing sent (exit 130, `interrupted`).
  When the reads still fail, the error's `next` names the wait.
- Every run on a key shares its access token through a file (see [Broker logins](logins.md)), so a second start within a minute takes no token: it uses the one the first took.
  When that file's folder cannot be used, the run refuses before anything is sent, and the error gives the reason; its `next` names `chmod` when the folder or a file in it is not private.
- The run holds the account for its life and keeps the account's journal across runs, so the next run sees what an earlier one could not confirm and today's `daily_orders` count the earlier runs' orders.
- A run started after one that died (a kill, a crash, a sleeping Mac) settles what the journal left owed on its own symbols before it places anything there.
  The `start` event's `owed_at_start` lists those orders (`symbol`, `side`, `quantity`, `journal_id`, `order_id`, empty while the broker has not named it, and `state`).
  One still working is withdrawn at the stop; one filled or cancelled is confirmed from the holdings and the order history.
  One the broker never shows, or one the journal holds for the operator (`state: operator`), stays owed: the run places nothing on that symbol and ends with exit 4.
- An order owed on a symbol the run does not trade refuses the start (`unknown.owed_at_start`); a run on that symbol settles it.
- It starts only with no order resting on the account but the journal's own: one the journal shows sent, by an earlier run or an order command, and KIS accepted today, with the same number, symbol, side, quantity and price; the run takes it as its own, and its stop withdraws it.
  Any other refuses the start before anything is sent (`refused.orders_resting`): an order the run did not place would count against its cap and target, and its stop leaves it; nobody else trades the account while it runs.
- With today's `daily_orders` spent, a run that inherits owed orders still starts, to settle them, and places nothing (`orders_left_today` is 0).
- The account's holdings of the run's symbols are the run's position from its first decision.
- The run may sell every sellable share of its symbols, held before the start or bought after it, whoever bought it; the start line's `holdings_at_start` shows what it found, not a limit.
- A run places orders only for its own symbols, and leaves other symbols' holdings alone.
- The run's cap is the smallest `position` cap among its symbols, and it counts every share held: the guard refuses a buy over it and a sell that leaves more than it, and never splits an order.
  So a holding above the cap leaves only by one order that brings it within the cap and fits `order_value`; when none fits, the operator changes the limits or sells in KIS's app.
- Shares a run leaves at its end stay on the account, and the next run on that symbol starts with them.
- A program's state is computed again at every start, not restored: the history bars read at the start go through its handlers, and on each of them `held` is the account's holding now.
  So a `state` set from `held` is rebuilt from today's holding.
  This program, restarted holding shares, takes the first history bar's close as `entry`, and sells them at once if today's close is 5 % below it:

  ```atls
  state {
    real entry = 0;
  }
  on_bar {
    if (held > 0 and entry == 0) {
      entry = close;
    }
    if (held > 0 and close < entry * 0.95) {
      target(0);
    }
  }
  ```
- Every 60 seconds it writes a `heartbeat` with the holdings of its symbols, the cash and the working orders as the run last read them, each with its `read_at` (a failed read leaves the old time showing), and the phase computed now from the calendar.
- An order's end is written when the run accounts for it in the account's journal, from the holdings or the order's own history row: `filled` when any of it filled (`quantity` the whole quantity filled), then `ended` for what did not (`quantity` the rest, `price` the limit).
  Each names `journal_id` (as `owed_at_start` does), `order_id`, `symbol` and `side`; `at` is when the run accounted for it, not when the broker filled it; partial fills while an order rests show only in the heartbeat's `orders`.
  `evidence` says where the quantity came from: `holdings` when the holding moved by exactly that much (an inference, even when a history row capped what filled first), `broker_row` when the order's own history row booked it or showed nothing filled; the rest of a partly filled order is always the history row's.
  `ended` names no reason: the journal does not keep whether the run, the broker's app, the day's end or a refusal after acceptance ended it; `cancel_acknowledged` is true when the broker acknowledged this run's cancellation of that order, which Alpaca does for an order already cancelled.
  `acknowledged` is false for an order the broker never acknowledged with a number, found by a recovery sweep from its shape, which cmdatl does not take as the run's.
  With a run budget, `filled` also has `amount` (what it traded for), `fee` (commission and taxes together, `fee_estimated` when the budget's fees estimated part) and their `currency`; there is no price otherwise: `cmdatl account` or the broker's app has it.
  On Binance `filled` has them without a budget too, when the run read the order's own history row and it states them; `fee_currency` names the fee's currency when it is not the amount's.
  The events are best effort: a run killed between the journal line and its event loses the event, and the journal and the reply's `owed_at_end` remain the record; a failed journal write, a damaged journal read or an event that cannot be written stops them for the rest of the run, which goes on as before.
- The signals above or a closed output withdraw, but only the orders the run can show it placed: the journal shows each sent and the broker acknowledged it today, with the same number, symbol, side, quantity and price, and the account's record of acknowledged orders (`accepted.jsonl` beside the journal, written at each acknowledgement by runs and `order place`) holds exactly one line for it today under the whole reference the broker gave it (on KIS, the branch with the number); an order no list shows yet needs that record line alone.
  The record is checked again just before each cancel is sent, so a cancel delayed past the market day's end is refused.
  An order placed elsewhere while the run was up (the broker's app, another program) stays resting: the reply's and the `end` event's `left_resting` name it (`order_id`, `symbol`, `side`, `quantity`, `price`, `currency`; `null` when the last order list was not read or could not be told apart), `not_owned` in `refused` counts the cancellations held back, and the exit stays 0 when that is all.
  One the run cannot tell (any, with a damaged journal; one only a recovery sweep named; any on a symbol whose order the journal owes without a number; one of the same shape as a placement sent today whose reply named no number; one listed under another reference than the record's) is not withdrawn either, and the run ends with exit 4; with a damaged journal its own listed orders are withheld too.
  A placement sent today whose reply named no number (or whose acknowledgement has no record line, as one sent before this version), or one the broker took while the market day turned, and that no refusal or operator's `order release` settled, may rest where no list shows it: a run that day ends exit 4 (`unknown.owed_at_end`, the message naming its journal id), even once the journal settles it from a lookalike, until the operator checks the broker's app and settles it with `cmdatl order release` (an approval naming that id); a release settles it but never makes an order the run's; a damaged `accepted.jsonl` refuses a run's start (`unknown.journal_damaged`).
  Residual risk, accepted by the operator: KIS and Kiwoom reuse order numbers on a later trading day and their cancels carry no date, so a cancel that passed cmdatl's check and is then held inside the broker call until the next trading day could reach another order with that number; Toss and Alpaca never reuse an order id.
  The end waits up to a minute for the broker to confirm, longer when a request is in flight.
  A signal is taken when the broker request in flight answers: the `stop` event follows it, and the withdraw starts once the iteration's remaining reads are done.
  Removing the armed file stops placing and leaves what rests; with only others' orders resting the run ends clean.
- On macOS a sleeping Mac stops the run with its orders resting: start it with `caffeinate -i cmdatl run probe.toml > run.jsonl`, or from a launchd job.
- The reply's `holdings_at_end` is the account's holdings of the run's symbols, read once more at the end; a read KIS refuses for its request rate is read again twice at most, a few seconds apart.
  When it still fails, each symbol is `null` and `holdings_at_end_error` names why: KIS's code (`EGW00201`, the per-second limit), else the error's kind (`transport`); it is `null` when the holdings were read.
- An unconfirmed ending (exit 4: an order not confirmed, the journal or the lock damaged, the broker unreadable at the end) needs the account read in KIS's app before it is traded again; `owed_at_end` lists the orders the journal still waits on.

### Commands on a KIS account

On the KIS account the operator's file names, `status`, `account`, `quote`, `order list`, `order plan`, `order place`, `order cancel`, `order reconcile` and `order release` work with the same logins a run reads, on the same code path for demo and real (only `env` differs); only `order place` and `order cancel` send.

- On `env = "real"` they are real orders with real money: the operator's file bounds them, and for a placement the armed file.
  cmdatl applies the operator's file to every command, but the agent runs as the operator's own user: cmdatl cannot stop a process of that user from changing the operator's file, the armed file, the release approval or the account's state directory.
- `clock` and `clock advance` answer `unsupported.broker` (exit 1, nothing read or sent) before any login is read: a KIS account's time is the market's own.
- `cash` and `data_end` are `null`: the broker reports holdings and buying power, not a cash figure, and its data has no end.
- `now` is the instant the reply is as of, taken after the calendar is read and before the account's figures, which are later by the seconds the reads take; the phase, `orders_left_today` and every quote row's acceptance are at that instant.
- The phase is the library's KRX window, 09:00 to 15:30 KST, on the calendar's trading days; the calendar gives days, not hours or halts, so a special session shows as an ordinary one, and `orders_accepted_now` stays the preliminary gates.
- A symbol the broker does not have shows as `no_price` in its row, not `quote.no_data`.
- `order plan` makes the checks it makes on the mock account and gives a plan id; the plan is issued, and lapses after `limits.plan_ttl` seconds, on the computer's clock, and `events` is `null`: no simulated second passes.
- `order place` sends the plan to KIS through the final checks a run's orders pass: the armed file, the lock, a limit order inside `limits.collar` of the last price, and a permitted phase; `order cancel` withdraws an order this account owns (below), with no armed file and in any phase.
- The phase, the calendar and the clock are observations made before the request leaves: a token request, KIS's pace and the network come after, so an order can reach KIS after the phase it was checked in, and a plan's life bounds when cmdatl admits it, not when KIS receives it.
- Exit 3 from `order place` or `order cancel` says that call sent no order and no cancellation, not that nothing is owed; exit 4 is answered by `cmdatl order reconcile SYMBOL`, never by planning or placing again.
  KIS's refusal of an order that reached it is exit 4 `unknown.broker_refused`, as on the mock account.
- Reference data, quotes, price bands and the calendar come from the market-data session (on a demo account, the real login's); holdings, buying power, the order list, the order history, placements and cancellations from the account's.
- `order reconcile` is the library's recovery: it records what the order list, the dated order history and holdings prove, and sends nothing.
  KIS's list holds open orders only, so an order missing from it is never read as filled or canceled; on a demo account an order just placed can be missing from it for a while.
- `order release` settles, on the armed file and the operator's approval, the rows of a symbol that the broker never named or that are held for the operator; it refuses a named row whatever its age (`refused.named`).
  No command clears a named row that neither holdings nor history ever accounts for: after ten minutes it is `unknown.unconfirmed` and holds its symbol, for the operator to read in KIS's app.
- The first command that may write the journal starts it, under the account's lock; a read never does.
- A working order is this account's only when the journal shows it sent and KIS acknowledged it today, with the same number, symbol, side, quantity and price, as for a run; any other order on the symbol answers `refused.unjournaled_order` (exit 3), and withdrawing it is the operator's, in KIS's app.
  So an order whose acknowledgement was lost can be read and reconciled, never withdrawn by cmdatl.
- An owed row says what to do next: one KIS lists can be withdrawn by `cmdatl order cancel SYMBOL` only when this account placed it and KIS acknowledged it, else `refused.unjournaled_order` leaves it to the operator, in KIS's app; one it does not list may have filled, been canceled or not be listed yet, and `cmdatl order reconcile SYMBOL` records it once holdings or history show it.
- A holdings, buying-power or order-list read the broker does not answer fails a read with `account.unreadable` (exit 1, `retry: true`), naming the broker's code and never its text; once an order command has its result, a failed read of the owed rows after it leaves `owed` `null` and the result as it is.
- They take the account's lock as a run does: while a run holds it (its owner record names the run) they answer `busy.locked` at once; otherwise they wait up to 10 seconds.
- A command holds the lock while it talks to KIS: a few seconds at one request a second, and up to about twenty more for the day's first command, which asks KIS for the calendar (up to 20 pages).
  A run waits up to 10 seconds for a command that holds the account, then ends with `busy.locked` (exit 1) and nothing sent: issue no commands around a run's start, and start the run again if it happens.
- Ctrl-C stops a read before its next broker request, and an order command before its decision starts (exit 130, `interrupted`); once an order command has its result, a stop leaves it as it is, with `owed` `null`; a request in flight is not cut short: each of its HTTP stages may take 30 seconds, a read is tried again once, an order list may take several pages, and the shared token's lock may be waited for 30 seconds.
- They share the run's access token, and the trading calendar read that day, through files in `$XDG_CACHE_HOME/algotradelib` (else `~/.cache/algotradelib`).
- Naming a KIS account for them, the operator accepts, as cmdatl cannot enforce it: one writer per account (no other app or machine trades it while the journal owes anything), and that matching by attributes cannot prove an identical order placed by hand at the same time was not cmdatl's.
- Every command and run on the account uses one state directory, on every day and even when nothing is owed: the lock, the journal, today's count and the plans live in it.
  Its root is `$XDG_STATE_HOME/cmdatl` when that variable names an absolute directory, else `$HOME/.local/state/cmdatl` (on Windows `cmdatl\state` in an absolute `XDG_STATE_HOME`, else in `%LOCALAPPDATA%`), and `cmdatl status` shows the account's directory as `state_dir`.
  A command or run started with another value is a second writer on the same account: it needs no new armed file, since that sits beside the operator's file, and it takes its own lock and starts with an empty journal, no orders counted today and no plans.
  Each such directory has the whole of `limits.daily_orders`.
  Between a fill and the holdings showing it, or between KIS's acknowledgement and its list showing the order, a second directory can place the same order again: a target of 100 under a `limits.position` of 100 can end with 200 held, more directories can go further, and only KIS's own checks of buying power and sellable quantity bound it.
  Before trading from a new terminal, service or agent harness, compare `state_dir` in `cmdatl status` with the directory the account has used so far.
  These variables are the operator's to set and to keep the same everywhere, never an agent's.

### An Alpaca account

`[account] broker = "alpaca"` names an Alpaca account: its paper trading is `env = "demo"` (the default), and `env = "real"` is Alpaca's live host, on the same code path.
Live trading is supported; the library's adapter has been checked on paper only.

```toml
[account]
broker = "alpaca"
env = "demo" # Alpaca's paper trading; "real" is the live host
# number = "PA0000000000" # optional: the login names the account; written, it must match the login

[limits]
symbols = ["SPY"]
position = { SPY = 2 }
order_value = "1000" # in USD, as every amount on this account
daily_orders = 3 # per US trading day, counted from 00:00 at UTC-5
```

```sh
cmdatl auth login --broker alpaca --env demo # the paper keys: the API key ID and the secret key
```

- Alpaca states no buying power (its account is a margin account), so without a [run budget](#a-run-budget) cmdatl does not buy on it: `cmdatl run` is refused before anything is read (`config.invalid`, exit 1), and an `order plan` or `order place` that would buy is refused (`refused.no_buying_power`, exit 3, nothing sent).
  With `limits.budget` the run and the buys go ahead within the run's cash. Sells, `order cancel`, `order reconcile`, `order release`, `status`, `account`, `quote` and `order list` work as on a KIS account (see [Commands on a KIS account](#commands-on-a-kis-account)).
- `cmdatl auth login --broker alpaca` asks Alpaca which account the keys trade (one read, which changes nothing) and stores its number with the login, as KIS's login carries its own; a paper key given for `--env real`, or the reverse, or keys Alpaca refuses, are refused `auth.account_unread` and nothing is stored. `auth status` shows the number masked.
- At every start the number is the login's; a `number` written in `[account]` must equal it, or the start is refused `auth.account_mismatch`; Alpaca is asked once more (one listing, before the account's directory is made) that the keys still trade that account.
  A login stored before cmdatl learned the number is refused `auth.account_mismatch` with the `auth login` to run again.
- The phase comes from Alpaca's stated session hours, so `open` is exactly Alpaca's regular session, daylight saving and early closes included; times in replies stay KST with their offset.
- `buying_power` and `cash` are `null`.
- An order cmdatl lets through is also refused by Alpaca's adapter while Alpaca's clock does not say the regular session (Alpaca's `market_closed`: nothing sent, exit 3 `refused.withheld`); a sell takes three reads (the asset, the position, the clock) before it is sent, at one request a second per host, so a few seconds.
  An order that reaches Alpaca after the regular close (16:00, earlier on an early close) is queued by Alpaca for the next trading day: the clock is read in those seconds before it, which bounds the window.
- Quantities are whole shares unless fractions are asked for, in the stocks Alpaca calls fractionable: a run asks with `quantities = "fractional"` in its [run spec](run-spec.md#fractions-of-a-share-or-coin), an order command with a target written with a decimal point, `--target 1.5`, or `--target 10.0` for a whole one.
  Without the point, a symbol the account holds a fraction of is refused (`refused.fractional_holding`, exit 3).
  `limits.position` takes a decimal written as a string (`SPY = "2.5"`).
- A run sends at one request a second per host, with one more of a burst kept for orders; a command at one request a second.
- A run reads Alpaca's IEX bars (`1m` to `1h`, or `1d`), one request per symbol each read whatever the warm-up, up to 9,998 bars of warm-up (a read is at most 9,999 bars).
  Its intraday bars include pre- and post-market trades: under the default `limits.phases` only bars that began in the regular session send, so the 09:29 pre-market bar read at 09:30 does not.

### An Upbit account

`[account] broker = "upbit"` names an Upbit account, its KRW markets (`KRW-BTC`, `KRW-ETH`, ...).
Upbit has no demo: `env = "real"` is required, and every order is real money.
Runs and every account command but `clock` work as on a KIS account (see [Runs on a KIS account](#runs-on-a-kis-account) and [Commands on a KIS account](#commands-on-a-kis-account)), with these differences; a run's spec writes `replay.market = "crypto"`.

```toml
[account]
broker = "upbit"
env = "real"

[limits]
symbols = ["KRW-XRP"]
position = { KRW-XRP = "10.5" } # an integer, or a decimal in a string
order_value = "50000" # in KRW
daily_orders = 3 # per UTC date
```

```sh
cmdatl auth login --broker upbit # the access key and the secret key
```

- Upbit names no account number, so the account is named `upbit`: it is the account's number in replies, its folder (`upbit-real-upbit`) and its journal, and `number`, when written, must equal it.
  Another Upbit account logs in with a name of its own (`--account-name`), and keeps its own state.
- The market trades day and night: the phase is `open` around the clock, and a run goes on across days until it is stopped.
  The account's day is the UTC date (from 09:00 KST): `limits.daily_orders` counts on it, and an order is cmdatl's own only on the UTC day it was placed, as on every account.
- Upbit has no day order: a limit rests until it fills or is cancelled.
  An order still resting at 00:00 UTC, a run's or one `order place` sent, stops being the run's but keeps resting and can fill: cancel it in Upbit.
- Targets, holdings and `limits.position` take fractions of a coin, to nine decimals: `--target 0.25`, and a program's target as it states it.
  An order is rounded down to Upbit's step; a target less than one step from the holding is `met`.
- A run sends up to six requests a second sustained per client, after a burst of six with two kept for orders; a command one request a second.
- Upbit's client refuses before sending what Upbit would not take as cmdatl sends it, as any broker's refusal: a market buy (Upbit sizes it in won, a target in units), a total below 5,000 or above 1,000,000,000 KRW, a price off Upbit's grid.
  So a run's buys need `[orders] type = "limit"` in its spec.
- A backtest on Upbit's candles (`1s`, `1m`, `3m`, `5m`, `10m`, `15m`, `30m`, `1h`, `4h` or `1d`) replays them as `replay.market = "crypto"` ([Run settings](run-spec.md)).

### A Binance account

`[account] broker = "binance"` names an account on Binance Spot, its USDT markets (`BTCUSDT`, `ETHUSDT`, ...).
The Spot testnet is Binance's demo: `env = "demo"`, the default, where every order is test money.
With `env = "real"` orders are real money on binance.com, under the same limits and the armed file.
Runs and every account command but `clock` work as on a KIS account (see [Runs on a KIS account](#runs-on-a-kis-account) and [Commands on a KIS account](#commands-on-a-kis-account)), with these differences; a run's spec writes `replay.market = "crypto-usdt"`.

```toml
[account]
broker = "binance"
env = "demo" # the testnet

[limits]
symbols = ["ETHUSDT"]
position = { ETHUSDT = "2.5" } # an integer, or a decimal in a string
order_value = "10000" # in USDT
daily_orders = 3 # per UTC date
```

```sh
cmdatl auth login --broker binance --env demo # the API key and its Ed25519 private key
```

- The login holds the API key and its Ed25519 private key.
  The prompt takes the key's whole base64 body if it fits on one line; otherwise its full PEM text goes through `--with-secret` or its [variable](logins.md#logins-from-environment-variables) ([Logins](logins.md)).
  A real key places orders only with Binance's trading permission ("Enable Spot & Margin Trading" in its API management): without it the account is read, and Binance refuses every order.
  Binance names no account number, so the account is named `binance`, as Upbit's is `upbit`: its folder is `binance-demo-binance` or `binance-real-binance`.
- A backtest with `bars.source = "binance"` reads the demo login and writes the store's `source=binance-testnet`, which replays as `replay.market = "crypto-usdt"` (USDT, 100000 opening cash by default) ([Run settings](run-spec.md)).
  It also takes `1s`, `6h`, `8h`, `12h`, `3d`, `1w` and `1mo` bars, which a run does not trade.
- The market trades day and night: the phase is `open` around the clock, and a run goes on across days until it is stopped.
  The account's day is the UTC date (from 09:00 KST): `limits.daily_orders` counts on it, and an order is cmdatl's own only on the UTC day it was placed, as on every account.
  A run does not act on the day's last intraday bar, which ends at 00:00 UTC, in the next day: one in six of `4h` bars.
- A run sends up to eight reads back to back, two more kept for orders, then one request a second; a command one request a second.
- Binance has no day order: a limit is sent good till cancelled.
  An order still resting at 00:00 UTC, a run's or one `order place` sent, stops being the run's but keeps resting and can fill: cancel it on Binance.
- Targets, holdings and `limits.position` take fractions of a coin, to nine decimals: `--target 0.25`, and a program's target as it states it.
  An order is rounded down to the symbol's step at Binance (`LOT_SIZE`); a target less than one step from the holding is `met`.
- Binance takes a buy's fee from the bought coin, unless the account pays its fees in BNB: 1 ETH bought at 0.1 % holds 0.999.
  The run accounts for the order from its history row, and a run budget counts the 0.999.
  A target still at 1 then asks for the missing 0.001, which Binance refuses when it is worth less than its minimum order.
- A fee paid in BNB leaves the bought coin whole, and is not in the run's profit: a run budget books it as zero, and the run's `filled` event states it.
  Those fees also come out of the BNB the account holds, so a sale of BNB itself (`BNBUSDT`) while they are paid in BNB is held for the operator.

### A Kiwoom account

`[account] broker = "kiwoom"` names a Kiwoom account: a demo account (모의투자) unless `env = "real"`, on the code path KIS's takes.
Runs and every account command but `clock` work as on a KIS account (see [Runs on a KIS account](#runs-on-a-kis-account) and [Commands on a KIS account](#commands-on-a-kis-account)), with these differences.

```toml
[account]
broker = "kiwoom"
env = "demo" # the default; "real" only when written out
# number = "5012345678" # optional: the login names the account; written, it must match the login
```

```sh
cmdatl auth login --broker kiwoom --env demo # the app key and secret key; Kiwoom is asked which account they trade
```

- Kiwoom publishes no trading calendar, so cmdatl takes a day as a trading day only once the broker's own daily bar of one of the first three of `limits.symbols` is dated today, which happens at that symbol's first trade.
  Until then (before 09:00, before the day's first trade, all day on a holiday, at a weekend) the phase is `unknown`: nothing is placed and `order plan` answers `refused.phase`; reads, cancellations, `order reconcile` and `order release` work.
  The bar is read only at or after 09:00, so `pre_open` is never reached; the bar's volume does not say when in the day it traded, so volume from before 09:00 (an off-hours session, or the auction of a late-open day) proves the day once 09:00 has passed.
  The window is KRX's 09:00-15:30 KST.
  On a day KRX opens late (the first trading day of the year, the CSAT day), the window says `open` from 09:00 while KRX is still in its opening auction once a trade proves the day; the collar still bounds every limit.
  A run reads the day every minute until it is proven, and starts before the first trade without refusing.
- Kiwoom takes orders while KRX is shut (a regular limit order was accepted at 19:42), so a Kiwoom account's `limits.phases` may list only `open`, the default: a file naming `pre_open` or `post_close` is refused (`config.invalid`) before Kiwoom is contacted: an account command refuses it before reading the login, and `cmdatl run` reads the login and starts the run, which refuses it at once.
- Kiwoom's balance request names one venue and does not say whether that filters the positions or only prices them; cmdatl asserts the second (the KRX request lists every position, its tradable quantity covers the whole holding), on one demo observation.
  If the assertion were wrong, a share bought on NXT or through SOR would be missing: a buy could pass a `position` cap already reached, and a sell of the missing share would be refused.
  cmdatl's own orders go to KRX, so its own buys are always counted.
  Before a real account's first order the operator checks it, and orders only on a "go":
  with anything held or resting, Kiwoom's balance is read with KRX, NXT and KRX again, and every position (NXT- and SOR-bought ones included) must show the same quantity and tradable quantity on all three and in the app; a comparison that cannot be made, or that disagrees, is a "no-go".
  An account holding nothing and resting nothing needs no comparison.
  Either way the account is exclusive to cmdatl for the trial: no order from the app or another program, and no holding of a run symbol cmdatl did not buy (a run sells every share of its symbols, and a recovery sweep can take an identical app order for cmdatl's after a lost acknowledgement).
- `status` and a run's `start` event list both assumptions in `assumed`: `trading_day_from_bars` and `holdings_valuation_only`.
- Every order goes to KRX (Kiwoom requires a venue); a cancel carries the venue Kiwoom lists for the order.
- Kiwoom lists a working order with a time and no date; cmdatl takes one as its own only when the day's order history shows the same number, instrument, side, quantity and price today.
- A daily run decides on Kiwoom's daily bars, which since 2026-09-14 span KRX's after-market (16:00-20:00) too, unlike KIS's; a minute run (`[bars] interval = "1m"`) on its minute bars, which skip minutes without a trade where KIS's same-day bars are flat filler rows.
- A run left up for days may meet the previous day's working order, which the demo has listed after midnight under a number Kiwoom can reuse: restart a Kiwoom run each trading day.
- Kiwoom answers 1 account request a second; cmdatl reads at one request a second.
- Kiwoom's recognized refusals are a sell of shares not held and a cancel of nothing left; any other refusal on a real account is an unknown outcome (exit 4), settled by `cmdatl order reconcile` and, for an eligible row, the operator's `cmdatl order release` after reading 미체결 in Kiwoom's app.

### A Toss account

`[account] broker = "toss"` names a Toss account, for KRX shares in won.
Toss has no demo: the operator file must write `env = "real"`, or every command and run is refused before any login is read (`config.invalid`), and the first order is real money.

```toml
[account]
broker = "toss"
env = "real" # Toss has no demo
# number = "..." # optional: the login names the account; written, it must match it exactly as Toss shows it

[limits]
symbols = ["005930"]
position = { "005930" = 1 }
order_value = 100000 # in KRW, as every amount on this account
daily_orders = 3
```

```sh
cmdatl auth login --broker toss # the client id and the client secret; asks Toss which account the keys trade
```

- The commands and runs work as on a KIS account (see [Commands on a KIS account](#commands-on-a-kis-account)); every command and run binds its session to the account Toss lists for the login's number (one listing before the account's directory is made).
- Only KRX shares: a symbol whose reference data or quote is in another currency (a US share) is refused by `order plan` and `order place` (`refused.currency`, exit 3, nothing sent), refused at a run's start (`run.reference_unreadable`), and gives no price at the placement boundary.
- Positions and working orders show their `currency`, so the US shares and orders the account holds from the app appear with `USD` beside the KRX ones in `KRW`.
- A holding Toss reports as a fraction of a share is refused by the order commands (`refused.fractional_holding`, exit 3): the operator settles the fraction in the app.
- An order placed in the app that Toss lists, KRX or US, refuses a run's start while it rests (`refused.orders_resting`).
  Toss's listing leaves out some order types (pre- and post-session closing-price orders) and shows no conditional order, so cmdatl cannot see those: the operator checks the app for pending and conditional orders, and for 주식 모으기 or 자동 주문, before starting a run.
- A run stopped with a withdraw cancels only the orders it can show it placed, as on a KIS account; an order placed in the app while the run was up, KRX or US, stays resting and is named in `left_resting` with its `currency` (`USD` for a US order), and the run ends exit 0 when that is all.
  A disarmed run ends the same way when only such orders rest, and exit 4 (`unknown.owed_at_end`) after its wait when one of its own does.
  Toss's US day market (about 09:00-17:00 KST, shifting with US daylight saving; Toss's trading-hours FAQ has the times) overlaps KRX's hours; an app order on a run's symbol counts against the run's cap and target, so place none there while a run is up.
- A domestic order needs the account's 투자자지시 거래소 set to 통합 (SOR) in the app, which the operator confirms before the first order; otherwise Toss refuses it (`422`), and like every Toss refusal but a rate limit that is an unknown outcome: exit 4, the row owed and the symbol held until the operator's `order release`.
- Bars and quotes are KRX and NXT combined; a day order routed through SOR can rest on NXT and fill until 20:00.

### The order stream

`order_stream = true` in the run spec's `[build]` makes a run on a broker's account listen to the broker's order notices: a notice makes the run read the order list and holdings within a second or two instead of at the next ten-second read.

```toml
[build]
order_stream = true # in the spec file only; read by a run on a broker's account
```

- A notice only says to read now: the broker's REST reads stay the truth, and a run whose stream stops polls as before.
- The stream is compiled into the run's driver.
  The key is refused on the command line, and every other command and a mock run ignore it.
- KIS, Kiwoom, Toss, Alpaca, Upbit and Binance have a stream; a run on a [broker folder](brokers.md)'s or a spec's account starts and polls, and its `start` event says `order_stream: "none"` with `order_stream_reason`.
- A run that streams says `order_stream: "starting"` in its `start` event (the stream starts at the first read after it), and `order_stream_warning` names what another program on the same login can do to it: KIS keeps one notice connection per app key, Kiwoom one session per token, Toss two connections per account, Upbit five private connections per account pocket (a sixth is refused); Alpaca and Binance state no limit for it (`null`).
  A run cannot see another program on the login: give the stream to one program at a time.
- Two events follow: `{"event":"order_stream","state":"subscribed"}` when the run first sees the subscription confirmed, and `{"event":"order_stream","state":"gave_up","reason":...,"message":...}` once, when the stream stops for the rest of the run.
  `reason` is one of `no_hts_id`, `hts_id_refused`, `key_in_use`, `approval_failed`, `refused`, `reconnect_limit`, `unpaced` and `failed` (anything else); the broker's or the library's own text is never shown.
- The `heartbeat` gains `order_stream`: `connecting`, `subscribed`, `gave_up` or `none`.
- KIS's stream needs the login's HTS ID ([Broker logins](logins.md)); without one the run says `gave_up` with `no_hts_id` and polls.
- The stream closes after the reply: the account's lock is already released, and the process can take up to 2 seconds more to exit, longer while a name lookup is blocked.

### Trade flow

`trade_stream = true` in the run spec's `[build]` makes a run receive the broker's signed trades on its order stream's connection (so it implies `order_stream`), for a program that reads `buy_volume` and `sell_volume`.

```toml
[build]
trade_stream = true # in the spec file only
```

- No broker's signed trade feed is supported yet: until one is, every run with the key or with a program that reads flow is refused before anything connects.
- Refused before any login is read (`spec.invalid`, with `key` naming the setting): a program reading flow without the key, or the key or such a program on an account whose broker has no supported feed, the mock and broker folders included (both `key: "build.trade_stream"`); `bars.interval` other than `"1m"`; more symbols than the broker's feed takes on one connection (`key: "instruments"`).
- A run with trades places nothing until the broker has acknowledged every symbol's subscription: the boundary refuses each placement with the reason `trade_stream_not_ready`, after its own reads and the operator's checks (whose reasons come first), and sends nothing.
  Without every acknowledgement 60 s after the start, the run withdraws (`stopped: trade_stream_not_ready`); when the trades stop for good it withdraws too (`stopped: trade_stream_gave_up`), as a signal does.
  A connection lost and regained only leaves its minutes' flow undefined.
- The trades are compiled into the run's driver.
- On a broker's account the `start` event says `trade_stream`: `"starting"`, or `null` when not asked (a mock run's `start` has neither stream field).
- Two events follow, as for the order stream: `{"event":"trade_stream","state":"subscribed"}` when the run first sees every symbol acknowledged, and `{"event":"trade_stream","state":"gave_up","reason":...,"message":...}` once, when the trades stop for good (the run then withdraws).
  `reason` is one of `no_symbols`, `too_many_symbols`, `tape`, `refused`, `reconnect_limit` and `failed` (anything else); the broker's or the library's own text is never shown.
- The `heartbeat` and the `end` event gain `trade_stream` (`connecting`, `subscribed` or `gave_up`) and, with trades, `flow_minutes`: `attached`, the one-minute bars that got flow so far, and `missing`, those that did not (counted at each symbol's read of a closed minute).
- A backtest or an evaluation of such a program is refused (`program.flow_unavailable`): bars from history carry no flow.
  `replay.undefined_flow = true` replays it with `buy_volume` and `sell_volume` undefined on every bar.

### Depth

`depth_stream = true` in the run spec's `[build]` makes a run receive the broker's order books (the best bid and offer and the levels below), for a program that reads `bid_price`, `bid_quantity`, `ask_price` and `ask_quantity`; `depth = true` in a `[record]` table also writes the books the run sees to a file.

```toml
[build]
depth_stream = true # in the spec file only

[record]
depth = true # in the spec file only; needs depth_stream
```

- No broker's depth stream is supported yet: until one is, every run with the key or with a program that reads the book is refused before anything connects.
- Refused before any login is read (`spec.invalid`, with `key` naming the setting): a program reading the book without the key, or the key or such a program on an account whose broker has no supported depth stream, the mock and broker folders included (both `key: "build.depth_stream"`); a program reading the book on daily bars, `bars.interval = "1d"` or none (`key: "bars.interval"`), since the fields are undefined on daily bars (a run that only records may trade them); no symbol, more symbols than the broker's stream takes on one connection, or a symbol that is not a code the stream takes (`key: "instruments"`); an algotradelib that gives the broker's stream no check of its codes refuses every run with the key (`key: "build.depth_stream"`).
- The books are compiled into the run's driver.
  Every run on a broker's account builds its driver before the credential store is asked for a login, so a refused build never asks for one.
- A program that reads the book opens or adds to no position while any symbol lacks a usable book: the boundary refuses such a placement with the reason `depth_stream_not_ready`, after its own reads and the operator's checks, and sends nothing.
  An order that only reduces the position held still goes, through every other check, so a lost book never keeps a run from selling what it holds: a sell of at most the shares held, less the sells already working and the run's own sells placed since, or the same for a buy that covers a short.
  It is judged on the run's latest holdings and working-orders reads, at the moment it is placed: when either read failed, could not sum the symbol, listed a working order of the symbol with no positive quantity or with filled or amendable quantities that contradict it, or is older than 70 seconds or `limits.portfolio_age`, whichever is shorter (on the machine's steady clock), or when the holdings read began before the working-orders read, the order is refused too.
  A book is usable from the broker's acknowledgement of the symbol's subscription until the connection is lost, when it is not an auction's expected book, has at least one side and has not passed the time the broker's schedule gives it.
  The run never withdraws for that: auctions, a book that expires and a connection being regained only refuse placements, and orders already working stay working.
  When the books stop for good the run withdraws every working order of the run, a resting exit included (`stopped: depth_stream_gave_up`), as a signal does; a run that only records goes on.
- On a broker's account the `start` event says `depth_stream`: `"starting"`, or `null` when not asked, and `depth_record`: the record file's path, or `null` (a mock run's `start` has neither).
- `{"event":"depth_stream","state":"subscribed"}` when the run first sees every symbol's subscription acknowledged: the symbols are registered, which does not mean a usable book has come; `{"event":"depth_stream","state":"gave_up","reason":...,"message":...}` once, when the books stop for good.
  `reason` is one of `no_symbols`, `too_many_symbols`, `refused`, `reconnect_limit` and `failed` (anything else); the broker's or the library's own text is never shown.
- `{"event":"book_missing","symbol":...,"bar":...}` once a run, for the first bar the program saw without a top of book: its symbol and its end.
  It is written before any later placement leaves, so a placement made while the books are ready can still follow a bar that had none.
- The `heartbeat` and the `end` event gain `depth_stream` (`connecting`, `subscribed` or `gave_up`) and, for a program that reads the book, `book_bars`: `attached`, the intraday bars delivered with a top of book, and `missing`, those without one.
- What the fields hold: bars from history carry no top, so an indicator over the fields warms up on live bars only; the first live bars can lack one until a book follows the acknowledgement (on Toss, until its first frame); after a lost connection bars lack one until a book returns; an auction's expected book, or a book past the time the broker's schedule gives it, gives none; a one-sided book defines that side only.
- `record.depth` writes `books.jsonl` in the run's directory (created readable by its owner only), one line per book: `symbol`, `venue` (the venue served), `sequence`, `received_at`, `exchange_time` (`null` when the feed gives none), `indicative`, `valid_until` (`null` when none), and `bids` and `asks` as `[price, quantity]` decimal strings, best first.
  It samples the latest book of each symbol about once a second, between broker calls: books in between are not written, and a gap in `sequence` counts them.
  It is a record of what the run saw, not an input a backtest can replay.
  A file that cannot be opened or written says `{"event":"depth_record","state":"stopped","reason":"open"}` (or `"write"`) once and recording stops; the run goes on.
- A backtest or an evaluation of a program that reads the book is refused (`program.book_unavailable`): bars from history carry no book.
  `replay.undefined_book = true` replays it with the four fields undefined on every bar.
  The compiled program decides: one that reads the book although `atlc check` said it did not is refused by the backtest driver before it fetches or replays anything.

### A run budget

`limits.budget` in the operator's file is a run's starting cash, in the account's currency: buys spend it, sells return their proceeds, and the run never borrows; a run sells only the shares it bought.
The library keeps the run's cash and shares in the account's journal (algotradelib's run budget).

```toml
[limits]
budget = "5000" # the run's starting cash, written as order_value is
fees = { commission_rate = 0, commission_minimum = 0 } # required with budget; Alpaca charges none
# fees = { commission_rate = "0.00015", commission_minimum = 0, sell_tax_rate = "0.0018" } # a Korean broker's, as its fee page states

[[limits.transfer]] # optional: cash added to the current run, or taken from it with withdrawal = true, once by its id
id = "2026-11-22-a"
amount = "1000"
```

- `[limits.fees]` takes `commission_rate` and `commission_minimum` (required, 0 where the broker charges none), `institution_rate` and `sell_tax_rate` (optional); rates are fractions (`"0.00015"` is 0.015 %), written as strings.
  A fee the broker states on a fill is booked as stated; otherwise it is estimated from these, rounded up.
- `cmdatl run` opens a new run: the old run's open orders are cancelled first and booked to it (`--wait-open-orders` waits for them instead), then the new run starts with `limits.budget` and no shares.
  `cmdatl run --resume` takes up the account's current run, its cash and shares, and applies the `[[limits.transfer]]` entries it has not applied yet; a new run refuses a file that lists transfers.
- The order commands always take up the account's current run; with no run on the account they answer `refused.no_run` (exit 3, nothing sent); they never apply `[[limits.transfer]]`, which only `cmdatl run --resume` applies.
  On the mock account the order commands therefore need a run that only a broker account's `cmdatl run` opens: a mock run keeps its own market and journal, and opens its own run.
- A buy must fit the run's cash less what its open buys reserve, and a sell the run's own shares less its open sells; the guard's reasons are `run_budget_exceeded`, `run_buy_needs_limit` (a market buy; cmdatl's orders carry a limit), `run_holding_exceeded` and `run_ledger_unsettled` (the run's figures unknown, as while an order's outcome is unknown), in an order command's refusal (`refused.guard`, its `detail`); a run counts them under its reply's `refused.guard`.
- `status` and `account` show `run_budget` (the run's `id` and whether it is `opened`, with a `next` when there is none), `run_cash` and `run_holding` by symbol; a run's `start` event and its heartbeats show them too, with `closing` while a new run waits for the old run's orders (and a `next`).
- Without `--wait-open-orders` each of the old run's open orders is cancelled once per process: an order the broker refused to cancel, or one waiting to be booked, keeps the new run closing until the operator settles it (the broker's app, `cmdatl order release`).
- On a broker that states no buying power (Alpaca) a budget is what lets a run start and a command buy; on one that does (KIS), both the broker's buying power and the run's cash bound a buy.
