# Scripting Replay Trader with Lua

Every indicator and strategy in Replay Trader is a Lua script, including the built-in ones. You can add your
own without rebuilding anything:

- Put indicators in `scripts/indicators/` and strategies in `scripts/strategies/`, inside the app's data
  folder. The **Scripts folder** button in the app opens it.
- Saved changes are picked up within a second. You can also press **Reload scripts**.
- A file with the same name as a built-in script replaces it.
- `scripts/examples/` holds copies of every built-in script to start from. The app rewrites them on each
  launch and never loads them, so copy the ones you want into `indicators/` or `strategies/` before editing.

Scripts use Lua 5.4 with the `string`, `table`, `math`, `utf8` and `coroutine` libraries, but no file or OS
access. `print(...)` writes to the log. A script that runs for too long (an endless loop, say) is stopped with
an error instead of freezing the app.

**Times** are New York minutes since 1970-01-01, the same clock as the chart. These helpers convert them:

| Helper | Returns |
|---|---|
| `time.hhmm(t)` | 935 for 09:35 |
| `time.tod(t)` | Minutes since midnight |
| `time.date(t)` | `"2025-04-09"` |
| `time.ymd(t)` | Year, month, day |
| `time.weekday(t)` | 0 = Sunday |
| `time.session(t)` | Globex session id (the 18:00 open starts the next one) |
| `time.is_rth(t)` | True from 09:30 to 16:00 |

## Indicators

```lua
-- scripts/indicators/my_sma.lua
return indicator {
  name = "My SMA",
  overlay = true,                      -- on the price chart (false: its own pane below)
  params = {
    { "period", 20, min = 2, max = 500 },                   -- integer: a number field
    { "mult", 1.5, min = 0.1, max = 5, step = 0.1 },        -- decimal: step sets the precision
    { "source", "close", options = { "close", "hl2" } },    -- string: a dropdown
    { "show_band", true, label = "Show band" },             -- boolean: a checkbox
  },
  plots = {
    { "avg", width = 1.6 },              -- no colour: uses the indicator's swatch colour
    { "upper", color = "#88aaff", alpha = 0.6 },
    { "lower", color = "#88aaff", alpha = 0.6 },
  },
  fills = { { "upper", "lower", alpha = 0.08 } },  -- shade between two plots
  calc = function(bars, p, out)
    local avg, src = ta.sma(p.period), source(bars, p.source)
    for i = 1, bars.n do
      local v = avg:update(src(i))
      out.avg[i] = v
      if v and p.show_band then out.upper[i], out.lower[i] = v * (1 + p.mult / 100), v * (1 - p.mult / 100) end
    end
  end,
}
```

**`calc(bars, p, out)`** runs whenever the bars on the chart change. You'll rarely need to optimize it: it
covers the bars in view plus a warm-up.

`bars` holds the chart's bars on the current timeframe, oldest first, as arrays indexed `1..bars.n`:

| Field | Meaning |
|---|---|
| `open`, `high`, `low`, `close`, `volume` | Prices and volume per bar |
| `time` | Bar start time |
| `last_complete` | Index of the last closed bar. `bars.partial` is true while the last bar is still forming |
| `tf` | Timeframe in minutes (1440 = daily) |

The last bar is still forming during replay. Anything that needs bars to its right, such as pivots, should stop
at `last_complete`, so it never draws something the future decides.

`p` holds the params by name: numbers, booleans, and the chosen option's string.

`out.<plot>[i] = value` sets a plot's value. Leave it `nil` where there is no value. `out` can also draw
shapes:

- `out:marker(i, price, "up" | "down", plot)` draws a triangle below the price (pointing up) or above it
  (pointing down), in the plot's colour.
- `out:segment(i0, i1, price, plot, alpha)` draws a horizontal line from bar `i0` to bar `i1`.
- `out:bar_color(i, plot)` draws bar `i`'s candle in the plot's colour instead of green or red.
- `out:highlight(i, plot, alpha)` shades a full-height column behind bar `i` in the plot's colour (alpha
  defaults to 0.15).
- `out:note(text, plot)` adds a line of text under the indicator's legend entry, with a swatch in the plot's
  colour. Use it to report a result, such as the "Chart patterns" indicator's "Ascending triangle: forming".
  Notes come from the latest `calc`, so they change as the replay plays (up to 20 lines).
- `out:order(side, kind, price, opts)` asks for an entry order (`trades = true` indicators only; see below).

