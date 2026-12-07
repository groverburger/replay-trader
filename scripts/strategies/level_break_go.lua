-- Level break-and-go (1m): buy the break of a level made by a large swing, out of a quiet half hour; 1:1 bracket in σ.
--
-- σ: RMS of 1-minute close-to-close moves over the last 60 minutes (continuous prices; the first minute of each
--    Globex session counts as no move), floored at 0.2 bp of price.
-- Levels (rebuilt each Globex session from 18:00):
--   swing points from a 6σ zigzag (a high is confirmed when price falls 6σ below it, σ at the confirming bar);
--   a new swing point within 1.5σ of a live level joins it (the zone widens, one more touch, the old one retires).
--   Swing size = the leg that ended at the level's newest point, in σ at its confirmation.
-- A level is armed once a close is outside its zone; it breaks on the first bar trading beyond the far edge.
--   Only the first break of each level counts, traded or not.
-- Setup: swing size >= `min_swing` σ (top third: 12.5) and the 30 minutes before the break span <= `max_range` σ
--   (bottom third: 7.0). One stop order is kept working, 1 tick beyond the nearest qualifying level's far edge.
-- Exit: target `target_sd` σ beyond the edge; stop `trail_sd` σ back from the best price since entry (a trailing
--   stop: the study's pullback rule); time stop `max_hold` minutes; flat by `flat`.
-- 1 R = trail_sd σ at entry (opts.risk), so a full stop-out is about -1 R.
--
-- Research (NQ 2010-26, real NQ against coin-flip NQ with the same volatility; NQ_levels_24h.xlsx):
--   breaks in this corner fail (< 1σ before a 3σ pullback) 16.8% of the time against 21.0% for coin-flip, and
--   run 3σ+ 46.5% against 42.9%. Holds overnight and in regular hours. No extra 6σ runs, no next-hour drift.
--   The parameters were set in the study before any backtest; the filters were picked after seeing the data.
--   Overnight 3σ is only ~10 points, so costs take a large share of R: see `min_sigma`.
return strategy {
  name = "Level break-and-go (1m)",
  description = "Stop entry through large-swing levels after a quiet half hour; 3σ target, 3σ trailing stop.",
  timeframe = 1,
  warmup_days = 1,
  params = {
    { "swing_sd", 6.0, min = 2, max = 20, step = 0.5, label = "Swing reversal (σ)" },
    { "cluster_sd", 1.5, min = 0, max = 5, step = 0.25, label = "Cluster join width (σ)" },
    { "min_swing", 12.5, min = 0, max = 50, step = 0.5, label = "Min swing size (σ)" },
    { "max_range", 7.0, min = 1, max = 50, step = 0.5, label = "Max 30-min range before (σ)" },
    { "target_sd", 3.0, min = 0, max = 20, step = 0.25, label = "Target beyond edge (σ, 0 = none)" },
    { "trail_sd", 3.0, min = 0.5, max = 20, step = 0.25, label = "Trailing stop (σ from best)" },
    { "max_hold", 45, min = 1, max = 600, label = "Time stop (min)" },
    { "min_sigma", 0.0, min = 0, max = 50, step = 0.25, label = "Min σ at entry (pt, 0 = any)" },
    { "hours", "all", options = { "all", "overnight", "rth" }, label = "Trade during" },
    { "last_entry", 1530, min = 0, max = 1559, label = "No entries from (hhmm) to 18:00" },
    { "flat", 1555, min = 0, max = 1559, label = "Flat by (hhmm)" },
    { "qty", 1, min = 1, max = 50 },
  },
  plots = {
    { "level up", style = "step", hold = false, color = "#2F6DB5" },
    { "level down", style = "step", hold = false, color = "#E07B28" },
    { "trail", style = "step", hold = false, color = "#9e9e9e" },
  },

  init = function(ctx, p)
    ctx.vars = { r2 = {}, r2i = 0, r2sum = 0, r2n = 0, prevc = nil }
  end,

  on_day = function(ctx, p)
    local v = ctx.vars
    v.n = -1; v.prevc = nil                       -- bar index within the session; first move of the session = 0
    v.hh, v.ll = {}, {}                           -- session highs/lows by index (for the 30-minute range)
    v.levels = {}
    v.zz = { d = 0 }                              -- zigzag state
    v.lastpx = nil                                -- last confirmed swing price
    v.entry = nil                                 -- working entry order: { id, lvl }
    v.trade = nil                                 -- open trade state
  end,

  on_bar = function(ctx, p, bar)
    local v = ctx.vars
    v.n = v.n + 1
    local n, H, L, C = v.n, bar.high, bar.low, bar.close
    local c = C - (bar.adj or 0)
    -- σ: RMS of the last 60 one-minute moves (min 20)
    local r = v.prevc and (c - v.prevc) or 0
    v.prevc = c
    v.r2i = v.r2i % 60 + 1
    local old = v.r2[v.r2i]
    if old then v.r2sum = v.r2sum - old else v.r2n = v.r2n + 1 end
    v.r2[v.r2i] = r * r; v.r2sum = v.r2sum + r * r
    local floor = 0.2e-4 * C
    local sig = v.r2n >= 20 and math.sqrt(math.max(v.r2sum, 0) / v.r2n) or nil
    local s = math.max(sig or floor, floor)
    v.hh[n], v.ll[n] = H, L

    -- ---- zigzag (6σ) and clusters
    local z = v.zz
    local function confirm(px, ty)
      local prom = v.lastpx and math.abs(px - v.lastpx) / s or nil
      v.lastpx = px
      local tol, best, bd = p.cluster_sd * s, nil, math.huge
      for _, lv in ipairs(v.levels) do
        if lv.alive and px >= lv.lo - tol and px <= lv.hi + tol then
          local dd = math.abs(px - lv.cen)
          if dd < bd then best, bd = lv, dd end
        end
      end
      local nl = { lo = px, hi = px, sum = px, tch = 1, alive = true, av = n + 1, side = 0, done = false, prom = prom }
      if best then
        best.alive = false
        nl.lo, nl.hi = math.min(best.lo, px), math.max(best.hi, px)
        nl.sum, nl.tch = best.sum + px, best.tch + 1
      end
      nl.cen = nl.sum / nl.tch
      v.levels[#v.levels + 1] = nl
    end
    if n == 0 then
      z.hm, z.hi, z.lm, z.li = H, 0, L, 0
    else
      local thr = p.swing_sd * s
      if z.d >= 0 and H > z.hm then z.hm, z.hi = H, n end
      if z.d <= 0 and L < z.lm then z.lm, z.li = L, n end
      if z.d == 0 then
        if z.hm - L >= thr and z.hi < n then confirm(z.hm, 1); z.d = -1; z.lm, z.li = L, n
        elseif H - z.lm >= thr and z.li < n then confirm(z.lm, -1); z.d = 1; z.hm, z.hi = H, n end
      elseif z.d == 1 then
        if z.hi < n and z.hm - L >= thr then confirm(z.hm, 1); z.d = -1; z.lm, z.li = L, n end
      else
        if z.li < n and H - z.lm >= thr then confirm(z.lm, -1); z.d = 1; z.hm, z.hi = H, n end
      end
    end

    -- ---- arm levels (first close outside the zone) and consume breaks (first bar beyond the far edge)
    for _, lv in ipairs(v.levels) do
      if lv.alive and not lv.done and n >= lv.av then
        if lv.side == 0 then
          if C < lv.lo then lv.side = 1 elseif C > lv.hi then lv.side = -1 end
          lv.armed_at = n                               -- the break can come from the next bar on
        elseif n > lv.armed_at then
          if (lv.side == 1 and H > lv.hi) or (lv.side == -1 and L < lv.lo) then lv.done = true end
        end
      end
    end

    -- ---- manage an open trade
    local pos = ctx:position()
    if v.entry and pos ~= 0 then                                -- the entry filled during this minute
      local sgn = pos > 0 and 1 or -1
      v.trade = { sgn = sgn, best = sgn > 0 and H or L, sd = v.entry.sd, held = 0 }
    end
    v.entry = nil                                               -- an unfilled entry is re-placed below
    if pos == 0 then v.trade = nil end
    local hhmm = time.hhmm(bar.time + 1)
    local eod = hhmm >= p.flat and hhmm < 1800
    if v.trade then
      local t = v.trade
      t.held = t.held + 1
      if t.sgn > 0 then t.best = math.max(t.best, H) else t.best = math.min(t.best, L) end
      if not ctx:market_open_next() then
        ctx:cancel_all(); if pos > 0 then ctx:sell(pos, { fill = "close" }) else ctx:buy(-pos, { fill = "close" }) end
        return
      end
      if t.held >= p.max_hold or eod then ctx:flatten(); return end
      local st = ctx:stop_order()
      if st then
        local want, cur = ctx:round_tick(t.best - t.sgn * p.trail_sd * t.sd), st.price
        if (want - cur) * t.sgn > 0 then ctx:modify(st.id, want); cur = want end
        ctx:plot("trail", cur)
      end
      return
    end

    -- ---- flat: keep one stop entry working at the nearest qualifying level
    local cand, cd = nil, math.huge
    local ok_time = ctx:market_open_next() and not eod and not (hhmm >= p.last_entry and hhmm < 1800)
    local rth = time.is_rth(bar.time)
    if p.hours == "overnight" and rth then ok_time = false end
    if p.hours == "rth" and not rth then ok_time = false end
    if ok_time and sig and n >= 30 and (p.min_sigma <= 0 or s >= p.min_sigma) then
      local mx, mn = -math.huge, math.huge
      for k = n - 29, n do mx = math.max(mx, v.hh[k]); mn = math.min(mn, v.ll[k]) end
      if (mx - mn) / s <= p.max_range then
        for _, lv in ipairs(v.levels) do
          if lv.alive and not lv.done and lv.side ~= 0 and lv.prom and lv.prom >= p.min_swing then
            local edge = lv.side == 1 and lv.hi or lv.lo
            local dist = (edge - C) * lv.side
            if dist >= 0 and dist < cd then cand, cd = lv, dist end
          end
        end
      end
    end
    -- the entry is cancelled and re-placed every minute, so its bracket uses the current σ
    for _, o in ipairs(ctx:orders()) do if not o.protective then ctx:cancel(o.id) end end
    if cand then
      local sgn = cand.side
      local edge = sgn > 0 and cand.hi or cand.lo
      local px = ctx:round_tick(edge + sgn * ctx.tick)
      if (px - C) * sgn > 0 then                                  -- still a stop order (price has not gone through)
        local tgt = p.target_sd > 0 and math.max(ctx.tick, ctx:round_tick((edge + sgn * p.target_sd * s - px) * sgn)) or nil
        local opts = { stop = px, stop_loss = math.max(ctx.tick, ctx:round_tick(p.trail_sd * s)), take_profit = tgt,
                       risk = p.trail_sd * s }
        local id = sgn > 0 and ctx:buy(p.qty, opts) or ctx:sell(p.qty, opts)
        if id then v.entry = { id = id, sd = s } end
        ctx:plot(sgn > 0 and "level up" or "level down", edge)
      end
    end
  end,
}
