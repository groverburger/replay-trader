-- Chart patterns from swing pivots: which classic patterns the latest swings form, named in the legend and drawn
-- on the chart.
--
-- 1. Swings. Pivots as in "Swing pivots" (a high above the `left` highs before it and at least the `right`
--    highs after it; lows mirrored) over the last `lookback` bars, reduced to a zigzag: alternating highs and
--    lows, keeping the more extreme of two in a row. A pivot shows only once its `right` bars have closed.
-- 2. Patterns, from the most recent swings. "Equal" means within `tol` x ATR(14); "flat" means a line moves
--    less than that over the pattern.
--    Double top / bottom      the last two highs (lows) equal, with a dip (rally) of at least `depth` x ATR
--                             between them; the neckline is that dip's low (rally's high)
--    Triple top / bottom      the last three highs (lows) equal, the same way
--    Head and shoulders       three highs, the middle one above both others by more than `tol` x ATR, the
--    (and inverse)            outer two within 2 x `tol` x ATR of each other; the neckline joins the two lows
--    Lines through the last two highs and the last two lows (each line touched twice):
--      ascending triangle     flat top, rising bottom          descending triangle  falling top, flat bottom
--      symmetrical triangle   falling top, rising bottom       rectangle            both flat
--      rising wedge           both rising, converging          falling wedge        both falling, converging
--      rising channel         both rising, parallel            falling channel      both falling, parallel
--      broadening             rising top, falling bottom
--      Line patterns also need every bar between the first and last touch to stay within `tol` x ATR of the
--      lines, so the lines are the range's real edges.
-- 3. Status, from the last closed bar. A pattern is "forming" until a close breaks its neckline or one of its
--    lines; then it reads "broke up/down n bars ago", with the measured-move target (the pattern's height
--    projected from the break), and it is dropped `recent` bars after the break. A double/triple top or head and
--    shoulders also drops when price closes above its highs (bottoms mirrored).
--
-- Each pattern found gets a legend line whose swatch is the colour of its lines on the chart: yellow for the two
-- edges of a triangle, wedge, channel, rectangle or broadening pattern; cyan for a neckline (orange for a second
-- one). The line says which way the pattern usually breaks (a textbook tendency, not tested odds), its status and
-- the levels to watch. The swing points a pattern uses are marked in its colour, targets are short white levels,
-- and the grey zigzag joins the swings everything is built from.
return indicator {
  name = "Chart patterns",
  overlay = true,
  params = {
    { "left", 5, min = 1, max = 50, label = "Pivot left" },
    { "right", 5, min = 1, max = 50, label = "Pivot right" },
    { "lookback", 150, min = 30, max = 2000, label = "Look back (bars)" },
    { "tol", 0.5, min = 0.05, max = 3, step = 0.05, label = "Equal within (x ATR)" },
    { "depth", 2.0, min = 0.25, max = 10, step = 0.25, label = "Min height (x ATR)" },
    { "recent", 10, min = 0, max = 200, label = "Keep after a break (bars)" },
    { "zigzag", true, label = "Show zigzag" },
  },
  label = function(p) return string.format("Chart patterns %d/%d", p.left, p.right) end,
  warmup = function(p) return p.lookback + 30 end,
  plots = {
    { "zigzag", color = "#9aa0a6", alpha = 0.45, width = 1.0 },
    { "upper", color = "#ffd24d", width = 1.4 },
    { "lower", color = "#ffd24d", width = 1.4 },
    { "neckline", color = "#4dd0e1", width = 1.4 },
    { "neckline 2", color = "#ff9f43", width = 1.4 },
    { "target", style = "markers", color = "#e6e6e6" },
  },
  calc = function(bars, p, out)
    local h, l, c, n, last = bars.high, bars.low, bars.close, bars.n, bars.last_complete
    local first = math.max(1, last - p.lookback + 1)
    if last - first < p.left + p.right + 10 then return end

    -- ATR(14) at the last closed bar (from a little before the window)
    local atr, a = ta.atr(14), nil
    for i = math.max(1, first - 60), last do a = atr:update(h[i], l[i], c[i]) end
    if not a or a <= 0 then return end
    local tol, depth = p.tol * a, p.depth * a
    local function fmt(x) return string.format("%.2f", x) end

    -- 1. zigzag of confirmed pivots in the window
    local Z = {}
    local function push(i, price, hi)
      local z = Z[#Z]
      if z and z.hi == hi then
        if (hi and price > z.p) or (not hi and price < z.p) then z.i, z.p = i, price end
      else
        Z[#Z + 1] = { i = i, p = price, hi = hi }
      end
    end
    for i = math.max(first, 1 + p.left), last - p.right do
      local ph, pl = true, true
      for k = i - p.left, i - 1 do
        if h[k] >= h[i] then ph = false end
        if l[k] <= l[i] then pl = false end
      end
      for k = i + 1, i + p.right do
        if h[k] > h[i] then ph = false end
        if l[k] < l[i] then pl = false end
      end
      if ph and pl then  -- an outside bar that is both: keep the zigzag alternating
        if Z[#Z] and Z[#Z].hi then push(i, l[i], false); push(i, h[i], true)
        else push(i, h[i], true); push(i, l[i], false) end
      elseif ph then push(i, h[i], true)
      elseif pl then push(i, l[i], false) end
    end
    if p.zigzag then
      for k = 2, #Z do
        local z0, z1 = Z[k - 1], Z[k]
        for i = z0.i, z1.i do out.zigzag[i] = z0.p + (z1.p - z0.p) * (i - z0.i) / math.max(1, z1.i - z0.i) end
      end
    end
    if #Z < 3 then return out:note("not enough swings yet", "zigzag") end

    -- the last m highs or lows, oldest first, with the zigzag points between them
    local function tail(hi, m)
      local r = {}
      for k = #Z, 1, -1 do
        if Z[k].hi == hi then table.insert(r, 1, Z[k]); if #r == m then break end end
      end
      return #r == m and r or nil
    end
    local function between(z0, z1)  -- the zigzag point between two same-side swings
      for k = 1, #Z do if Z[k].i > z0.i and Z[k].i < z1.i then return Z[k] end end
    end
    -- first close after bar `from` beyond a level (a function of the bar index): returns its index or nil
    local function first_close(from, beyond)
      for i = from + 1, last do if beyond(i) then return i end end
    end

    local found = {}
    local function report(name, bias, status, pts, target, broke)  -- the record, or nil once stale
      if broke and last - broke > p.recent then return nil end
      local f = { name = name, bias = bias, status = status, pts = pts, target = target, broke = broke,
                  dir = broke and status:match("broke (%a+)") }
      found[#found + 1] = f
      return f
    end
    local function status_of(broke, dir, target)
      if not broke then return "forming" end
      return string.format("broke %s %d bar%s ago, target %s", dir, last - broke, last - broke == 1 and "" or "s",
                           fmt(target))
    end

    -- 2a. head and shoulders (tops) / inverse (bottoms)
    local hs_seen = {}
    for _, top in ipairs({ true, false }) do
      local s = tail(top, 3)
      if s then
        local A, H, C = s[1], s[2], s[3]
        local La, Lb = between(A, H), between(H, C)
        local sgn = top and 1 or -1
        -- the head beyond both shoulders (above for tops, below for bottoms), the shoulders about level
        local head_out = top and H.p - math.max(A.p, C.p) or math.min(A.p, C.p) - H.p
        if La and Lb and head_out > tol and math.abs(A.p - C.p) <= 2 * tol then
          local slope = (Lb.p - La.p) / (Lb.i - La.i)
          local function neck(i) return La.p + slope * (i - La.i) end
          local height = sgn * (H.p - neck(H.i))
          local failed = first_close(C.i, function(i) return sgn * (c[i] - H.p) > 0 end)
          if height >= depth and not failed then
            local broke = first_close(C.i, function(i) return sgn * (c[i] - neck(i)) < 0 end)
            local target = broke and neck(broke) - sgn * height
            local f = report(top and "Head and shoulders" or "Inverse head and shoulders", top and "bearish" or "bullish",
                             status_of(broke, top and "down" or "up", target), { A, La, H, Lb, C }, target, broke)
            if f then f.neck = { from = A.i, f = neck } end
            hs_seen[top] = true
          end
        end
      end
    end

    -- 2b. triple / double tops and bottoms (not when the same swings make a head and shoulders). Two equal highs
    -- and two equal lows in a row make both a top and a bottom: that is a range, so only the one whose last
    -- swing is newer (the one still playing out) is kept.
    local tb = {}
    for _, top in ipairs({ true, false }) do
      local sgn = top and 1 or -1
      local done = hs_seen[top]
      for _, m in ipairs({ 3, 2 }) do
        local s = not done and tail(top, m)
        if s then
          local hi, lo = -math.huge, math.huge
          for _, z in ipairs(s) do hi, lo = math.max(hi, z.p), math.min(lo, z.p) end
          if hi - lo <= tol then
            local mids = {}
            local neckp = nil
            for k = 2, m do
              local b = between(s[k - 1], s[k])
              if not b then neckp = nil; break end
              mids[#mids + 1] = b
              neckp = neckp and (top and math.min(neckp, b.p) or math.max(neckp, b.p)) or b.p
            end
            local extreme = top and hi or lo
            if neckp and sgn * (extreme - neckp) >= depth then
              local L = s[m]
              local failed = first_close(L.i, function(i) return sgn * (c[i] - extreme) > tol end)
              if not failed then
                local broke = first_close(L.i, function(i) return sgn * (c[i] - neckp) < 0 end)
                local height = sgn * (extreme - neckp)
                local target = broke and neckp - sgn * height
                local name = (m == 3 and "Triple " or "Double ") .. (top and "top" or "bottom")
                local pts = {}
                for k = 1, m do pts[#pts + 1] = s[k]; if mids[k] then pts[#pts + 1] = mids[k] end end
                local f = report(name, top and "bearish" or "bullish", status_of(broke, top and "down" or "up", target),
                                 pts, target, broke)
                if f then
                  f.neck = { from = s[1].i, f = function() return neckp end }
                  tb[top] = { f = f, at = L.i }
                end
                done = true
              end
            end
          end
        end
      end
    end

    if tb[true] and tb[false] then
      local older = tb[true].at < tb[false].at and tb[true].f or tb[false].f
      for k = #found, 1, -1 do if found[k] == older then table.remove(found, k) end end
    end

    -- 2c. line patterns through the last two highs and the last two lows
    local U, D = tail(true, 2), tail(false, 2)
    local tail4 = #Z >= 4 and math.min(Z[#Z].i, Z[#Z - 1].i, Z[#Z - 2].i, Z[#Z - 3].i) or nil
    if U and D and tail4 and U[1].i >= tail4 and D[1].i >= tail4 then
      local su, sl = (U[2].p - U[1].p) / (U[2].i - U[1].i), (D[2].p - D[1].p) / (D[2].i - D[1].i)
      local function up(i) return U[1].p + su * (i - U[1].i) end
      local function dn(i) return D[1].p + sl * (i - D[1].i) end
      local s0 = math.min(U[1].i, D[1].i)
      local s1 = math.max(U[2].i, D[2].i)
      local span = last - s0
      local du, dl = su * span, sl * span
      local w0, w1 = up(s0) - dn(s0), up(last) - dn(last)
      local inside = w0 > 0 and w1 > 0
      for i = s0, s1 do
        if h[i] > up(i) + tol or l[i] < dn(i) - tol then inside = false; break end
      end
      if inside and w0 >= depth * 0.5 then
        local flat_u, flat_l = math.abs(du) <= tol, math.abs(dl) <= tol
        local conv, para, wide = w1 < 0.8 * w0, math.abs(w1 - w0) <= math.max(tol, 0.2 * w0), w1 > 1.2 * w0
        local name, bias
        if flat_u and flat_l then name, bias = "Rectangle", "neutral"
        elseif flat_u and dl > 0 and conv then name, bias = "Ascending triangle", "bullish"
        elseif flat_l and du < 0 and conv then name, bias = "Descending triangle", "bearish"
        elseif du < 0 and dl > 0 and conv then name, bias = "Symmetrical triangle", "neutral"
        elseif du > 0 and dl > 0 and conv then name, bias = "Rising wedge", "bearish"
        elseif du < 0 and dl < 0 and conv then name, bias = "Falling wedge", "bullish"
        elseif du > 0 and dl > 0 and para then name, bias = "Rising channel", "neutral"
        elseif du < 0 and dl < 0 and para then name, bias = "Falling channel", "neutral"
        elseif du > 0 and dl < 0 and wide then name, bias = "Broadening", "neutral" end
        if name then
          local bu = first_close(s1, function(i) return c[i] > up(i) end)
          local bd = first_close(s1, function(i) return c[i] < dn(i) end)
          local broke, dir = bu, "up"
          if bd and (not bu or bd < bu) then broke, dir = bd, "down" end
          local target = broke and (dir == "up" and c[broke] + w0 or c[broke] - w0)
          local f = report(name, bias, status_of(broke, dir, target), { U[1], U[2], D[1], D[2] }, target, broke)
          if f then f.lines = { from = s0, up = up, dn = dn } end
        end
      end
    end

    -- 3. draw and name what was found: each legend line's swatch is the colour of that pattern's lines
    local function px(x) return string.format("%.2f", x) end
    local TEND = { bullish = "usually breaks up", bearish = "usually breaks down", neutral = "breaks either way" }
    local necks, drew_lines = 0, false
    for _, f in ipairs(found) do
      local plot, levels
      if f.neck and necks < 2 then
        necks = necks + 1
        plot = necks == 1 and "neckline" or "neckline 2"
        for i = f.neck.from, n do out[plot][i] = f.neck.f(i) end
        levels = "neckline " .. px(f.neck.f(last))
      elseif f.lines and not drew_lines then
        drew_lines, plot = true, "upper"
        for i = f.lines.from, n do out.upper[i], out.lower[i] = f.lines.up(i), f.lines.dn(i) end
        levels = "edges " .. px(f.lines.up(last)) .. " / " .. px(f.lines.dn(last))
      end
      if plot then
        for _, z in ipairs(f.pts) do out:marker(z.i, z.p, z.hi and "down" or "up", plot) end
        local text = f.name .. " (" .. TEND[f.bias] .. "): "
        if f.broke then
          text = text .. string.format("broke %s %d bar%s ago, target %s (white)", f.dir, last - f.broke,
                                       last - f.broke == 1 and "" or "s", px(f.target))
          out:segment(math.max(1, n - 12), n, f.target, "target", 0.8)
        else
          text = text .. "forming, " .. levels
        end
        out:note(text, plot)
      end
    end
    if #found == 0 then out:note("no clear pattern", "zigzag") end
    if p.zigzag then out:note("grey line: the swings the patterns are built from", "zigzag") end
  end,
}