**Indicators that trade.** With `trades = true` in the definition, the indicator gets an **Auto-trade** box in the
Indicators panel. While it is ticked, the replay re-runs the indicator after every revealed minute, on the
timeframe chosen next to the box (5m to start; a warning shows when the chart is on another one), and keeps one entry order working to match its latest
`out:order` call: placed, moved to the new price, or cancelled when the call stops. Call it once, for the next
trade (after the loop over the bars). `side` is 1 to buy or -1 to sell, `kind` is `"stop"`, `"limit"` or
`"market"`, and `opts` may hold `stop`, `target` and `target2` (bracket distances in points; 0 = none; left out,
the Order Ticket's bracket applies) and `qty` (left out: the ticket's quantity or its risk sizing). It only
enters from flat; the bracket works like a manual entry's (one stop for the position, two scale-out targets).

**Definition options:**

- **Plot styles:**
  - `"line"` (default).
  - `"step"`: each bar's value drawn flat across its own width. Use it for levels.
  - `"histogram"`: bars from zero. Add `color_by = "bar"` to colour each bar by its candle.
  - `"markers"`: draws nothing itself, and exists to give markers, segments, bar marks and notes a colour.
- **Pane options:** `range = { 0, 100 }` fixes the pane's scale, `levels = { 30, 70 }` draws reference lines,
  and `zero_based = true` starts the scale at 0.
- **`label = function(p) return "My SMA " .. p.period end`** sets the legend text. The default is the name
  followed by the numeric params.
- **`warmup = function(p) return 4 * p.period end`** sets how many bars before the view to compute from. The
  default is 4 × the largest integer param + 10.

### Candlestick patterns

The **Candles:** indicators mark Steve Nison's patterns (*Japanese Candlestick Charting Techniques*): engulfing,
hammer and hanging man, shooting star and inverted hammer, piercing and dark-cloud cover, harami (and harami
cross), morning and evening stars, doji, and three white soldiers and black crows. **Close beyond prior** marks a
red candle followed by a green candle that closes above its high (and the reverse).

- **Display.** The pattern's candles are recoloured: blue for bullish, purple for bearish by default. "Mark as"
  can switch to shaded columns or small triangles instead. Green and red stay reserved for the chart's own
  candles and for backtest trades.
- **Trend filter.** Each pattern needs a prior trend (10 bars by default; 0 turns it off). Sizes such as "long
  body" are relative to the average of the previous 14 bars.
- **Confirmation.** Patterns that Nison says need confirmation (hanging man, inverted hammer) can wait for the
  next candle, so they appear one bar late.

The files share their helpers. Regenerate them with `tools/gen_candle_indicators.py` rather than editing one by
hand.

## Strategies

A strategy trades the paper account automatically. It runs in two modes:

- **Auto-trade:** tick "Auto-trade the replay" in the Strategy panel, and it trades alongside you as the
  replay plays.
- **Backtest:** press "Run backtest" to run it over a date range in the background. You get statistics, an
  equity curve and a CSV of the trades. The trades are drawn on the chart (entry triangle, a line to the exit,
  green for a gain and red for a loss). Click a trade in the list, use Prev / Next, or press `[` / `]` to
  jump to it: this starts a new replay session revealed to the end of that trading day, framed on the trade.
  **Equity inside trades** (or a click on the small equity curve) opens a window with the equity marked to
  market at every minute's close while a position is open:
  - **Time** puts the whole test on a time axis.
  - **Trades** gives each trade the same width, with its minutes spread evenly (closed hours take no room).
  - Wheel zooms, drag pans, and double-click fits.
  - Hovering shows the equity, the trade, and its open, worst and best P&L.
  - Clicking a trade opens it on the chart. With "Zoom to the selected trade", the window follows the trade
    you pick in the list.

Either way the strategy sees only closed bars on its own timeframe, and its orders fill from the next minute
on. The fill rules are the ones manual orders use: no lookahead, with slippage and commission from the order
ticket.

```lua
-- scripts/strategies/my_breakout.lua
return strategy {
  name = "Prior-bar breakout",
  description = "Buys a break of the prior 5-minute bar's high in an uptrend.",
  timeframe = 5,                        -- minutes per bar it sees (1 = every minute)
  warmup_days = 0,                      -- history it sees before it may trade (orders are refused until then)
  params = {
    { "qty", 1, min = 1, max = 10 },
    { "stop", 15.0, min = 1, max = 100, step = 0.25, label = "Stop (pt)" },
  },
  init = function(ctx, p)               -- start of a run (and of each new replay session)
    ctx.vars = { trend = ta.ema(50) }
  end,
  on_day = function(ctx, p)             -- each new Globex session (and right after init)
    ctx.vars.traded = false
  end,
  on_bar = function(ctx, p, bar)        -- each closed bar
    local ema = ctx.vars.trend:update(bar.close)
    if not ema or ctx.vars.traded or not ctx:rth() then return end
    if ctx:position() == 0 and bar.close > ema then
      ctx:buy(p.qty, { stop = ctx:high(0) + ctx.tick, stop_loss = p.stop, take_profit = 2 * p.stop })
      ctx.vars.traded = true
    end
    if ctx:hhmm() >= 1555 then ctx:flatten() end
  end,
  on_fill = function(ctx, p, fill)      -- each fill: side, qty, price, time, why ("market"/"limit"/"stop"),
    ctx:log("filled", fill.side, fill.price, fill.why)  -- protective (true for a stop loss / take profit)
  end,
}
```

