"""Generate the candlestick-pattern indicators (scripts/indicators/candles_*.lua).

Usage: python3 tools/gen_candle_indicators.py scripts/indicators

Each file is self-contained: the shared helpers are repeated at the top of every file, because indicator
scripts can't load modules. Edit the helpers here and regenerate rather than editing one file by hand.
"""
import sys
from pathlib import Path

OUT = Path(sys.argv[1])

HELPERS = r'''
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
'''

FILES = {}

FILES["candles_engulfing"] = dict(
    head="""-- Engulfing patterns (Nison, Japanese Candlestick Charting Techniques, ch. 4).
-- Bullish: after a decline, a white real body that wraps around the prior black real body.
-- Bearish: after an advance, a black real body that wraps around the prior white real body.
-- Nison's points of strength (not required here): a small first body and a long second one, and heavy volume
-- on the second candle.""",
    name="Candles: Engulfing",
    trend=10,
    extra="""    { "min_body", 0.5, min = 0, max = 5, step = 0.1, label = "Engulfing body (x avg body)" },""",
    calc="""    for i = 2, bars.last_complete do
      if K.ready(i) and K.body(i) >= p.min_body * K.avg_body[i] and K.body(i) > K.body(i - 1) then
        if K.black(i - 1) and K.white(i) and K.o[i] <= K.c[i - 1] and K.c[i] >= K.o[i - 1] and trend(i - 1, -1) then
          mark(out, bars, p, i, true, i - 1)
        elseif K.white(i - 1) and K.black(i) and K.o[i] >= K.c[i - 1] and K.c[i] <= K.o[i - 1] and trend(i - 1, 1) then
          mark(out, bars, p, i, false, i - 1)
        end
      end
    end""")

FILES["candles_hammer"] = dict(
    head="""-- Hammer and hanging man (Nison ch. 4): a small real body at the top of the range, a lower shadow at least
-- `shadow` times the body, and little or no upper shadow. The colour of the body doesn't matter.
-- After a decline it is a hammer (bullish); after an advance, a hanging man (bearish). Nison stresses that a
-- hanging man needs bearish confirmation: with `confirm` on, it is marked only once the next candle closes
-- below its real body (and a hammer once the next candle closes above its body), so marks appear one bar late.""",
    name="Candles: Hammer & hanging man",
    trend=10,
    extra="""    { "shadow", 2.0, min = 1, max = 10, step = 0.25, label = "Lower shadow (x body)" },
    { "max_upper", 0.1, min = 0, max = 0.5, step = 0.05, label = "Max upper shadow (x range)" },
    { "min_range", 1.0, min = 0, max = 5, step = 0.1, label = "Min range (x avg range)" },
    { "confirm", true, label = "Wait for confirmation" },""",
    calc="""    for i = 2, bars.last_complete - (p.confirm and 1 or 0) do
      if K.ready(i) and K.range(i) > 0 and K.range(i) >= p.min_range * K.avg_range[i]
          and K.lower(i) >= p.shadow * K.body(i) and K.upper(i) <= p.max_upper * K.range(i) then
        if trend(i - 1, -1) and (not p.confirm or K.c[i + 1] > K.top(i)) then
          mark(out, bars, p, i, true)
        elseif trend(i - 1, 1) and (not p.confirm or K.c[i + 1] < K.bot(i)) then
          mark(out, bars, p, i, false)
        end
      end
    end""")

FILES["candles_shooting_star"] = dict(
    head="""-- Shooting star and inverted hammer (Nison ch. 4): a small real body at the bottom of the range, an upper
-- shadow at least `shadow` times the body, and little or no lower shadow.
-- After an advance it is a shooting star (bearish); after a decline, an inverted hammer (bullish), which Nison
-- says needs bullish confirmation. With `confirm` on, a mark waits for the next candle to close beyond the
-- real body (below it for the star, above it for the inverted hammer), so marks appear one bar late.
-- Nison's ideal shooting star also gaps above the prior real body; `gap` asks for that (rare on intraday bars).""",
    name="Candles: Shooting star & inverted hammer",
    trend=10,
    extra="""    { "shadow", 2.0, min = 1, max = 10, step = 0.25, label = "Upper shadow (x body)" },
    { "max_lower", 0.1, min = 0, max = 0.5, step = 0.05, label = "Max lower shadow (x range)" },
    { "min_range", 1.0, min = 0, max = 5, step = 0.1, label = "Min range (x avg range)" },
    { "confirm", true, label = "Wait for confirmation" },
    { "gap", false, label = "Star body gaps above prior body" },""",
    calc="""    for i = 2, bars.last_complete - (p.confirm and 1 or 0) do
      if K.ready(i) and K.range(i) > 0 and K.range(i) >= p.min_range * K.avg_range[i]
          and K.upper(i) >= p.shadow * K.body(i) and K.lower(i) <= p.max_lower * K.range(i) then
        if trend(i - 1, 1) and (not p.gap or K.bot(i) > K.top(i - 1)) and (not p.confirm or K.c[i + 1] < K.bot(i)) then
          mark(out, bars, p, i, false)
        elseif trend(i - 1, -1) and (not p.confirm or K.c[i + 1] > K.top(i)) then
          mark(out, bars, p, i, true)
        end
      end
    end""")

