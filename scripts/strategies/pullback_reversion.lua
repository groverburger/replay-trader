-- Pullback reversion (1m): buy pullbacks in up days, sell bounces in down days, exit past the short-term mean.
--
-- Each 1-minute close: z = (close - 15-minute average) / 15-minute standard deviation of closes.
-- Long when z < -entry, the close is at least `min_stretch` points below the average, and price is above the
-- 09:30 open (an up day); short is mirrored on down days. Exit when z has moved `exit_z` past the average on
-- the other side (z >= +exit_z for a long), after `max_hold` minutes, or at `flat` (default 15:00). No stop
-- unless `stop_sd` > 0. Entries from `start` to `last_entry`, one position at a time. Market orders.
-- Results in R: 1 R is one 15-minute standard deviation of closes at entry (opts.risk), stop or no stop.
--
-- Why it might pay: inside the hour, NQ's regular-hours minute moves partly cancel (variance ratio of 60-minute
-- to 1-minute moves about 0.93 since 2020), while across hours the day's direction tends to persist. A pullback
-- against the day's direction is where both point the same way.
-- Research (zero cost, 1-minute closes): rule family chosen on 2020-23; 2024-26 held out: about 10 ticks a
-- trade, 3.7 trades a day, Sharpe about 1.4 before costs and 1.0 with one tick each side plus commission.
-- The minimum stretch is in points, so it was set for 2020s price levels; min_stretch_bp scales it with price.
return strategy {
  name = "Pullback reversion (1m)",
  description = "Fades 15-minute stretches against the day's direction; exits past the mean; no stop by default.",
  timeframe = 1,
  params = {
    { "lookback", 15, min = 5, max = 120, label = "Lookback (min)" },
    { "entry_z", 1.5, min = 0.5, max = 4, step = 0.1, label = "Entry stretch (sd)" },
    { "exit_z", 1.5, min = -1, max = 4, step = 0.1, label = "Exit past mean (sd)" },
    { "min_stretch", 16, min = 0, max = 200, step = 0.25, label = "Min stretch (pt)" },
    { "min_stretch_bp", 0.0, min = 0, max = 100, step = 0.5, label = "Min stretch (bp of price, 0 = use points)" },
    { "with_day", true, label = "Only against the day's direction" },
    { "max_hold", 60, min = 5, max = 390, label = "Max hold (min)" },
    { "stop_sd", 0.0, min = 0, max = 10, step = 0.25, label = "Stop (sd beyond entry, 0 = none)" },
    { "start", 1030, min = 930, max = 1555, label = "First entry (hhmm)" },
    { "last_entry", 1429, min = 930, max = 1555, label = "Last entry (hhmm)" },
    { "flat", 1500, min = 935, max = 1559, label = "Flat by (hhmm)" },
    { "qty", 1, min = 1, max = 50 },
  },
  init = function(ctx, p)
    ctx.vars = { t = session_tracker(), sma = ta.sma(p.lookback), sd = ta.stdev(p.lookback), held = 0 }
  end,
  on_bar = function(ctx, p, bar)
    local v = ctx.vars
    v.t:update(bar, ctx)
    local c = bar.close - (bar.adj or 0)                       -- continuous price
    local mu, sd = v.sma:update(c), v.sd:update(c)
    local hhmm, pos = time.hhmm(bar.time), ctx:position()       -- hhmm of the bar that just closed
    if not v.t.rth then return end

    if pos ~= 0 then
      v.held = v.held + 1
      local z = (mu and sd and sd > 0) and (c - mu) / sd or 0
      if not ctx:market_open_next() then                        -- early close or data gap next: exit at this close
        ctx:cancel_all()
        if pos > 0 then ctx:sell(pos, { fill = "close" }) else ctx:buy(-pos, { fill = "close" }) end
      elseif (pos > 0 and z >= p.exit_z) or (pos < 0 and z <= -p.exit_z) or v.held >= p.max_hold or hhmm >= p.flat then
        ctx:flatten()
      end
      return
    end
    if #ctx:orders() > 0 or not (mu and sd and sd > 0) or not ctx:market_open_next() then return end
    if hhmm < p.start or hhmm > p.last_entry or not v.t.open then return end

    local z, dev = (c - mu) / sd, c - mu
    local day = c > v.t.open and 1 or (c < v.t.open and -1 or 0)
    local side = z < -p.entry_z and 1 or (z > p.entry_z and -1 or 0)
    local need = p.min_stretch_bp > 0 and p.min_stretch_bp * 1e-4 * bar.close or p.min_stretch
    if side == 0 or math.abs(dev) < need then return end
    if p.with_day and side ~= day then return end
    -- 1 R = one 15-minute standard deviation at entry: the yardstick the entry and exit are set in, so results
    -- in R compare across price levels. With no stop a trade can lose more than 1 R (see "beyond -2R").
    local opts = { risk = sd }
    if p.stop_sd > 0 then opts.stop_loss = ctx:round_tick(math.max(ctx.tick, p.stop_sd * sd)) end
    if side > 0 then ctx:buy(p.qty, opts) else ctx:sell(p.qty, opts) end
    v.held = 0
  end,
}