### The `ctx` object

**Bars on the strategy's timeframe.** `k = 0` is the bar that just closed, `1` the one before.

- `ctx:open(k)`, `ctx:high(k)`, `ctx:low(k)`, `ctx:close(k)`, `ctx:volume(k)`, `ctx:time(k)` return values,
  or `nil` beyond the available history.
- `ctx:highest(n, k)` and `ctx:lowest(n, k)` return the extreme over `n` bars starting `k` bars back.
- `ctx:bar_count()` returns the number of bars available.

**Clock.**

- `ctx:now()` is the time the last minute closed. `ctx:hhmm()`, `ctx:date()`, `ctx:rth()` and `ctx:session()`
  are derived from it.
- `ctx:bar_end()` is the end time of the strategy bar that just closed.
- `ctx:market_open_next()` is false when trading stops right after that bar: the daily break, weekends,
  holidays and early closes.
- `ctx:trading()` is false during `warmup_days`.
- `ctx:adj()` (and `bar.adj`) is the contract-roll adjustment at the minute that just closed. Prices jump at
  each roll; `price - ctx:adj()` is continuous. Use it for anything that compares prices across days, such as
  multi-day returns, RSI or volatility.

**Account.**

- `ctx:position()` returns signed contracts.
- `ctx:avg_price()`, `ctx:last()` and `ctx:points_open()` return the entry price, the last price, and the
  open profit in points.
- `ctx:open_pnl()` and `ctx:closed_pnl()` return dollars, after commission. `ctx.point_value` is $ per point
  and `ctx.tick` is 0.25.

**Orders.** Each order call returns an order id.

- `ctx:buy(qty, opts)` and `ctx:sell(qty, opts)` place an order. They return `nil` during the warm-up.
  - With no `opts`, it's a market order.
  - `opts.limit = price` makes it a limit order, and `opts.stop = price` a stop order.
  - `opts.stop_loss = points` and `opts.take_profit = points` attach a bracket when the entry fills. Its two
    legs cancel each other.
  - `opts.risk = points` sets 1 R per contract for the position this entry opens, so backtest results are also
    reported in R. Without it, an entry's `stop_loss` distance is its R; with neither, the trade has no R.
    It needn't be a stop: a volatility unit (say, the standard deviation the entry is measured in) works
    too, and then a trade can lose more than 1 R. Adds to a position average their risks by size.
  - `opts.slippage = points` sets a market order's slippage, instead of the ticket's.
  - `opts.fill = "close"` fills a market order at the close of the bar that just closed, plus slippage,
    instead of at the next minute's open. This is the QuantConnect/LEAN backtest convention. Use it to
    reproduce results from there; the default is the more conservative choice.
- `ctx:flatten()` cancels all orders and closes the position at market.
- `ctx:cancel(id)`, `ctx:cancel_all()` and `ctx:modify(id, new_price)` manage working orders. Use `modify` to
  trail stops and move targets.
- `ctx:orders()` lists working orders: `{ id, side, type, price, qty, protective }`.
- `ctx:stop_order()` and `ctx:target_order()` return the current position's bracket legs.
- `ctx:round_tick(price)` rounds a price to the tick.

**State and logging.** Keep state in `ctx.vars`, or in locals: a script's top-level locals persist for the
run. `ctx:log(...)` writes to the log, with the replay time.

### Plots: what the strategy sees, on the chart