FILES["candles_piercing"] = dict(
    head="""-- Piercing pattern and dark-cloud cover (Nison ch. 4).
-- Piercing (bullish): after a decline, a long black candle, then a white candle that opens below the black
-- candle's close and closes more than `penetration` of the way into its body, but not above its open (that
-- would be an engulfing pattern).
-- Dark-cloud cover (bearish): the mirror image after an advance.
-- Nison's daily-chart version asks for the second candle to open beyond the prior candle's low (high); intraday
-- bars open at the prior close, so that is optional (`gap`).""",
    name="Candles: Piercing & dark cloud",
    trend=10,
    extra="""    { "long_body", 1.2, min = 0, max = 5, step = 0.1, label = "First body (x avg body)" },
    { "penetration", 0.5, min = 0.1, max = 0.99, step = 0.05, label = "Penetration (share of body)" },
    { "gap", false, label = "Open beyond the prior low/high" },""",
    calc="""    for i = 2, bars.last_complete do
      local a = i - 1
      if K.ready(a) and K.body(a) >= p.long_body * K.avg_body[a] then
        if K.black(a) and K.white(i) and trend(a, -1)
            and (p.gap and K.o[i] < K.l[a] or (not p.gap and K.o[i] <= K.c[a]))
            and K.c[i] >= K.c[a] + p.penetration * K.body(a) and K.c[i] < K.o[a] then
          mark(out, bars, p, i, true, a)
        elseif K.white(a) and K.black(i) and trend(a, 1)
            and (p.gap and K.o[i] > K.h[a] or (not p.gap and K.o[i] >= K.c[a]))
            and K.c[i] <= K.c[a] - p.penetration * K.body(a) and K.c[i] > K.o[a] then
          mark(out, bars, p, i, false, a)
        end
      end
    end""")

FILES["candles_harami"] = dict(
    head="""-- Harami and harami cross (Nison ch. 6): a long real body followed by a small one held inside it. The trend
-- has lost momentum. Bullish after a decline (first body black), bearish after an advance (first body white).
-- When the second candle is a doji it is a harami cross, which Nison rates as the stronger signal;
-- `cross_only` shows only those.""",
    name="Candles: Harami",
    trend=10,
    extra="""    { "long_body", 1.2, min = 0, max = 5, step = 0.1, label = "First body (x avg body)" },
    { "small_body", 0.5, min = 0.05, max = 1, step = 0.05, label = "Second body (x first body)" },
    { "doji", 0.1, min = 0, max = 0.3, step = 0.01, label = "Doji: body under (x range)" },
    { "cross_only", false, label = "Harami cross only" },""",
    calc="""    for i = 2, bars.last_complete do
      local a = i - 1
      if K.ready(a) and K.body(a) >= p.long_body * K.avg_body[a] and K.body(i) <= p.small_body * K.body(a)
          and K.top(i) <= K.top(a) and K.bot(i) >= K.bot(a) and not (K.top(i) == K.top(a) and K.bot(i) == K.bot(a)) then
        local cross = K.range(i) > 0 and K.body(i) <= p.doji * K.range(i)
        if cross or not p.cross_only then
          if K.black(a) and trend(a, -1) then mark(out, bars, p, i, true, a)
          elseif K.white(a) and trend(a, 1) then mark(out, bars, p, i, false, a) end
        end
      end
    end""")

FILES["candles_stars"] = dict(
    head="""-- Morning star and evening star, including doji stars (Nison ch. 5).
-- Morning star (bullish): after a decline, a long black candle, then a small-bodied star whose body sits at or
-- below the black candle's close, then a white candle that closes at least `penetration` of the way back into
-- the black candle's body.
-- Evening star (bearish): the mirror image after an advance.
-- Nison's stars gap away from the first body; intraday bars rarely gap, so that is optional (`gap`).""",
    name="Candles: Morning & evening star",
    trend=10,
    extra="""    { "long_body", 1.2, min = 0, max = 5, step = 0.1, label = "First body (x avg body)" },
    { "star_body", 0.5, min = 0.05, max = 1, step = 0.05, label = "Star body (x first body)" },
    { "penetration", 0.5, min = 0.1, max = 1, step = 0.05, label = "Third close into first body" },
    { "gap", false, label = "Star body gaps from first body" },""",
    calc="""    for i = 3, bars.last_complete do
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
    end""")

