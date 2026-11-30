-- RSI divergence at swing pivots. Swings are the "Swing pivots" indicator's (bar i is a pivot high if its high is
-- above the `left` highs before it and at least the `right` highs after it; lows mirrored), so a divergence
-- appears only once the second swing's right-hand bars have closed.
-- For each pair of consecutive swing highs (and, separately, consecutive swing lows) at most `max_gap` bars apart:
--   bearish   the later high is higher in price but its RSI is lower
--   bullish   the later low is lower in price but its RSI is higher
--   hidden (optional) the reverse: a lower high with a higher RSI (hidden bearish), a higher low with a lower RSI
--             (hidden bullish); usually read as the trend continuing rather than turning
-- RSI is taken at the swing bars themselves. `min_diff` asks for an RSI gap of at least that many points.
-- The pane shows the RSI, a line joining the two swings' RSI values for each divergence, and a triangle at the
-- second swing. The legend lists the divergences confirmed in the last `recent` bars.
return indicator {
  name = "RSI divergence",
  overlay = false,
  range = { 0, 100 },
  levels = { 30, 70 },
  params = {
    { "period", 14, min = 2, max = 100, label = "RSI period" },
    { "left", 5, min = 1, max = 50, label = "Pivot bars left" },
    { "right", 5, min = 1, max = 50, label = "Pivot bars right" },
    { "min_gap", 5, min = 1, max = 200, label = "Min bars between swings" },
    { "max_gap", 60, min = 2, max = 500, label = "Max bars between swings" },
    { "min_diff", 0, min = 0, max = 30, step = 0.5, label = "Min RSI difference" },
    { "hidden", false, label = "Hidden divergences" },
    { "recent", 20, min = 1, max = 500, label = "List if confirmed within (bars)" },
  },
  label = function(p)
    return string.format("RSI divergence %d, pivots %d/%d", p.period, p.left, p.right)
  end,
  warmup = function(p) return 4 * p.period + p.max_gap + p.left + p.right + 10 end,
  plots = {
    { "RSI", color = "#b0b4ba", width = 1.2 },
    { "bearish", color = "#ef5350", width = 2.0 },
    { "bullish", color = "#26a69a", width = 2.0 },
    { "hidden bearish", color = "#ef5350", alpha = 0.45, width = 1.4 },
    { "hidden bullish", color = "#26a69a", alpha = 0.45, width = 1.4 },
  },
  calc = function(bars, p, out)
    local h, l, n, left, right = bars.high, bars.low, bars.n, p.left, p.right
    local rsi, r = ta.rsi(p.period), {}
    for i = 1, n do
      r[i] = rsi:update(bars.close[i])
      out.RSI[i] = r[i]
    end

    local found = {}
    local function line(plot, i0, i1)
      local a, b = r[i0], r[i1]
      for i = i0, i1 do out[plot][i] = a + (b - a) * (i - i0) / (i1 - i0) end
    end
    -- compare a new swing with the previous one on the same side
    local function check(prev, i, high)
      if not prev or not r[prev] or not r[i] then return end
      local gap = i - prev
      if gap < p.min_gap or gap > p.max_gap then return end
      local p0, p1 = high and h[prev] or l[prev], high and h[i] or l[i]
      local d = r[i] - r[prev]
      local kind
      if high then
        if p1 > p0 and d <= -p.min_diff and d < 0 then kind = "bearish"
        elseif p.hidden and p1 < p0 and d >= p.min_diff and d > 0 then kind = "hidden bearish" end
      else
        if p1 < p0 and d >= p.min_diff and d > 0 then kind = "bullish"
        elseif p.hidden and p1 > p0 and d <= -p.min_diff and d < 0 then kind = "hidden bullish" end
      end
      if not kind then return end
      line(kind, prev, i)
      out:marker(i, r[i], high and "down" or "up", kind)
      found[#found + 1] = { kind = kind, i0 = prev, i1 = i, p0 = p0, p1 = p1, r0 = r[prev], r1 = r[i], high = high }
    end

    local last_high, last_low
    local first, last = 1 + left, bars.last_complete - right
    for i = first, last do
      local hi, li = h[i], l[i]
      local ph, pl = true, true
      for k = i - left, i - 1 do if h[k] >= hi then ph = false; break end end
      if ph then for k = i + 1, i + right do if h[k] > hi then ph = false; break end end end
      for k = i - left, i - 1 do if l[k] <= li then pl = false; break end end
      if pl then for k = i + 1, i + right do if l[k] < li then pl = false; break end end end
      if ph then check(last_high, i, true); last_high = i end
      if pl then check(last_low, i, false); last_low = i end
    end

    -- legend: divergences confirmed (second swing + right bars closed) within the last `recent` bars
    local listed = 0
    for k = #found, 1, -1 do
      local f = found[k]
      local ago = bars.last_complete - (f.i1 + right)
      if ago > p.recent then break end
      local what = f.high and (f.p1 > f.p0 and "higher high" or "lower high") or (f.p1 < f.p0 and "lower low" or "higher low")
      local name = f.kind:sub(1, 1):upper() .. f.kind:sub(2)
      out:note(string.format("%s: %s %.2f -> %.2f, RSI %.1f -> %.1f, confirmed %s", name, what, f.p0, f.p1,
        f.r0, f.r1, ago == 0 and "this bar" or (ago .. (ago == 1 and " bar ago" or " bars ago"))), f.kind)
      listed = listed + 1
      if listed >= 4 then break end
    end
    if listed == 0 then out:note("no divergence in the last " .. p.recent .. " bars", "RSI") end
  end,
}