A strategy can draw the values it trades on: its averages, levels, stops, oscillators. Declare them in `plots`
(the same fields as an indicator's) and record a value each bar with `ctx:plot`. The chart shows them after a
backtest, or while the strategy trades the replay; "Strategy's plots" in the Strategy panel turns them off.

```lua
  plots = {
    { "trend", color = "#ba68c8" },                                   -- on the price chart
    { "stop", style = "step", hold = false, color = "#ef5350" },      -- only while it has a value each bar
    { "z", pane = "z-score", levels = { -2, 2 }, color = "#4fc3f7" }, -- a pane of its own below the chart
    { "daily low", hold = true, continuous = true },                  -- set once a day, held until the next
  },
  on_bar = function(ctx, p, bar)
    ctx:plot("trend", ema)
    if ctx:position() ~= 0 then ctx:plot("stop", ctx:stop_order().price) end
    ctx:plot("z", z)
    ctx:marker(bar.low, "up", "trend")       -- a triangle below the price ("down": above it)
  end,
```

- `ctx:plot(name, value)` sets the value at the bar that just closed. A plot without a value on a bar has a
  gap there. Naming a plot that isn't declared is an error.
- `ctx:marker(price, "up" | "down", plot)` draws a triangle in the plot's colour, on that plot's pane.
- **`pane`**: plots naming the same pane share it; without one they're drawn on the price chart. Put a pane's
  `range = { lo, hi }` and `levels` on any of its plots.
- **`continuous = true`**: the value is in continuous prices (`price - ctx:adj()`). The roll adjustment is
  added back when it's recorded, so the line sits on the chart's traded prices.
- **`hold = true`**: the value carries forward until the plot's next value, or until `ctx:plot(name, nil)`.
  It suits values set once a day or once a trade. `style = "step"` holds by default. Without `hold`, a value
  lasts until the strategy's next bar.
- **Other timeframes:** on a chart finer than the strategy's timeframe, lines run straight from bar to bar.
  Steps hold their value across the strategy's bar. On a coarser chart, each chart bar shows the last value
  inside it.
- **Recording:** values are recorded for every bar of the run, so a 1-minute strategy plotting every minute
  over many years uses memory. Recording stops at 12 million bars, and the chart says so.

The built-in EMA trend, RSI(2) oversold and Double seven strategies show how.

### Intraday helper: `session_tracker()`

For 1-minute strategies: create one in `init` (`ctx.vars.t = session_tracker()`) and call `t:update(bar, ctx)` at
the top of `on_bar`. It keeps today's RTH open, high, low and VWAP, the previous session's close, ATR20 of daily
RTH ranges, the bar count, and `last_rth` (the session's last RTH bar, including early closes), all in
continuous prices. See the comments in the prelude for every field.

### Streaming indicators: `ta`

Create these once, in `init`, then call `:update(...)` once per bar. Each returns the new value (also stored in
`.value`), or `nil` until it has enough bars.

| Constructor | Update with | Notes |
|---|---|---|
| `ta.sma(n)` | `x` | Simple moving average |
| `ta.ema(n)` | `x` | Seeded with the SMA of its first `n` values |
| `ta.rma(n)` | `x` | Wilder's moving average |
| `ta.stdev(n)` | `x` | Population standard deviation |
| `ta.rsi(n)` | `close` | Wilder's RSI |
| `ta.atr(n)` | `high, low, close` | Wilder's ATR |
| `ta.macd(fast, slow, signal)` | `close` | `.value` is the line; also `.signal` and `.hist` |
| `ta.highest(n)`, `ta.lowest(n)` | `x` | Extreme over the last `n` values |
| `ta.vwap()` | `price, volume, time.session(t)` | Resets each session; `.sd` holds the standard deviation |

`ta.crossover(a_prev, a, b_prev, b)` and `ta.crossunder(...)` are true on the bar where `a` crosses `b`.
`source(bars, name)` (indicators only) returns a function `i -> price` for "close", "open", "high", "low",
"hl2", "hlc3" or "ohlc4".

### Built-in strategies

Four strategies with tested results. Each buys after a short-term decline and holds for one to a few sessions.
All passed a 2010-2018 training period, a 2019-2022 test period and a held-out test on ES (S&P 500 futures),
after taker costs:

| Strategy | Rule | ES 2010-2026 Sharpe |
|---|---|---|
| Selloff absorption | session down at least 1 ATR20 from its open: buy the close, sell the next close | 0.68 |
| RSI(2) oversold | RSI(2) below 10: buy the close, sell the first close above the 5-session average | 0.81 |
| IBS reversion | close in the bottom 20% of the day's range: buy, sell the next close | 0.58 |
| Double seven | above the 200-session average, a 7-session closing low: buy; sell a 7-session closing high | 0.68 |

They are long only and partly overlap.

Overnight drift is intraday: long from the 18:00 Globex open to 03:00, skipping nights when RTH volatility is
below 0.8 times its one-year median. On NQ after costs its Sharpe was 0.68 (2010-18), 0.81 (2019-22) and 0.23
(2023-26, held out); it is sensitive to slippage at the evening open.

Three API examples show other features and have no tested edge:
opening range breakout (stop entries, brackets, breakeven stop), EMA trend (5-minute bars, trailing stop via
`modify`) and VWAP reversion (moving target, time stop, daily loss limit).

Level break-and-go is a port of a research study of NQ support and resistance: volatility-scaled swing levels,
buying the break of a large-swing level after a quiet half hour, with a 3σ target and a 3σ trailing stop. In
backtests it loses after costs in every period (about -0.2 R a trade in 2024-26). It is kept as an example of
building levels bar by bar inside a strategy.

Backtest results are hypothetical. They use 1-minute bars with conservative fill rules, so they still can't
model queue position, partial fills or fast markets. Treat a good backtest as a reason to look closer, not as
proof.