FILES["candles_doji"] = dict(
    head="""-- Doji at a trend extreme (Nison ch. 8): open and close (almost) equal, so buyers and sellers are in balance.
-- Nison treats a doji after an advance, especially after a long white candle, as a warning of a top; after a
-- decline it matters less and wants confirmation. Bearish marks need an advance into the doji; bullish marks a
-- decline. `kind` limits the shape: long-legged (long shadows both ways), gravestone (open and close at the
-- low) or dragonfly (open and close at the high).""",
    name="Candles: Doji",
    trend=10,
    extra="""    { "doji", 0.1, min = 0, max = 0.3, step = 0.01, label = "Body under (x range)" },
    { "min_range", 1.0, min = 0, max = 5, step = 0.1, label = "Min range (x avg range)" },
    { "kind", "any", options = { "any", "long-legged", "gravestone", "dragonfly" }, label = "Kind" },
    { "after_long", false, label = "Bearish only after a long white" },""",
    calc="""    for i = 2, bars.last_complete do
      local r = K.range(i)
      if K.ready(i) and r > 0 and K.body(i) <= p.doji * r and r >= p.min_range * K.avg_range[i] then
        local up, lo = K.upper(i) / r, K.lower(i) / r
        local ok = p.kind == "any" or (p.kind == "long-legged" and up >= 0.3 and lo >= 0.3)
          or (p.kind == "gravestone" and lo <= 0.1) or (p.kind == "dragonfly" and up <= 0.1)
        if ok then
          if trend(i - 1, 1) and (not p.after_long or (K.white(i - 1) and K.body(i - 1) >= K.avg_body[i])) then
            mark(out, bars, p, i, false)
          elseif trend(i - 1, -1) then
            mark(out, bars, p, i, true)
          end
        end
      end
    end""")

FILES["candles_soldiers_crows"] = dict(
    head="""-- Three white soldiers and three black crows (Nison ch. 6).
-- Soldiers (bullish): three white candles in a row, each closing higher and at or near its high, each opening
-- within the prior candle's real body. Crows (bearish): three black candles, each closing lower and near its
-- low, each opening within the prior body. Nison reads soldiers after a decline or a stable low-price period,
-- and crows after an advance; set `trend` to 0 to see them anywhere.""",
    name="Candles: Soldiers & crows",
    trend=10,
    extra="""    { "min_body", 0.8, min = 0, max = 5, step = 0.1, label = "Each body (x avg body)" },
    { "near_end", 0.25, min = 0, max = 0.5, step = 0.05, label = "Close near extreme (x range)" },""",
    calc="""    for i = 3, bars.last_complete do
      local a = i - 2
      if K.ready(a) then
        local soldiers, crows = true, true
        for j = a, i do
          local r = K.range(j)
          local big = K.body(j) >= p.min_body * K.avg_body[a] and r > 0
          soldiers = soldiers and big and K.white(j) and K.upper(j) <= p.near_end * r
          crows = crows and big and K.black(j) and K.lower(j) <= p.near_end * r
          if j > a then
            soldiers = soldiers and K.c[j] > K.c[j - 1] and K.o[j] >= K.o[j - 1] and K.o[j] <= K.c[j - 1]
            crows = crows and K.c[j] < K.c[j - 1] and K.o[j] <= K.o[j - 1] and K.o[j] >= K.c[j - 1]
          end
        end
        if soldiers and trend(a - 1, -1) then mark(out, bars, p, i, true, a)
        elseif crows and trend(a - 1, 1) then mark(out, bars, p, i, false, a) end
      end
    end""")

FILES["candles_close_beyond"] = dict(
    head="""-- Close beyond the prior candle (not one of Nison's named patterns; related to his engulfing pattern).
-- Bullish: a red candle, then a green candle that closes above the red candle's high.
-- Bearish: a green candle, then a red candle that closes below the green candle's low.
-- Stricter than an engulfing pattern on the close (beyond the whole prior candle, not only its body), but with no
-- condition on the open. No trend filter by default.""",
    name="Candles: Close beyond prior",
    trend=0,
    extra="",
    calc="""    for i = 2, bars.last_complete do
      if K.black(i - 1) and K.white(i) and K.c[i] > K.h[i - 1] and trend(i - 1, -1) then
        mark(out, bars, p, i, true)
      elseif K.white(i - 1) and K.black(i) and K.c[i] < K.l[i - 1] and trend(i - 1, 1) then
        mark(out, bars, p, i, false)
      end
    end""")

TEMPLATE = """{head}
{helpers}
return indicator {{
  name = "{name}",
  overlay = true,
  params = common_params({trend}, {{
{extra}
  }}),
  plots = PLOTS,
  label = function(p) return "{short} (" .. p.bull_colour .. " bullish, " .. p.bear_colour .. " bearish)" end,
  warmup = function(p) return p.trend + p.avg + 5 end,
  calc = function(bars, p, out)
    local K, trend = candles(bars, p.avg), trend_test(bars, p.trend)
{calc}
  end,
}}
"""

for fid, d in FILES.items():
    short = d["name"].split(": ", 1)[1]
    txt = TEMPLATE.format(head=d["head"], helpers=HELPERS.strip("\n"), name=d["name"], trend=d["trend"],
                          extra=d["extra"], short=short, calc=d["calc"])
    (OUT / f"{fid}.lua").write_text(txt)
    print("wrote", OUT / f"{fid}.lua")
