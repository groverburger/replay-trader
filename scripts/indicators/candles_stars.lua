-- Morning star and evening star, including doji stars (Nison ch. 5).
-- Morning star (bullish): after a decline, a long black candle, then a small-bodied star whose body sits at or
-- below the black candle's close, then a white candle that closes at least `penetration` of the way back into
-- the black candle's body.
-- Evening star (bearish): the mirror image after an advance.
-- Nison's stars gap away from the first body; intraday bars rarely gap, so that is optional (`gap`).
-- Shared candle helpers (identical in every "Candles:" indicator).
-- Pattern candles are recoloured (or shaded, or marked) in the colours chosen below. Green and red are left
-- for the chart's own candles and for backtest trades.
local PLOTS = {
  { "blue", style = "markers", color = "#4c9aff" },
  { "purple", style = "markers", color = "#b07cff" },
  { "yellow", style = "markers", color = "#ffd54f" },
  { "white", style = "markers", color = "#e6e6e6" },
  { "pink", style = "markers", color = "#ff66cc" },
  { "tan", style = "markers", color = "#c9a36b" },
}
local COLOURS = { "blue", "purple", "yellow", "white", "pink", "tan" }

local function common_params(trend_default, extra)
  local ps = {
    { "side", "both", options = { "both", "bullish", "bearish" }, label = "Show" },
    { "style", "candle", options = { "candle", "column", "marker" }, label = "Mark as" },
    { "bull_colour", "blue", options = COLOURS, label = "Bullish colour" },
    { "bear_colour", "purple", options = COLOURS, label = "Bearish colour" },
    { "trend", trend_default, min = 0, max = 100, label = "Prior trend (bars, 0 = off)" },
    { "avg", 14, min = 3, max = 100, label = "Average over (bars)" },
  }
  for _, e in ipairs(extra or {}) do ps[#ps + 1] = e end
  return ps
end

-- Per-bar facts. avg_body[i] / avg_range[i] are the means over the `n` bars before bar i.
local function candles(bars, n)
  local o, h, l, c = bars.open, bars.high, bars.low, bars.close
  local K = { o = o, h = h, l = l, c = c, avg_body = {}, avg_range = {} }
  local sb, sr = 0, 0
  for i = 1, bars.n do
    if i > n then K.avg_body[i], K.avg_range[i] = sb / n, sr / n end
    sb, sr = sb + math.abs(c[i] - o[i]), sr + (h[i] - l[i])
    if i > n then sb, sr = sb - math.abs(c[i - n] - o[i - n]), sr - (h[i - n] - l[i - n]) end
  end
  function K.body(i) return math.abs(c[i] - o[i]) end
  function K.range(i) return h[i] - l[i] end
  function K.top(i) return math.max(o[i], c[i]) end
  function K.bot(i) return math.min(o[i], c[i]) end
  function K.upper(i) return h[i] - math.max(o[i], c[i]) end
  function K.lower(i) return math.min(o[i], c[i]) - l[i] end
  function K.white(i) return c[i] > o[i] end
  function K.black(i) return c[i] < o[i] end
  function K.mid(i) return (o[i] + c[i]) / 2 end
  function K.ready(i) return K.avg_body[i] ~= nil and K.avg_body[i] > 0 end
  return K
end

-- Prior trend into bar k: dir = 1 asks for an advance, -1 for a decline. The close of bar k must be on the
-- trend's side of its `len`-bar average and beyond the close `len` bars earlier. len = 0 turns the test off.
local function trend_test(bars, len)
  local c, sma, s = bars.close, {}, 0
  if len > 0 then
    for i = 1, bars.n do
      s = s + c[i]
      if i > len then s = s - c[i - len] end
      if i >= len then sma[i] = s / len end
    end
  end
  return function(k, dir)
    if len == 0 then return true end
    if k - len < 1 or not sma[k] then return false end
    if dir > 0 then return c[k] > sma[k] and c[k] > c[k - len] end
    return c[k] < sma[k] and c[k] < c[k - len]
  end
end

-- Mark a pattern that completes on bar i (and started on bar `first`).
local function mark(out, bars, p, i, bull, first)
  if (bull and p.side == "bearish") or (not bull and p.side == "bullish") then return end
  local plot = bull and p.bull_colour or p.bear_colour
  if p.style == "candle" then
    for j = first or i, i do out:bar_color(j, plot) end
  elseif p.style == "column" then
    for j = first or i, i do out:highlight(j, plot, j == i and 0.2 or 0.1) end
  elseif bull then
    out:marker(i, bars.low[i], "up", plot)
  else
    out:marker(i, bars.high[i], "down", plot)
  end
end
return indicator {
  name = "Candles: Morning & evening star",
  overlay = true,
  params = common_params(10, {
    { "long_body", 1.2, min = 0, max = 5, step = 0.1, label = "First body (x avg body)" },
    { "star_body", 0.5, min = 0.05, max = 1, step = 0.05, label = "Star body (x first body)" },
    { "penetration", 0.5, min = 0.1, max = 1, step = 0.05, label = "Third close into first body" },
    { "gap", false, label = "Star body gaps from first body" },
  }),
  plots = PLOTS,
  label = function(p) return "Morning & evening star (" .. p.bull_colour .. " bullish, " .. p.bear_colour .. " bearish)" end,
  warmup = function(p) return p.trend + p.avg + 5 end,
  calc = function(bars, p, out)
    local K, trend = candles(bars, p.avg), trend_test(bars, p.trend)
    for i = 3, bars.last_complete do
      local a, s = i - 2, i - 1
      if K.ready(a) and K.body(a) >= p.long_body * K.avg_body[a] and K.body(s) <= p.star_body * K.body(a) then
        if K.black(a) and K.white(i) and trend(a, -1)
            and (p.gap and K.top(s) < K.c[a] or (not p.gap and K.bot(s) <= K.c[a]))
            and K.c[i] >= K.c[a] + p.penetration * K.body(a) then
          mark(out, bars, p, i, true, a)
        elseif K.white(a) and K.black(i) and trend(a, 1)
            and (p.gap and K.bot(s) > K.c[a] or (not p.gap and K.top(s) >= K.c[a]))
            and K.c[i] <= K.c[a] - p.penetration * K.body(a) then
          mark(out, bars, p, i, false, a)
        end
      end
    end
  end,
}
