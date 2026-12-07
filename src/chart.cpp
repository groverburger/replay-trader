// Chart drawing and interaction: panes, axes, candles, indicators, trading overlays, hover tooltip, pan and
// zoom, order placement and dragging, drawn with ImGui draw lists. Coordinates are interface units relative to
// the chart's top-left corner; L.s is the interface scale and L.hair one device pixel.

#include "chart.h"
#include "datafeed.h"
#include "indworker.h"

#include <algorithm>
#include <cfloat>
#include <climits>
#include <map>
#include <memory>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "app.h"
#include "script.h"
#include "ui.h"

namespace {

ImFont* g_font = nullptr;        // axis labels, legend, tags (nullptr: the UI font)
ImFont* g_font_title = nullptr;  // the "NQ 5m" title

struct Box {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool in(float x, float y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
    float w() const { return x1 - x0; }
    float h() const { return y1 - y0; }
};

Rgba style_color(ImGuiCol c) {
    ImVec4 v = ImGui::GetStyleColorVec4(c);
    return {v.x, v.y, v.z, v.w};
}

ImU32 u32(Rgba c) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a)); }

const float kFont = 11.0f;

ImFont* font_for(float size) {
    ImFont* f = size > kFont * ui_scale() * 1.05f && g_font_title ? g_font_title : g_font;
    return f ? f : ImGui::GetFont();
}

// ---------------------------------------------------------------- drawing helpers over an ImDrawList
struct Painter {
    ImDrawList* dl;
    float ox, oy;  // chart origin on screen

    // Filled rectangle with its edges on device pixels (candles keep their width while the chart pans).
    void fill(float x, float y, float w, float h, Rgba c) const {
        float x0 = snap(ox + x), y0 = snap(oy + y), x1 = snap(ox + x + w), y1 = snap(oy + y + h);
        float px = 1.0f / px_scale();
        if (x1 <= x0) x1 = x0 + px;
        if (y1 <= y0) y1 = y0 + px;
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), u32(c));
    }
    // Rectangle clipped to `b`.
    void rect(float x0, float y0, float x1, float y1, Rgba c, const Box& b) const {
        if (x0 > x1) std::swap(x0, x1);
        if (y0 > y1) std::swap(y0, y1);
        x0 = std::max(x0, b.x0), x1 = std::min(x1, b.x1), y0 = std::max(y0, b.y0), y1 = std::min(y1, b.y1);
        if (x1 > x0 && y1 > y0) fill(x0, y0, x1 - x0, y1 - y0, c);
    }
    // Line of width w clipped to `b` (Liang-Barsky). Horizontal and vertical lines are pixel-aligned rectangles.
    void line(float x0, float y0, float x1, float y1, float w, Rgba c, const Box& b) const {
        float t0 = 0, t1 = 1, dx = x1 - x0, dy = y1 - y0;
        auto edge = [&](float p, float q) {
            if (p == 0) return q >= 0;
            float t = q / p;
            if (p < 0) {
                if (t > t1) return false;
                t0 = std::max(t0, t);
            } else {
                if (t < t0) return false;
                t1 = std::min(t1, t);
            }
            return true;
        };
        if (!edge(-dx, x0 - b.x0) || !edge(dx, b.x1 - x0) || !edge(-dy, y0 - b.y0) || !edge(dy, b.y1 - y0)) return;
        float ax = x0 + t0 * dx, ay = y0 + t0 * dy, bx = x0 + t1 * dx, by = y0 + t1 * dy;
        if (ay == by || ax == bx) {
            float px = 1.0f / px_scale(), half = std::max(w, px) / 2;
            if (ay == by) {
                float y = snap(oy + ay - half);
                dl->AddRectFilled(ImVec2(snap(ox + std::min(ax, bx)), y), ImVec2(snap(ox + std::max(ax, bx)), y + std::max(snap(2 * half), px)), u32(c));
            } else {
                float x = snap(ox + ax - half);
                dl->AddRectFilled(ImVec2(x, snap(oy + std::min(ay, by))), ImVec2(x + std::max(snap(2 * half), px), snap(oy + std::max(ay, by))), u32(c));
            }
            return;
        }
        dl->AddLine(ImVec2(ox + ax, oy + ay), ImVec2(ox + bx, oy + by), u32(c), w);
    }
    // Polyline through points (local units), clipped to `b`.
    void polyline(const std::vector<ImVec2>& pts, float w, Rgba c, const Box& b) const {
        if (pts.size() < 2) return;
        std::vector<ImVec2> v(pts.size());
        for (size_t k = 0; k < pts.size(); ++k) v[k] = ImVec2(ox + pts[k].x, oy + pts[k].y);
        dl->PushClipRect(ImVec2(ox + b.x0, oy + b.y0), ImVec2(ox + b.x1, oy + b.y1), true);
        dl->AddPolyline(v.data(), static_cast<int>(v.size()), u32(c), ImDrawFlags_None, w);
        dl->PopClipRect();
    }
    void dashed_v(float x, float y0, float y1, Rgba c, const Box& b, float dash, float gap) const {
        for (float y = y0; y < y1; y += dash + gap) line(x, y, x, std::min(y + dash, y1), hair(), c, b);
    }
    void dashed_h(float y, float x0, float x1, Rgba c, const Box& b, float dash, float gap) const {
        for (float x = x0; x < x1; x += dash + gap) line(x, y, std::min(x + dash, x1), y, hair(), c, b);
    }
    static float hair() { return 1.0f / px_scale(); }
    void tri(float ax, float ay, float bx, float by, float cx, float cy, Rgba c) const {
        dl->AddTriangleFilled(ImVec2(ox + ax, oy + ay), ImVec2(ox + bx, oy + by), ImVec2(ox + cx, oy + cy), u32(c));
    }
    void round_rect(float x, float y, float w, float h, float rad, Rgba c) const {
        dl->AddRectFilled(ImVec2(snap(ox + x), snap(oy + y)), ImVec2(snap(ox + x + w), snap(oy + y + h)), u32(c), rad);
    }
    // `y` is the text's vertical centre.
    void text(float x, float y, const std::string& s, float size, Rgba c) const {
        if (s.empty()) return;
        dl->AddText(font_for(size), size, ImVec2(snap(ox + x), snap(oy + y - size * 0.55f)), u32(c), s.c_str(), s.c_str() + s.size());
    }
    // Quads (the band fills): four corners each, in local units, one colour; clipped to `b`.
    void quads(const std::vector<ImVec2>& v, ImU32 col, const Box& b) const {
        if (v.size() < 4) return;
        dl->PushClipRect(ImVec2(ox + b.x0, oy + b.y0), ImVec2(ox + b.x1, oy + b.y1), true);
        int nq = static_cast<int>(v.size() / 4);
        dl->PrimReserve(nq * 6, nq * 4);
        ImVec2 uv = dl->_Data->TexUvWhitePixel;
        for (int q = 0; q < nq; ++q) {
            ImDrawIdx k = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
            for (int t = 0; t < 4; ++t) dl->PrimWriteVtx(ImVec2(ox + v[q * 4 + t].x, oy + v[q * 4 + t].y), uv, col);
            for (int t : {0, 1, 2, 2, 1, 3}) dl->PrimWriteIdx(static_cast<ImDrawIdx>(k + t));
        }
        dl->PopClipRect();
    }
};

float text_w(const std::string& s, float size) {
    if (s.empty()) return 0;
    return font_for(size)->CalcTextSizeA(size, FLT_MAX, 0, s.c_str(), s.c_str() + s.size()).x;
}

// ---------------------------------------------------------------- model: computed once per frame in chart_prepare
using Vec = std::vector<double>;

const std::shared_ptr<const IndOutput>& empty_output() {
    static const std::shared_ptr<const IndOutput> e = std::make_shared<IndOutput>();
    return e;
}

// An indicator's output for the current series, with what's needed to draw it.
struct IndResult {
    int uid = 0;
    const ScriptDef* def = nullptr;
    std::string label;
    Rgba col{1, 1, 1, 1};
    std::shared_ptr<const IndOutput> out = empty_output();  // shared with g_cache, not copied each frame
    std::string error;
    Rgba plot_color(size_t k) const {
        const PlotDef& p = def->plots[k];
        Rgba c = p.has_color ? p.color : col;
        c.a *= p.alpha;
        return c;
    }
};

struct PaneModel {
    bool price = true;
    int result = -1;                 // oscillator panes: index into Model::results
    double ymin = 0, ymax = 1;
};

struct Model {
    std::vector<IndResult> results;
    std::vector<int> overlays;       // results drawn on the price pane
    std::vector<PaneModel> panes;
    size_t n = 0;                    // series length the results were computed for
} M;

// Indicator results are recomputed only when the series, the params or the scripts change. With g_async, a
// result that is behind only on the series (the replay advanced, the view panned) stays on screen, lined up by its
// x0, while the worker computes the new one; anything else (new params, timeframe or scripts, a jump) runs here.
struct CachedResult {
    long series = -1;                  // g.s_version of `out`
    long queued = -1;                  // g.s_version last sent to the worker
    int gen = -1, tf = 0;
    std::string script;
    Params params;
    std::shared_ptr<IndOutput> out;
};
std::map<int, CachedResult> g_cache;   // by indicator uid
bool g_async = false;
IndWorker g_worker;
std::shared_ptr<const Series> g_snap;  // g.s as last sent to the worker
long g_snap_version = -1;
std::map<int, std::string> g_errors;   // last error reported per indicator

// The visible bars as indices into a vector whose element 0 is absolute bucket `base` (an indicator result may
// come from an earlier series than g.s; see IndOutput::x0).
void visible_in(long& k0, long& k1, int64_t base) {
    visible_range(k0, k1);
    long off = static_cast<long>(g.s.x0 - base);
    k0 += off, k1 += off;
}

void fit(double& lo, double& hi, std::initializer_list<const Vec*> ys, double pad_frac, int64_t base) {
    long j0, j1;
    visible_in(j0, j1, base);
    lo = INFINITY, hi = -INFINITY;
    for (auto* y : ys)
        for (long j = std::max(0L, j0); j <= j1 && j < static_cast<long>(y->size()); ++j)
            if (std::isfinite((*y)[j])) lo = std::min(lo, (*y)[j]), hi = std::max(hi, (*y)[j]);
    if (!std::isfinite(lo)) {
        lo = 0, hi = 1;
        return;
    }
    double pad = std::max((hi - lo) * pad_frac, 1e-9);
    lo -= pad, hi += pad;
}

// ---------------------------------------------------------------- layout (local pixels)
struct Pane {
    Box box;
    const PaneModel* pm;
    double ymin, ymax;
    float py(double y) const { return box.y1 - static_cast<float>((y - ymin) / (ymax - ymin)) * box.h(); }
    double value(float py) const { return ymin + (box.y1 - py) / box.h() * (ymax - ymin); }
};

struct Layout {
    float s, w, h;
    Box plot;                        // union of the panes' x span, full height
    float axis_x;                    // left edge of the price axis
    std::vector<Pane> panes;
    float px(double x) const { return plot.x0 + static_cast<float>((x - g.xmin) / (g.xmax - g.xmin)) * plot.w(); }
    double xval(float px) const { return g.xmin + (px - plot.x0) / plot.w() * (g.xmax - g.xmin); }
    double ppb() const { return plot.w() / (g.xmax - g.xmin); }  // pixels per bar
    const Pane* pane_at(float x, float y) const {
        for (const Pane& p : panes)
            if (p.box.in(x, y)) return &p;
        return nullptr;
    }
};

Layout layout(float w, float h) {
    Layout L;
    L.s = ui_scale(), L.w = w, L.h = h;
    float s = L.s, pad = 6 * s, axis_w = 78 * s, xlab = 22 * s, gap = 8 * s;
    L.plot = {pad, pad, std::max(pad + 10, w - axis_w), std::max(pad + 10, h - xlab)};
    L.axis_x = L.plot.x1;
    float total = 0;
    for (const PaneModel& pm : M.panes) total += pm.price ? 5.0f : 1.3f;
    float avail = L.plot.h() - gap * std::max<size_t>(0, M.panes.size() - 1), y = L.plot.y0;
    for (const PaneModel& pm : M.panes) {
        float ph = avail * (pm.price ? 5.0f : 1.3f) / total;
        L.panes.push_back({{L.plot.x0, y, L.plot.x1, y + ph}, &pm, pm.ymin, pm.ymax});
        y += ph + gap;
    }
    return L;
}

double nice_step(double range, double n) {
    double raw = range / std::max(1.0, n), mag = std::pow(10.0, std::floor(std::log10(raw))), f = raw / mag;
    return (f < 1.5 ? 1 : f < 3 ? 2 : f < 7 ? 5 : 10) * mag;
}

std::string fmt(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, f, v);
    return buf;
}

std::string axis_number(double v, double step) {
    if (std::fabs(v) < step * 1e-6) v = 0;  // no "-0" from accumulated rounding
    if (std::fabs(v) >= 1e6) return fmt("%.1fM", v / 1e6);
    if (std::fabs(v) >= 1e4 && step >= 1000) return fmt("%.0fk", v / 1e3);
    return fmt(step >= 1 ? "%.0f" : step >= 0.1 ? "%.1f" : "%.2f", v);
}

std::string bar_time(long j, const char* f_daily_dates, const char* f_intraday_dates) {
    const char* f = g.tf() >= 1440 ? (g.hide_dates ? "%a" : f_daily_dates) : (g.hide_dates ? "%H:%M" : f_intraday_dates);
    return fmt_time(static_cast<int64_t>(g.s.t[j]), f);
}

// ---------------------------------------------------------------- chart interaction state
struct ChartState {
    bool hover = false;
    float mx = 0, my = 0;
    enum { NONE, PAN, ORDER } drag = NONE;
    int order_id = 0;
    double menu_price = 0;     // the price right-clicked for the order menu
    float press_x = 0;
    double xmin0 = 0, xmax0 = 0;
} C;

// ---------------------------------------------------------------- drawing
void draw_series_line(const Painter& P, const Layout& L, const Pane& pn, const Vec& y, int64_t base, Rgba c, float w) {
    long j0, j1;
    visible_in(j0, j1, base);
    j0 = std::max(0L, j0 - 1), j1 = std::min(static_cast<long>(y.size()) - 1, j1 + 1);
    long step = std::max(1L, static_cast<long>(1.0 / std::max(1e-9, L.ppb() * px_scale())));  // about one point per device pixel
    std::vector<ImVec2> run;
    for (long j = j0; j <= j1; j += step) {
        if (!std::isfinite(y[j])) {
            P.polyline(run, w * L.s, c, pn.box);
            run.clear();
            continue;
        }
        run.push_back(ImVec2(L.px(static_cast<double>(base + j)), static_cast<float>(pn.py(y[j]))));
    }
    P.polyline(run, w * L.s, c, pn.box);
}

// Histogram bars from zero; by_bar colours each by its candle's direction (alpha from c).
void draw_bars(const Painter& P, const Layout& L, const Pane& pn, const Vec& y, int64_t base, Rgba c, bool by_bar) {
    long j0, j1;
    visible_in(j0, j1, base);
    float half = std::max(0.5f / px_scale(), static_cast<float>(L.ppb() * 0.35)), y0 = pn.py(std::clamp(0.0, pn.ymin, pn.ymax));
    long sn = static_cast<long>(g.s.n()), off = static_cast<long>(base - g.s.x0);  // y[j] is g.s bar j + off
    for (long j = std::max(0L, j0); j <= j1 && j < static_cast<long>(y.size()); ++j)
        if (std::isfinite(y[j])) {
            float px = L.px(static_cast<double>(base + j));
            long sj = j + off;
            Rgba k = c;
            if (by_bar && sj >= 0 && sj < sn) k = (g.s.c[sj] >= g.s.o[sj] ? kUp : kDown).alpha(c.a);
            P.rect(px - half, y0, px + half, pn.py(y[j]), k, pn.box);
        }
}

// Horizontal steps: each bar's value across its own width (levels that change from day to day).
void draw_steps(const Painter& P, const Layout& L, const Pane& pn, const Vec& y, int64_t base, Rgba c, float w) {
    long j0, j1;
    visible_in(j0, j1, base);
    for (long j = std::max(0L, j0 - 1); j <= j1 + 1 && j < static_cast<long>(y.size()); ++j) {
        if (!std::isfinite(y[j])) continue;
        long k = j;  // extend over the run of equal values
        while (k + 1 < static_cast<long>(y.size()) && k + 1 <= j1 + 1 && y[k + 1] == y[j]) ++k;
        float py = pn.py(y[j]);
        P.line(L.px(base + j - 0.5), py, L.px(base + k + 0.5), py, w * L.s, c, pn.box);
        j = k;
    }
}

// One candle in colour c (the forming bar is drawn translucent). False when bars are too narrow for candles.
bool draw_candle(const Painter& P, const Layout& L, const Pane& pn, long j, Rgba c) {
    const Series& s = g.s;
    float ppb = static_cast<float>(L.ppb());
    if (ppb * px_scale() < 2.0f) return false;
    float px = 1.0f / px_scale(), half = std::max(px, ppb * 0.36f), wick = std::max(px, std::floor(L.s * px_scale()) * px);
    if (j == static_cast<long>(s.n()) - 1 && s.last_partial) c.a = 0.69f;  // forming
    float x = L.px(static_cast<double>(s.x0 + j));
    P.rect(x - wick / 2, pn.py(s.h[j]), x + wick / 2, pn.py(s.l[j]), c, pn.box);
    float top = std::min(pn.py(s.o[j]), pn.py(s.c[j])), bot = std::max(pn.py(s.o[j]), pn.py(s.c[j]));
    if (bot - top < px) bot = top + px;
    P.rect(x - half, top, x + half, bot, c, pn.box);
    return true;
}

void draw_candles(const Painter& P, const Layout& L, const Pane& pn) {
    const Series& s = g.s;
    long j0, j1;
    visible_range(j0, j1);
    if (j1 < j0) return;
    if (L.ppb() * px_scale() < 2.0f) {  // under 2 device pixels a bar: a close line
        draw_series_line(P, L, pn, s.c, s.x0, {0.85f, 0.85f, 0.85f, 1}, 1.0f);
        return;
    }
    for (long j = j0; j <= j1; ++j) draw_candle(P, L, pn, j, s.c[j] >= s.o[j] ? kUp : kDown);
}

// Indicator bar marks: shaded columns (behind = true, drawn before the candles) or recoloured candles.
void draw_bar_marks(const Painter& P, const Layout& L, const Pane& pn, const IndResult& r, bool behind) {
    if (!r.def || !r.error.empty() || r.out->bars.empty()) return;
    long j0, j1;
    visible_range(j0, j1);
    float half = std::max(1.0f / px_scale(), static_cast<float>(L.ppb()) * 0.5f);
    long off = static_cast<long>(r.out->x0 - g.s.x0);  // result bar i is series bar i + off
    for (const IndBarMark& b : r.out->bars) {
        long j = b.i + off;
        if (j < j0 || j > j1 || b.candle == behind) continue;
        Rgba c = r.plot_color(static_cast<size_t>(b.plot));
        if (b.candle) {
            draw_candle(P, L, pn, j, c);
        } else {
            float x = L.px(static_cast<double>(g.s.x0 + j));
            P.rect(x - half, pn.box.y0, x + half, pn.box.y1, c.alpha(c.a * b.alpha), pn.box);
        }
    }
}

// Session colours: each visible intraday bar's column shaded by the first enabled band holding its start time.
// Runs of bars in the same band are drawn as one rectangle.
void draw_bands(const Painter& P, const Layout& L, const Pane& pn) {
    if (!g.bands_on || g.tf() >= 1440) return;
    const Series& s = g.s;
    long j0, j1;
    visible_range(j0, j1);
    auto band_of = [&](long j) -> int {
        int tod = static_cast<int>(((static_cast<int64_t>(s.t[j]) % 1440) + 1440) % 1440);
        for (size_t k = 0; k < g.bands.size(); ++k) {
            const Band& b = g.bands[k];
            if (!b.on || b.start == b.end) continue;
            bool in = b.start < b.end ? tod >= b.start && tod < b.end : tod >= b.start || tod < b.end;
            if (in) return static_cast<int>(k);
        }
        return -1;
    };
    float half = static_cast<float>(L.ppb()) * 0.5f;
    long run = j0;
    int cur = j0 <= j1 ? band_of(j0) : -1;
    for (long j = j0; j <= j1 + 1; ++j) {
        int b = j <= j1 ? band_of(j) : -2;
        if (b == cur) continue;
        if (cur >= 0) {
            float x0 = L.px(static_cast<double>(s.x0 + run)) - half, x1 = L.px(static_cast<double>(s.x0 + j - 1)) + half;
            P.rect(x0, pn.box.y0, x1, pn.box.y1, g.bands[static_cast<size_t>(cur)].col, pn.box);
        }
        cur = b, run = j;
    }
}

// Dashed lines at 09:30 and 16:00 on intraday charts, placed inside the bar that contains them.
void draw_sessions(const Painter& P, const Layout& L, const Pane& pn) {
    if (!g.sessions || g.tf() >= 1440) return;
    long j0, j1;
    visible_range(j0, j1);
    if (j1 - j0 > 3000) return;
    for (long j = j0; j <= j1; ++j) {
        int64_t t = static_cast<int64_t>(g.s.t[j]), tod = ((t % 1440) + 1440) % 1440;
        for (int mark : {570, 960}) {
            if (tod > mark || tod + g.tf() <= mark) continue;
            float x = L.px(g.s.x0 + j - 0.5 + static_cast<double>(mark - tod) / g.tf());
            Rgba c = mark == 570 ? Rgba{0.45f, 0.85f, 0.55f, 0.5f} : Rgba{0.95f, 0.55f, 0.45f, 0.5f};
            P.dashed_v(x, pn.box.y0, pn.box.y1, c, pn.box, 4 * L.s, 4 * L.s);
        }
    }
}

void draw_grid(const Painter& P, const Layout& L, const Pane& pn, Rgba grid, Rgba text, std::vector<double>* xticks) {
    double step = nice_step(pn.ymax - pn.ymin, pn.box.h() / (38 * L.s));
    for (double v = std::ceil(pn.ymin / step) * step; v <= pn.ymax; v += step) {
        float y = pn.py(v);
        P.line(pn.box.x0, y, pn.box.x1, y, P.hair(), grid, pn.box);
        if (y > pn.box.y0 + 6 * L.s && y < pn.box.y1 - 6 * L.s)
            P.text(L.axis_x + 6 * L.s, y, axis_number(v, step), kFont * L.s, text);
    }
    if (xticks)
        for (double x : *xticks) {
            float px = L.px(x);
            P.line(px, pn.box.y0, px, pn.box.y1, P.hair(), grid, pn.box);
        }
}

// Bar positions for the time axis, at round clock times (intraday) or every few sessions (daily), about 110 px
// apart: a bar gets a tick when it starts a new period of `step` bars' worth of time.
std::vector<double> x_ticks(const Layout& L) {
    std::vector<double> out;
    // intraday: minutes of clock time; daily: bars
    static const long minutes[] = {1, 2, 5, 10, 15, 30, 60, 120, 240, 480, 1440, 2880, 7200, 14400, 28800, 57600, 115200};
    static const long days[] = {1, 2, 5, 10, 20, 40, 60, 120, 250, 500, 1000, 2500};
    bool daily = g.tf() >= 1440;
    double need = 110 * L.s / std::max(1e-9, L.ppb()) * (daily ? 1 : g.tf());
    long period = 0;
    for (long p : daily ? std::vector<long>(std::begin(days), std::end(days)) : std::vector<long>(std::begin(minutes), std::end(minutes)))
        if ((period = p) >= need && (daily || p % g.tf() == 0)) break;
    long step = period;
    long j0, j1;
    visible_range(j0, j1);
    long prev = LONG_MIN;
    float last_px = -1e9f;
    for (long j = std::max(0L, j0 - 1); j <= j1; ++j) {
        long t = static_cast<long>(g.s.t[j]), key = daily ? (g.s.x0 + j) / step : (t - (t % period + period) % period) / period;
        bool tick = key != prev && prev != LONG_MIN;
        prev = key;
        float px = L.px(static_cast<double>(g.s.x0 + j));
        if (tick && j >= j0 && px - last_px >= 70 * L.s) out.push_back(static_cast<double>(g.s.x0 + j)), last_px = px;
    }
    return out;
}

void tag(const Painter& P, const Layout& L, const Pane& pn, double v, Rgba bg, const std::string& s) {
    float y = pn.py(v), hh = 8 * L.s;
    if (y < pn.box.y0 || y > pn.box.y1) return;
    float w = std::max(L.w - L.axis_x - 3 * L.s, text_w(s, kFont * L.s) + 10 * L.s);
    P.round_rect(L.axis_x + 1 * L.s, y - hh, w, 2 * hh, 2 * L.s, bg);
    float lum = 0.3f * bg.r + 0.59f * bg.g + 0.11f * bg.b;
    P.text(L.axis_x + 5 * L.s, y, s, kFont * L.s, lum > 0.5f ? Rgba{0.05f, 0.05f, 0.05f, 1} : Rgba{1, 1, 1, 1});
}

// One indicator's output: fills, then plots in order, then level segments and markers.
void draw_result(const Painter& P, const Layout& L, const Pane& pn, const IndResult& r) {
    if (!r.def || !r.error.empty()) return;
    const int64_t base = r.out->x0;  // indices below are the result's (it may be from an earlier series)
    long j0, j1;
    visible_in(j0, j1, base);
    if (!pn.pm->price)
        for (double lv : r.def->levels) P.line(pn.box.x0, pn.py(lv), pn.box.x1, pn.py(lv), P.hair(), {1, 1, 1, 0.3f}, pn.box);
    for (const FillDef& f : r.def->fills) {
        const Vec &a = r.out->plots[f.a], &b = r.out->plots[f.b];
        std::vector<ImVec2> v;
        ImU32 col = u32(r.plot_color(f.a).alpha(f.alpha));
        for (long j = std::max(0L, j0 - 1); j <= j1 && j + 1 < static_cast<long>(a.size()); ++j) {
            if (!std::isfinite(a[j]) || !std::isfinite(a[j + 1]) || !std::isfinite(b[j]) || !std::isfinite(b[j + 1])) continue;
            float xa = L.px(base + j), xb = L.px(base + j + 1);
            v.push_back({xa, pn.py(a[j])});
            v.push_back({xa, pn.py(b[j])});
            v.push_back({xb, pn.py(a[j + 1])});
            v.push_back({xb, pn.py(b[j + 1])});
        }
        P.quads(v, col, pn.box);
    }
    for (size_t k = 0; k < r.def->plots.size(); ++k) {
        const PlotDef& p = r.def->plots[k];
        Rgba c = r.plot_color(k);
        switch (p.style) {
            case PlotDef::Line: draw_series_line(P, L, pn, r.out->plots[k], base, c, p.width); break;
            case PlotDef::Step: draw_steps(P, L, pn, r.out->plots[k], base, c, p.width); break;
            case PlotDef::Histogram: draw_bars(P, L, pn, r.out->plots[k], base, c, p.color_by_bar); break;
            case PlotDef::Markers: break;
        }
    }
    for (const IndSegment& sg : r.out->segments) {
        if (sg.i1 < j0 || sg.i0 > j1) continue;
        float y = pn.py(sg.price);
        Rgba c = r.plot_color(static_cast<size_t>(sg.plot));
        c.a *= sg.alpha;
        P.line(L.px(static_cast<double>(base + sg.i0)), y, L.px(static_cast<double>(base + sg.i1)), y, P.hair(), c, pn.box);
    }
    float sz = 4 * L.s, off = 4 * L.s;
    for (const IndMarker& mk : r.out->markers) {
        if (mk.i < j0 || mk.i > j1) continue;
        float x = L.px(static_cast<double>(base + mk.i)), y = pn.py(mk.price);
        if (!pn.box.in(x, y)) continue;
        Rgba c = r.plot_color(static_cast<size_t>(mk.plot));
        if (mk.up) P.tri(x, y + off, x - sz, y + off + 7 * L.s, x + sz, y + off + 7 * L.s, c);
        else P.tri(x, y - off, x - sz, y - off - 7 * L.s, x + sz, y - off - 7 * L.s, c);
    }
}

// The last backtest's round trips: an entry triangle, a line to the exit (green for a gain, red for a loss) and an
// exit square; the selected trade is drawn heavier with its number and P&L. Only what the replay has revealed.
void draw_bt_trades(const Painter& P, const Layout& L, const Pane& pn) {
    const std::vector<RoundTrip>& tr = g.bt_result.trips;
    if (!g.bt_show || tr.empty() || g.s.n() == 0) return;
    long j0, j1;
    visible_range(j0, j1);
    if (j1 < j0) return;
    const Agg& a = g.agg();
    int64_t tlo = static_cast<int64_t>(g.s.t[j0]), thi = static_cast<int64_t>(g.s.t[j1]) + g.tf(), now = g.now();
    auto x_of = [&](int64_t t) { return L.px(static_cast<double>(a.bucket_of(g.m.index_before(t + 1)))); };
    float s = L.s;
    // round trips are recorded in exit order
    auto it = std::lower_bound(tr.begin(), tr.end(), tlo, [](const RoundTrip& r, int64_t v) { return r.t_out < v; });
    for (; it != tr.end() && it->t_in <= thi && it->t_in < now; ++it) {
        const RoundTrip& r = *it;
        bool sel = static_cast<int>(it - tr.begin()) == g.bt_sel;
        float x0 = x_of(r.t_in), y0 = pn.py(r.p_in);
        if (r.t_out < now) {
            Rgba c = r.pnl >= 0 ? kBuy : kSell;
            float x1 = x_of(r.t_out), y1 = pn.py(r.p_out);
            P.line(x0, y0, x1, y1, (sel ? 2.6f : 1.4f) * s, c.alpha(sel ? 1.0f : 0.75f), pn.box);
            float q = (sel ? 4.0f : 3.0f) * s;
            if (pn.box.in(x1, y1)) P.fill(x1 - q, y1 - q, 2 * q, 2 * q, c);
            if (sel && pn.box.in(x1, y1)) {
                char buf[48];
                std::snprintf(buf, sizeof buf, "#%d %s$%.0f", g.bt_sel + 1, r.pnl < 0 ? "-" : "+", std::fabs(r.pnl));
                bool above = r.side > 0 ? r.pnl >= 0 : r.pnl < 0;  // put the label away from the line
                P.text(x1 + 6 * s, y1 + (above ? -12 : 12) * s, buf, kFont * s, c);
            }
        }
        if (!pn.box.in(x0, y0)) continue;
        float w = (sel ? 6.0f : 5.0f) * s, h = (sel ? 10.0f : 8.0f) * s;
        if (r.side > 0) P.tri(x0, y0, x0 - w, y0 + h, x0 + w, y0 + h, kBuy);
        else P.tri(x0, y0, x0 - w, y0 - h, x0 + w, y0 - h, kSell);
    }
}

// Fills, position, working orders and last price on the price pane.
void draw_trading(const Painter& P, const Layout& L, const Pane& pn) {
    const Broker& b = g.broker;
    const Agg& a = g.agg();
    for (const Fill& f : b.fills) {
        double x = static_cast<double>(a.bucket_of(g.m.index_before(f.time + 1)));
        float px = L.px(x), py = pn.py(f.price), s = L.s;
        if (!pn.box.in(px, py)) continue;
        if (f.side > 0) P.tri(px, py, px - 6 * s, py + 10 * s, px + 6 * s, py + 10 * s, kBuy);
        else P.tri(px, py, px - 6 * s, py - 10 * s, px + 6 * s, py - 10 * s, kSell);
    }
    double lp = g.last();
    P.dashed_h(pn.py(lp), pn.box.x0, pn.box.x1, {0.8f, 0.8f, 0.8f, 0.35f}, pn.box, 2 * L.s, 3 * L.s);
    tag(P, L, pn, lp, {0.8f, 0.8f, 0.8f, 1}, fmt("%.2f", lp));
    if (b.pos) {
        Rgba c = b.pos > 0 ? kBuy : kSell;
        float y = pn.py(b.avg);
        P.line(pn.box.x0, y, pn.box.x1, y, 1.5f * L.s, c.alpha(0.8f), pn.box);
        double u = b.unrealized(lp);
        char buf[64];
        std::snprintf(buf, sizeof buf, "%s %d %s$%.0f", b.pos > 0 ? "LONG" : "SHORT", std::abs(b.pos), u < 0 ? "-" : "+",
                      std::fabs(u));
        tag(P, L, pn, b.avg, c, buf);
    }
    for (const Order& o : b.orders) {
        if (o.type == OrderType::Market) continue;
        Rgba c = (o.side > 0 ? kBuy : kSell).alpha(o.type == OrderType::Stop ? 0.75f : 1.0f);
        float y = pn.py(o.price);
        bool active = C.drag == ChartState::ORDER && C.order_id == o.id;
        if (o.type == OrderType::Stop) P.dashed_h(y, pn.box.x0, pn.box.x1, c, pn.box, 6 * L.s, 4 * L.s);
        else P.line(pn.box.x0, y, pn.box.x1, y, (active ? 2.4f : 1.6f) * L.s, c, pn.box);
        char buf[80];
        if (o.reduce_only && b.pos && o.side == (b.pos > 0 ? -1 : 1)) {  // protecting the position: P&L if it fills
            double pnl = (o.price - b.avg) * (b.pos > 0 ? 1 : -1) * o.qty * b.mult;
            std::snprintf(buf, sizeof buf, "%s %d  %s$%.0f", o.type == OrderType::Stop ? "STOP" : "TARGET", o.qty,
                          pnl < 0 ? "-" : "+", std::fabs(pnl));
        } else {
            std::snprintf(buf, sizeof buf, "%s %s %d", o.side > 0 ? "BUY" : "SELL", o.type == OrderType::Stop ? "STP" : "LMT",
                          o.qty);
        }
        tag(P, L, pn, o.price, c, buf);
    }
}

void draw_legend(const Painter& P, const Layout& L, const Pane& pn, Rgba text) {
    float s = L.s, x = pn.box.x0 + 8 * s, y = pn.box.y0 + 10 * s, size = kFont * s;
    auto entry = [&](const std::string& t, Rgba c) {
        P.fill(x, y - 1.5f * s, 10 * s, 3 * s, c);
        P.text(x + 14 * s, y, t, size, text);
        y += 15 * s;
    };
    auto result_entries = [&](const IndResult& r, bool all_plots) {
        if (!r.error.empty()) {
            entry(r.label + "  (script error, see log)", kSell);
            return;
        }
        entry(r.label, r.col);
        if (r.def)  // out:note lines, indented under the entry
            for (const IndNote& nt : r.out->notes) {
                if (static_cast<size_t>(nt.plot) >= r.def->plots.size()) continue;
                Rgba c = r.plot_color(static_cast<size_t>(nt.plot));
                P.fill(x + 14 * s, y - 1.5f * s, 12 * s, 3 * s, c.alpha(1));  // a line: the note's lines' colour
                P.text(x + 30 * s, y, nt.text, size, text);
                y += 15 * s;
            }
        if (all_plots && r.def)  // oscillators: name the plots that have colours of their own
            for (size_t k = 0; k < r.def->plots.size(); ++k)
                if (r.def->plots[k].has_color && (r.def->plots[k].style == PlotDef::Line || r.def->plots[k].style == PlotDef::Step))
                    entry(r.def->plots[k].name, r.plot_color(k));
    };
    if (pn.pm->price) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "NQ %s", kTfNames[g.tf_idx]);
        P.text(x, y, buf, size * 1.1f, text);
        y += 16 * s;
        for (int k : M.overlays) result_entries(M.results[k], M.results[k].uid < 0);  // strategies: name their plots
    } else if (pn.pm->result >= 0) {
        result_entries(M.results[pn.pm->result], true);
    }
}

void draw_hover(const Painter& P, const Layout& L, Rgba text) {
    if (!C.hover || C.drag == ChartState::PAN) return;
    const Pane* pn = L.pane_at(C.mx, C.my);
    if (!pn) return;
    float s = L.s;
    long j = std::lround(L.xval(C.mx)) - static_cast<long>(g.s.x0);
    Rgba cross{1, 1, 1, 0.25f};
    for (const Pane& p : L.panes) P.dashed_v(C.mx, p.box.y0, p.box.y1, cross, p.box, 3 * s, 3 * s);
    P.dashed_h(C.my, pn->box.x0, pn->box.x1, cross, pn->box, 3 * s, 3 * s);
    double v = pn->value(C.my);
    tag(P, L, *pn, v, {0.25f, 0.27f, 0.32f, 1}, pn->pm->price ? fmt("%.2f", round_tick(v)) : fmt("%.2f", v));
    if (j < 0 || j >= static_cast<long>(g.s.n())) return;

    const Series& sr = g.s;
    std::string t = bar_time(j, "%Y-%m-%d", "%a %Y-%m-%d %H:%M");
    float tw = text_w(t, kFont * s) + 12 * s, tx = std::clamp(L.px(sr.x0 + j) - tw / 2, L.plot.x0, L.plot.x1 - tw);
    P.round_rect(tx, L.plot.y1 + 3 * s, tw, 16 * s, 2 * s, {0.25f, 0.27f, 0.32f, 1});
    P.text(tx + 6 * s, L.plot.y1 + 11 * s, t, kFont * s, {1, 1, 1, 1});

    std::vector<std::pair<std::string, Rgba>> lines;
    lines.push_back({t + (j == static_cast<long>(sr.n()) - 1 && sr.last_partial ? "  (forming)" : ""), text});
    char buf[128];
    std::snprintf(buf, sizeof buf, "O %.2f  H %.2f  L %.2f  C %.2f", sr.o[j], sr.h[j], sr.l[j], sr.c[j]);
    lines.push_back({buf, text});
    std::snprintf(buf, sizeof buf, "V %.0f   %+.2f", sr.v[j], sr.c[j] - sr.o[j]);
    lines.push_back({buf, sr.c[j] >= sr.o[j] ? kUp : kDown});
    if (pn->pm->price) lines.push_back({"Right-click: orders   drag a line to move it", text.alpha(0.5f)});
    float bw = 0, lh = 15 * s, size = kFont * s;
    for (auto& l : lines) bw = std::max(bw, text_w(l.first, size));
    bw += 16 * s;
    float bh = lines.size() * lh + 10 * s;
    float bx = C.mx + 16 * s, by = C.my + 16 * s;
    if (bx + bw > L.plot.x1) bx = C.mx - 16 * s - bw;
    if (by + bh > L.h) by = C.my - 16 * s - bh;
    Rgba bg = style_color(ImGuiCol_PopupBg);
    bg.a = 0.95f;
    P.round_rect(bx, by, bw, bh, 4 * s, bg);
    float y = by + 5 * s + lh / 2;
    for (auto& l : lines) P.text(bx + 8 * s, y, l.first, size, l.second), y += lh;
}

void draw_chart(const Painter& P, const Layout& L) {
    Rgba region = style_color(ImGuiCol_WindowBg), text = style_color(ImGuiCol_Text);
    Rgba plot_bg{region.r * 0.72f, region.g * 0.72f, region.b * 0.72f, 1}, grid = text.alpha(0.06f);
    if (g.s.n() == 0 || M.n != g.s.n() || L.panes.empty()) {  // not prepared for this series yet
        P.fill(0, 0, L.w, L.h, region);
        return;
    }
    // the background around the panes only: the panes paint their own (filling everything twice cost ~1 ms)
    P.fill(0, 0, L.w, L.plot.y0, region);
    P.fill(0, L.plot.y1, L.w, L.h - L.plot.y1, region);
    P.fill(0, L.plot.y0, L.plot.x0, L.plot.h(), region);
    P.fill(L.plot.x1, L.plot.y0, L.w - L.plot.x1, L.plot.h(), region);
    for (size_t k = 1; k < L.panes.size(); ++k)  // gaps between panes
        P.fill(L.plot.x0, L.panes[k - 1].box.y1, L.plot.w(), L.panes[k].box.y0 - L.panes[k - 1].box.y1, region);

    std::vector<double> xt = x_ticks(L);
    for (const Pane& pn : L.panes) {
        P.fill(pn.box.x0, pn.box.y0, pn.box.w(), pn.box.h(), plot_bg);
        draw_bands(P, L, pn);
        draw_grid(P, L, pn, grid, text.alpha(0.7f), &xt);
        draw_sessions(P, L, pn);
        if (pn.pm->price) {
            for (int k : M.overlays) draw_bar_marks(P, L, pn, M.results[k], true);
            draw_candles(P, L, pn);
            for (int k : M.overlays) draw_bar_marks(P, L, pn, M.results[k], false);
            for (int k : M.overlays) draw_result(P, L, pn, M.results[k]);
            draw_bt_trades(P, L, pn);
            draw_trading(P, L, pn);
        } else if (pn.pm->result >= 0) {
            draw_bar_marks(P, L, pn, M.results[pn.pm->result], true);
            draw_result(P, L, pn, M.results[pn.pm->result]);
        }
        draw_legend(P, L, pn, text.alpha(0.85f));
    }
    for (double x : xt) {
        long j = static_cast<long>(x) - static_cast<long>(g.s.x0);
        std::string t = bar_time(j, "%y-%m-%d", "%m-%d %H:%M");
        float px = L.px(x), tw = text_w(t, kFont * L.s);
        if (px - tw / 2 >= L.plot.x0 && px + tw / 2 <= L.plot.x1)
            P.text(px - tw / 2, L.plot.y1 + 11 * L.s, t, kFont * L.s, text.alpha(0.7f));
    }
    draw_hover(P, L, text);
}

// ---------------------------------------------------------------- input
const Order* order_near(const Layout& L, const Pane& pn, float y) {
    const Order* best = nullptr;
    float best_d = 6 * L.s;
    for (const Order& o : g.broker.orders) {
        if (o.type == OrderType::Market) continue;
        float d = std::fabs(pn.py(o.price) - y);
        if (d <= best_d) best = &o, best_d = d;
    }
    return best;
}

constexpr double kMinSpan = 10, kMaxSpan = 20000;  // bars in view (refresh_series keeps 60,000 buckets loaded)
constexpr double kZoomStep = 0.88;                 // per wheel notch (a trackpad sends fractions of one)

// Keeps a scrolled-back view on the data: at most half the view before the first bar or after the cursor, and
// never further back than the bars refresh_series loads.
void clamp_view() {
    double span = g.xmax - g.xmin;
    double cur = static_cast<double>(g.agg().bucket_of(g.cursor));
    double lo = std::max(-0.5 * span, cur - 60000 + 1), hi = cur - 0.5 * span;
    g.xmin = std::clamp(g.xmin, lo, std::max(lo, hi));
    g.xmax = g.xmin + span;
}

// Zoom eases toward a target span, in log space, so wheel notches (whole steps, several per frame from a
// trackpad) become one continuous motion. The bar under the pointer stays put; when following, the right edge
// stays on the latest bar instead.
struct ZoomAnim {
    bool on = false;
    double target = 0;         // span we're heading for
    double anchor_x = 0;       // bar under the pointer when the gesture last moved
    double anchor_frac = 1;    // ... and where it sits across the plot (0 left, 1 right)
} Z;

double current_span() { return g.follow ? g.visible : g.xmax - g.xmin; }

void set_span(double span) {
    if (g.follow) {
        g.visible = span;  // update_view places xmin/xmax
        return;
    }
    g.visible = span;
    g.xmin = Z.anchor_x - Z.anchor_frac * span, g.xmax = g.xmin + span;
    clamp_view();
}

// eased: whole mouse-wheel notches glide; immediate: trackpad fractions already arrive continuously
void zoom(const Layout& L, double factor, float anchor_px, bool eased) {
    if (!Z.on) Z.target = current_span();
    Z.target = std::clamp(Z.target * factor, kMinSpan, kMaxSpan);
    Z.anchor_frac = std::clamp((anchor_px - L.plot.x0) / L.plot.w(), 0.0f, 1.0f);
    Z.anchor_x = g.xmin + Z.anchor_frac * (g.xmax - g.xmin);
    Z.on = true;
    if (!eased) {
        set_span(Z.target);
        Z.on = false;
    }
}

double g_pan_left = 0;  // bars of a wheel pan still to glide through

void pan_now(double bars) {
    g.follow = false;
    double before = g.xmin;
    g.xmin += bars, g.xmax += bars;
    clamp_view();
    Z.anchor_x += g.xmin - before;  // a zoom easing at the same time (diagonal swipe) keeps the pan
}

void focus_view(double x0, double x1) {
    double span = std::clamp((x1 - x0) * 2.5 + 40, kMinSpan, kMaxSpan);
    Z.on = false, g_pan_left = 0;
    g.follow = false;
    g.visible = span;
    double mid = 0.5 * (x0 + x1);
    g.xmin = mid - 0.5 * span, g.xmax = g.xmin + span;
    clamp_view();
}

void pan(double bars, bool eased) {  // eased for mouse notches, immediate (1:1) for a trackpad
    if (g.follow) Z.on = false;  // leaving follow mode: the zoom anchor below is about to move
    g.follow = false;
    if (eased) g_pan_left += bars;
    else pan_now(bars);
}

// Pointer input for this frame: presses, drags, hover and the wheel / trackpad. `active` is the chart's
// invisible button holding the mouse, `hovered` the pointer over it with nothing in the way.
void chart_input(const Layout& L, ImVec2 origin, bool hovered, bool pressed) {
    ImGuiIO& io = ImGui::GetIO();
    float mx = io.MousePos.x - origin.x, my = io.MousePos.y - origin.y;
    const Pane* pn = L.pane_at(mx, my);
    const Pane* price = L.panes.empty() ? nullptr : &L.panes[0];
    if (hovered && pn && pn->pm->price && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        C.menu_price = round_tick(pn->value(my));
        ImGui::OpenPopup("##ordermenu");
    }
    if (pressed && pn) {
        if (const Order* o = pn->pm->price ? order_near(L, *pn, my) : nullptr) {
            C.drag = ChartState::ORDER, C.order_id = o->id;
        } else {
            C.drag = ChartState::PAN, C.press_x = mx, C.xmin0 = g.xmin, C.xmax0 = g.xmax;
        }
    }
    if (C.drag != ChartState::NONE && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) C.drag = ChartState::NONE;
    C.hover = hovered || C.drag != ChartState::NONE;
    if (!C.hover) return;
    bool moved = mx != C.mx || my != C.my;
    C.mx = mx, C.my = my;
    if (moved && C.drag == ChartState::ORDER && price) {
        for (Order& o : g.broker.orders)
            if (o.id == C.order_id) o.price = round_tick(price->value(my));
    } else if (moved && C.drag == ChartState::PAN) {
        double dx = (mx - C.press_x) / L.ppb();
        if (!(g.follow && std::fabs(mx - C.press_x) < 3 * L.s)) {
            g.follow = false;
            Z.on = false, g_pan_left = 0;
            g.xmin = C.xmin0 - dx, g.xmax = C.xmax0 - dx;
            clamp_view();
        }
    }
    int cur = CURSOR_CROSSHAIR;
    if (C.drag == ChartState::ORDER || (C.drag == ChartState::NONE && pn && pn->pm->price && order_near(L, *pn, my)))
        cur = CURSOR_NS;
    else if (C.drag == ChartState::PAN) cur = CURSOR_MOVE;
    else if (!pn) cur = CURSOR_ARROW;
    g_cursor_request = cur;
    if (!hovered) return;
    // Vertical scrolling zooms, sideways scrolling pans (Shift turns a mouse wheel sideways). Trackpad deltas
    // apply at once, so the chart follows the fingers; mouse-wheel notches glide.
    for (ScrollEvent& e : frame_scroll()) {
        double h = e.dx, v = e.dy;
        if (io.KeyShift && h == 0) h = v, v = 0;
        if (h != 0) pan(-h * L.s / L.ppb(), e.notch);
        if (v != 0) zoom(L, std::pow(kZoomStep, v / kNotch), mx, e.notch);
        e.dx = e.dy = 0;
    }
}

// ---------------------------------------------------------------- equity curves
// Cumulative $ after each trade, for the replay's trades and for backtests.
void draw_curve(float h, const std::vector<double>& eq_in, const char* empty) {
    ImVec2 o = ImGui::GetCursorScreenPos();
    float s = ui_scale(), w = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(w, h));
    Painter P{ImGui::GetWindowDrawList(), o.x, o.y};
    Rgba region = style_color(ImGuiCol_WindowBg), text = style_color(ImGuiCol_Text);
    P.round_rect(0, 0, w, h, 3 * s, {region.r * 0.72f, region.g * 0.72f, region.b * 0.72f, 1});
    if (eq_in.empty()) {
        P.text(8 * s, h / 2, empty, kFont * s, text.alpha(0.45f));
        return;
    }
    std::vector<double> eq{0};
    eq.insert(eq.end(), eq_in.begin(), eq_in.end());
    double lo = std::min(0.0, *std::min_element(eq.begin(), eq.end())), hi = std::max(0.0, *std::max_element(eq.begin(), eq.end()));
    if (hi - lo < 1) hi = lo + 1;
    Box b{4 * s, 4 * s, w - 4 * s, h - 4 * s};
    auto px = [&](size_t i) { return b.x0 + b.w() * static_cast<float>(i) / std::max<size_t>(1, eq.size() - 1); };
    auto py = [&](double v) { return b.y1 - static_cast<float>((v - lo) / (hi - lo)) * b.h(); };
    P.line(b.x0, py(0), b.x1, py(0), P.hair(), text.alpha(0.2f), b);
    size_t step = std::max<size_t>(1, eq.size() / static_cast<size_t>(std::max(1.0f, b.w() * px_scale())));
    std::vector<ImVec2> pts;
    for (size_t i = 0; i < eq.size(); i += step) pts.push_back(ImVec2(px(i), py(eq[i])));
    if ((eq.size() - 1) % step) pts.push_back(ImVec2(px(eq.size() - 1), py(eq.back())));
    P.polyline(pts, 1.5f * s, eq.back() >= 0 ? kBuy : kSell, b);
    P.text(b.x0 + 2 * s, b.y0 + 6 * s, fmt("%+.0f", eq.back()), kFont * s, text.alpha(0.7f));
}

}  // namespace

void chart_focus(double x0, double x1) { focus_view(x0, x1); }
void chart_zoom_out(double factor) {  // developer screenshots: widen the view around its centre
    double mid = 0.5 * (g.xmin + g.xmax), span = std::clamp((g.xmax - g.xmin) * factor, kMinSpan, kMaxSpan);
    g.visible = span, g.xmin = mid - 0.5 * span, g.xmax = g.xmin + span;
    clamp_view();
}

void chart_set_fonts(ImFont* text, ImFont* title) { g_font = text, g_font_title = title; }

namespace {
std::string strf(const char* f, ...) {
    char buf[160];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}
}  // namespace

// The right-click menu: orders at the clicked price, worded by what they do. Entry orders take the ticket's
// quantity and bracket; with a position, the price can also become its stop or a target.
void order_menu() {
    if (!ImGui::BeginPopup("##ordermenu")) return;
    Broker& b = g.broker;
    double p = C.menu_price, last = g.last(), d = p - last;
    int q = order_qty();
    ImGui::TextDisabled("%.2f   %s%.2f pt from last", p, d >= 0 ? "+" : "-", std::fabs(d));
    ImGui::Separator();
    auto item = [](const std::string& s) { return ImGui::MenuItem(s.c_str()); };
    if (d < 0) {
        if (item(strf("Buy %d  limit  (buy the dip to %.2f)", q, p))) pending_order(1, OrderType::Limit, p);
        if (item(strf("Sell %d  stop  (sell a break below %.2f)", q, p))) pending_order(-1, OrderType::Stop, p);
    } else if (d > 0) {
        if (item(strf("Sell %d  limit  (sell the rally to %.2f)", q, p))) pending_order(-1, OrderType::Limit, p);
        if (item(strf("Buy %d  stop  (buy a break above %.2f)", q, p))) pending_order(1, OrderType::Stop, p);
    } else {
        ImGui::TextDisabled("at the last price: use Buy / Sell market");
    }
    if (b.pos) {
        int dir = b.pos > 0 ? 1 : -1, n = std::abs(b.pos);
        double per = (p - b.avg) * dir * b.mult;  // $ per contract if filled here
        ImGui::Separator();
        if (d * dir < 0) {
            if (item(strf("Move stop here  (%s$%.0f)", per * n < 0 ? "-" : "+", std::fabs(per * n)))) set_stop(p);
        } else if (d * dir > 0) {
            if (item(strf("Target here: 1 contract  (+$%.0f)", per))) add_target(p, 1);
            if (n > 1 && item(strf("Target here: half, %d  (+$%.0f)", n / 2, per * (n / 2)))) add_target(p, n / 2);
            if (n > 1 && item(strf("Target here: all %d  (+$%.0f)", n, per * n))) add_target(p, n);
        }
    }
    ImGui::EndPopup();
}

void chart_draw(float w, float h) {
    ImVec2 o = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##chart", ImVec2(std::max(w, 1.0f), std::max(h, 1.0f)));
    bool hovered = ImGui::IsItemHovered(), pressed = ImGui::IsItemActivated();
    Layout L = layout(w, h);
    if (g.s.n() && M.n == g.s.n() && !L.panes.empty()) chart_input(L, o, hovered, pressed);
    order_menu();
    Painter P{ImGui::GetWindowDrawList(), o.x, o.y};
    P.dl->PushClipRect(o, ImVec2(o.x + w, o.y + h), true);
    draw_chart(P, layout(w, h));  // after input: pans and zooms show in this frame
    P.dl->PopClipRect();
}

void equity_draw(float h) {
    std::vector<double> eq;
    double v = 0;
    for (const RoundTrip& t : g.broker.trips) eq.push_back(v += t.pnl);
    draw_curve(h, eq, "equity curve: no closed trades yet");
}

void backtest_curve_draw(float h) { draw_curve(h, g.bt_result.equity, "backtest equity: run a backtest"); }

// ---------------------------------------------------------------- backtest equity window
// The last backtest's equity marked to market each minute inside its trades (EquityPath), zoomable from the whole
// test down to one trade. x is time (minutes) or the trade axis (episode e spans [e, e + 1), its minutes spread
// evenly). Wheel zooms, drag pans, double-click fits, a click on a trade opens it on the chart.
namespace {
struct EqView {
    const EquityPath* path = nullptr;
    int mode = 0;                    // 0 time, 1 trades
    double x0 = 0, x1 = 1;
    bool follow = true;              // zoom to the trade selected in the Strategy panel
    int sel_seen = -2;
    bool dragging = false, moved = false;
    float drag_px = 0;
    double drag_x0 = 0, drag_x1 = 0;
} EV;

double ev_lo(const EquityPath& p) { return EV.mode == 0 ? static_cast<double>(p.from) : 0.0; }
double ev_hi(const EquityPath& p) {
    return EV.mode == 0 ? static_cast<double>(std::max(p.to, p.from + 1)) : std::max<double>(1, p.episodes.size());
}
void ev_fit(const EquityPath& p) { EV.x0 = ev_lo(p), EV.x1 = ev_hi(p); }
void ev_clamp(const EquityPath& p) {
    double lo = ev_lo(p), hi = ev_hi(p), min_span = EV.mode == 0 ? 10.0 : 0.02;
    double span = std::clamp(EV.x1 - EV.x0, min_span, hi - lo);
    if (EV.x0 < lo) EV.x0 = lo;
    if (EV.x0 + span > hi) EV.x0 = hi - span;
    EV.x1 = EV.x0 + span;
}
// x of point k (inside episode e) on the current axis
double ev_x(const EquityPath& p, int e, size_t k) {
    if (EV.mode == 0) return p.t[k];
    // each recorded minute gets the same width (closed hours take no room); a small gap at each side of the trade
    const EquityPath::Episode& ep = p.episodes[e];
    double d = static_cast<double>(ep.p1) - 1 - ep.p0;
    return e + (d > 0 ? (static_cast<double>(k) - ep.p0) / d : 0.5) * 0.9 + 0.05;
}
// the episode drawn at x (trade axis), or containing time x
int ev_episode_at(const EquityPath& p, double x) {
    if (EV.mode == 1) {
        int e = static_cast<int>(std::floor(x));
        return e >= 0 && e < static_cast<int>(p.episodes.size()) ? e : -1;
    }
    return p.episode_of(static_cast<int64_t>(std::llround(x)));
}
// the first backtest trade of episode e
int ev_trip_of(int e) {
    const auto& tr = g.bt_result.trips;
    const EquityPath::Episode& ep = EV.path->episodes[e];
    auto it = std::lower_bound(tr.begin(), tr.end(), static_cast<int64_t>(ep.t0), [](const RoundTrip& r, int64_t t) { return r.t_in < t; });
    return it == tr.end() ? static_cast<int>(tr.size()) - 1 : static_cast<int>(it - tr.begin());
}
void ev_focus_trip(const EquityPath& p, int k) {
    const auto& tr = g.bt_result.trips;
    if (k < 0 || k >= static_cast<int>(tr.size())) return;
    int e = p.episode_of(tr[k].t_in);
    if (e < 0) return;
    const EquityPath::Episode& ep = p.episodes[e];
    if (EV.mode == 1) {
        EV.x0 = e - 0.6, EV.x1 = e + 1.6;
    } else {
        double d = std::max(30.0, static_cast<double>(ep.t1 - ep.t0));
        EV.x0 = ep.t0 - 0.35 * d, EV.x1 = ep.t1 + 0.35 * d;
    }
    ev_clamp(p);
}

std::string money_str(double v) {
    char b[32];
    double a = std::fabs(v);
    if (a >= 1e6) std::snprintf(b, sizeof b, "%s$%.2fM", v < 0 ? "-" : "", a / 1e6);
    else std::snprintf(b, sizeof b, "%s$%.0f", v < 0 ? "-" : "", a);
    return b;
}
}  // namespace

void equity_window() {
    if (!g.eq_window) return;
    const BacktestResult& res = g.bt_result;
    float s = ui_scale();
    ImGui::SetNextWindowSize(ImVec2(900 * s, 430 * s), ImGuiCond_FirstUseEver);
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.55f), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    if (!ImGui::Begin("Backtest equity", &g.eq_window, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::End();
        return;
    }
    const EquityPath* pp = res.path.get();
    if (!pp || pp->episodes.empty()) {
        ImGui::TextDisabled("Run a backtest with trades: its equity inside each trade shows here.");
        ImGui::End();
        return;
    }
    const EquityPath& p = *pp;
    if (EV.path != pp) {
        EV.path = pp, EV.sel_seen = -2;
        if (std::getenv("RT_SHOT_EQMODE")) EV.mode = std::atoi(std::getenv("RT_SHOT_EQMODE"));  // screenshots: 1 = trades
        ev_fit(p);
    }
    // controls
    const char* modes[] = {"Time", "Trades"};
    ImGui::SetNextItemWidth(110 * s);
    int mode = EV.mode;
    if (ImGui::Combo("##eqmode", &mode, modes, 2) && mode != EV.mode) {
        // keep roughly the same trades in view
        int e0 = ev_episode_at(p, EV.x0), e1 = ev_episode_at(p, EV.x1);
        auto ep_at = [&](double x, bool lo) {  // nearest episode index for a time x
            auto it = std::lower_bound(p.episodes.begin(), p.episodes.end(), x, [](const EquityPath::Episode& e, double v) { return e.t1 < v; });
            int k = static_cast<int>(it - p.episodes.begin());
            return std::clamp(lo ? k : k, 0, static_cast<int>(p.episodes.size()) - 1);
        };
        if (mode == 1) {  // time -> trades
            int a = e0 >= 0 ? e0 : ep_at(EV.x0, true), b = e1 >= 0 ? e1 : ep_at(EV.x1, false);
            EV.mode = 1, EV.x0 = a, EV.x1 = b + 1.0;
        } else {
            int a = std::clamp(static_cast<int>(std::floor(EV.x0)), 0, static_cast<int>(p.episodes.size()) - 1);
            int b = std::clamp(static_cast<int>(std::ceil(EV.x1)) - 1, 0, static_cast<int>(p.episodes.size()) - 1);
            EV.mode = 0, EV.x0 = p.episodes[a].t0, EV.x1 = p.episodes[b].t1;
            double pad = std::max(30.0, (EV.x1 - EV.x0) * 0.05);
            EV.x0 -= pad, EV.x1 += pad;
        }
        ev_clamp(p);
    }
    ImGui::SameLine();
    if (ImGui::Button("Fit all")) ev_fit(p);
    ImGui::SameLine();
    ImGui::Checkbox("Zoom to the selected trade", &EV.follow);
    ImGui::SameLine();
    ImGui::TextDisabled("wheel: zoom   drag: pan   double-click: fit   click a trade: open it on the chart");
    if (EV.follow && g.bt_sel != EV.sel_seen) {
        if (g.bt_sel >= 0) ev_focus_trip(p, g.bt_sel);
        EV.sel_seen = g.bt_sel;
    }

    // plot area
    ImVec2 o = ImGui::GetCursorScreenPos(), avail = ImGui::GetContentRegionAvail();
    float w = std::max(avail.x, 50.0f), h = std::max(avail.y, 50.0f);
    ImGui::InvisibleButton("##eqplot", ImVec2(w, h));
    bool hovered = ImGui::IsItemHovered();
    Painter P{ImGui::GetWindowDrawList(), o.x, o.y};
    Rgba region = style_color(ImGuiCol_WindowBg), text = style_color(ImGuiCol_Text);
    P.round_rect(0, 0, w, h, 3 * s, {region.r * 0.72f, region.g * 0.72f, region.b * 0.72f, 1});
    float axis_w = 70 * s, xlab = 20 * s;
    Box b{6 * s, 6 * s, w - axis_w, h - xlab};
    auto px = [&](double x) { return b.x0 + static_cast<float>((x - EV.x0) / (EV.x1 - EV.x0)) * b.w(); };
    auto xv = [&](float x) { return EV.x0 + (x - b.x0) / b.w() * (EV.x1 - EV.x0); };
    float mx = io.MousePos.x - o.x, my = io.MousePos.y - o.y;

    // input: wheel zoom about the pointer, drag pan, double-click fit, click opens a trade
    if (hovered) {
        for (ScrollEvent& e : frame_scroll()) {
            if (e.dy != 0) {
                double f = std::pow(0.85, e.dy / kNotch), at = xv(mx);
                EV.x0 = at - (at - EV.x0) * f, EV.x1 = at + (EV.x1 - at) * f;
                ev_clamp(p);
            }
            if (e.dx != 0) {
                double d = -e.dx / b.w() * (EV.x1 - EV.x0);
                EV.x0 += d, EV.x1 += d;
                ev_clamp(p);
            }
            e.dx = e.dy = 0;
        }
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) ev_fit(p);
    }
    if (ImGui::IsItemActivated()) EV.dragging = true, EV.moved = false, EV.drag_px = mx, EV.drag_x0 = EV.x0, EV.drag_x1 = EV.x1;
    if (EV.dragging) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (std::fabs(mx - EV.drag_px) > 3 * s) EV.moved = true;
            if (EV.moved) {
                double d = -(mx - EV.drag_px) / b.w() * (EV.drag_x1 - EV.drag_x0);
                EV.x0 = EV.drag_x0 + d, EV.x1 = EV.drag_x1 + d;
                ev_clamp(p);
            }
        } else {
            EV.dragging = false;
            if (!EV.moved && b.in(mx, my) && !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                int e = ev_episode_at(p, xv(mx));
                if (e >= 0) {
                    int k = ev_trip_of(e);
                    EV.sel_seen = k;  // already in view: don't re-zoom
                    goto_trade(k);
                }
            }
        }
    }

    // the episodes in view
    int ne = static_cast<int>(p.episodes.size());
    int e0, e1;
    if (EV.mode == 1) {
        e0 = std::clamp(static_cast<int>(std::floor(EV.x0)), 0, ne - 1), e1 = std::clamp(static_cast<int>(std::ceil(EV.x1)), 0, ne - 1);
    } else {
        auto first = std::lower_bound(p.episodes.begin(), p.episodes.end(), EV.x0, [](const EquityPath::Episode& e, double v) { return e.t1 < v; });
        auto last = std::upper_bound(p.episodes.begin(), p.episodes.end(), EV.x1, [](double v, const EquityPath::Episode& e) { return v < e.t0; });
        e0 = static_cast<int>(first - p.episodes.begin()), e1 = static_cast<int>(last - p.episodes.begin()) - 1;
    }
    // columns: one per device pixel, each with the first, lowest, highest and last equity drawn there
    struct Col {
        float x, first, lo, hi, last;
    };
    std::vector<Col> cols;
    float colw = 1.0f / px_scale();
    auto add = [&](double x, float v) {
        float X = px(x);
        if (!cols.empty() && std::fabs(cols.back().x - X) < colw) {
            Col& c = cols.back();
            c.lo = std::min(c.lo, v), c.hi = std::max(c.hi, v), c.last = v;
        } else {
            cols.push_back({X, v, v, v, v});
        }
    };
    // equity before the first episode in view (time axis: a flat line from the left edge)
    float start_eq = e0 > 0 && e0 < ne ? p.episodes[e0].eq0 : 0.0f;
    if (EV.mode == 0) add(std::max(EV.x0, static_cast<double>(p.from)), e0 < ne ? (e0 <= e1 ? start_eq : p.episodes[std::min(e0, ne) - 1].eq1) : p.v.back());
    for (int e = e0; e <= e1 && e < ne; ++e) {
        const EquityPath::Episode& ep = p.episodes[e];
        double xa = EV.mode == 0 ? ep.t0 : e + 0.05, xb = EV.mode == 0 ? ep.t1 : e + 0.95;
        if (px(xb) - px(xa) < 3 * colw) {  // narrower than a few pixels: its summary
            add(xa, ep.eq0);
            add(xa, ep.lo), add(xa, ep.hi);
            add(xb, ep.eq1);
            continue;
        }
        // the points in view (the episode's are in time order)
        size_t k0 = ep.p0, k1 = ep.p1;
        if (EV.mode == 0) {
            auto beg = p.t.begin();
            k0 = std::max<size_t>(ep.p0, static_cast<size_t>(std::lower_bound(beg + ep.p0, beg + ep.p1, static_cast<int32_t>(EV.x0)) - beg));
            if (k0 > ep.p0) --k0;
            k1 = std::min<size_t>(ep.p1, static_cast<size_t>(std::upper_bound(beg + k0, beg + ep.p1, static_cast<int32_t>(EV.x1)) - beg) + 1);
        }
        for (size_t k = k0; k < k1; ++k) add(ev_x(p, e, k), p.v[k]);
    }
    if (EV.mode == 0) {
        float end_eq = e1 >= 0 && e1 < ne ? p.episodes[e1].eq1 : start_eq;
        if (e1 < e0 && e0 > 0) end_eq = p.episodes[e0 - 1].eq1;
        add(std::min(EV.x1, static_cast<double>(p.to)), end_eq);
    }
    // y range from what is drawn
    double lo = INFINITY, hi = -INFINITY;
    for (const Col& c : cols) lo = std::min<double>(lo, c.lo), hi = std::max<double>(hi, c.hi);
    if (!std::isfinite(lo)) lo = 0, hi = 1;
    if (hi - lo < 1) lo -= 0.5, hi += 0.5;
    double pad = (hi - lo) * 0.08;
    lo -= pad, hi += pad;
    auto py = [&](double v) { return b.y1 - static_cast<float>((v - lo) / (hi - lo)) * b.h(); };

    // trades: shaded when wide enough (green won, red lost), the selected one brighter
    const auto& trips = res.trips;
    int sel_e = g.bt_sel >= 0 && g.bt_sel < static_cast<int>(trips.size()) ? p.episode_of(trips[g.bt_sel].t_in) : -1;
    for (int e = e0; e <= e1 && e < ne; ++e) {
        const EquityPath::Episode& ep = p.episodes[e];
        double xa = EV.mode == 0 ? ep.t0 : e + 0.05, xb = EV.mode == 0 ? ep.t1 : e + 0.95;
        float a = px(xa), c = px(xb);
        if (c - a < 2 * s && e != sel_e) continue;
        Rgba col = ep.eq1 >= ep.eq0 ? kBuy : kSell;
        P.rect(a, b.y0, std::max(c, a + colw), b.y1, col.alpha(e == sel_e ? 0.22f : 0.07f), b);
        if (c - a >= 6 * s) {
            P.line(a, py(ep.eq0), c, py(ep.eq0), P.hair(), text.alpha(0.25f), b);  // the equity at entry
        }
    }
    // grid and axes
    double step = nice_step(hi - lo, b.h() / (34 * s));
    for (double v = std::ceil(lo / step) * step; v <= hi; v += step) {
        float y = py(v);
        P.line(b.x0, y, b.x1, y, P.hair(), text.alpha(0.07f), b);
        P.text(b.x1 + 6 * s, y, money_str(std::fabs(v) < step * 1e-6 ? 0 : v), kFont * s, text.alpha(0.6f));
    }
    if (lo < 0 && hi > 0) P.line(b.x0, py(0), b.x1, py(0), P.hair(), text.alpha(0.3f), b);
    {  // x labels
        float last_x = -1e9f;
        if (EV.mode == 1) {
            double xstep = std::max(1.0, nice_step(EV.x1 - EV.x0, b.w() / (80 * s)));
            for (double x = std::ceil(EV.x0 / xstep) * xstep; x <= EV.x1; x += xstep) {
                float X = px(x + 0.5);
                if (x >= ne || X - last_x < 50 * s) continue;
                std::string lab = "#" + std::to_string(static_cast<int>(x) + 1);
                P.text(X - text_w(lab, kFont * s) / 2, b.y1 + 10 * s, lab, kFont * s, text.alpha(0.6f));
                last_x = X;
            }
        } else {
            double span = EV.x1 - EV.x0;
            static const double steps[] = {1, 5, 15, 30, 60, 120, 240, 720, 1440, 2880, 10080, 20160, 43200, 86400, 129600, 259200, 525600, 1051200, 2628000};
            double need = span / std::max(1.0f, b.w() / (110 * s)), xs = steps[0];
            for (double st : steps) if ((xs = st) >= need) break;
            const char* f = span > 3 * 525600 ? "%Y" : span > 120 * 1440 ? "%Y-%m" : span > 3 * 1440 ? "%Y-%m-%d" : "%m-%d %H:%M";
            for (double x = std::ceil(EV.x0 / xs) * xs; x <= EV.x1; x += xs) {
                float X = px(x);
                std::string lab = fmt_time(static_cast<int64_t>(x), f);
                float tw = text_w(lab, kFont * s);
                if (X - tw / 2 - last_x < 12 * s) continue;
                P.line(X, b.y0, X, b.y1, P.hair(), text.alpha(0.05f), b);
                P.text(X - tw / 2, b.y1 + 10 * s, lab, kFont * s, text.alpha(0.6f));
                last_x = X + tw / 2;
            }
        }
    }
    // the curve
    // each column's range as a vertical line, and one polyline through the columns' first and last values (a
    // polyline that doubles back on itself draws badly)
    double final_eq = p.v.back();
    Rgba curve = final_eq >= 0 ? kBuy : kSell;
    std::vector<ImVec2> pts;
    pts.reserve(cols.size() * 2);
    for (const Col& c : cols) {
        if (c.hi - c.lo > 0 && py(c.lo) - py(c.hi) > 1.0f) P.line(c.x, py(c.lo), c.x, py(c.hi), std::max(1.0f * s, P.hair()), curve, b);
        pts.push_back(ImVec2(c.x, py(c.first)));
        if (c.last != c.first) pts.push_back(ImVec2(c.x, py(c.last)));
    }
    P.polyline(pts, 1.4f * s, curve, b);

    // hover: the equity there, and the trade it is in
    if (hovered && b.in(mx, my) && !EV.moved) {
        P.line(mx, b.y0, mx, b.y1, P.hair(), text.alpha(0.3f), b);
        double x = xv(mx);
        int e = ev_episode_at(p, x);
        int64_t t;
        double eq;
        if (e >= 0) {
            const EquityPath::Episode& ep = p.episodes[e];
            size_t k;
            if (EV.mode == 0) {
                t = static_cast<int64_t>(std::llround(x));
                auto beg = p.t.begin();
                k = static_cast<size_t>(std::upper_bound(beg + ep.p0, beg + ep.p1, static_cast<int32_t>(t)) - beg);
                k = k > ep.p0 ? k - 1 : ep.p0;
            } else {
                double f = std::clamp((x - e - 0.05) / 0.9, 0.0, 1.0);
                k = ep.p0 + static_cast<size_t>(std::llround(f * (static_cast<double>(ep.p1) - 1 - ep.p0)));
                t = p.t[k];
            }
            eq = p.v[k];
        } else {
            t = static_cast<int64_t>(std::llround(x));
            auto it = std::upper_bound(p.episodes.begin(), p.episodes.end(), t, [](int64_t v, const EquityPath::Episode& q) { return v < q.t1; });
            eq = it == p.episodes.begin() ? 0.0 : (it - 1)->eq1;
        }
        std::vector<std::string> lines{fmt_time(t, "%a %Y-%m-%d %H:%M"), "Equity " + money_str(eq)};
        if (e >= 0) {
            const EquityPath::Episode& ep = p.episodes[e];
            int k = ev_trip_of(e);
            const RoundTrip& tr = trips[k];
            char buf[160];
            std::snprintf(buf, sizeof buf, "Trade %d: %s %d, %s to %s", k + 1, tr.side > 0 ? "long" : "short", tr.qty,
                          fmt_time(ep.t0, "%H:%M").c_str(), fmt_time(ep.t1, "%m-%d %H:%M").c_str());
            lines.push_back(buf);
            lines.push_back("Open P&L here " + money_str(eq - ep.eq0) + "   worst " + money_str(ep.lo - ep.eq0) + "   best " +
                            money_str(ep.hi - ep.eq0));
            lines.push_back("Result " + money_str(ep.eq1 - ep.eq0) + "   (click to open it on the chart)");
            P.dl->AddCircleFilled(ImVec2(o.x + mx, o.y + py(eq)), 3 * s, u32(text));
        }
        float tw = 0, lh = 15 * s;
        for (auto& l : lines) tw = std::max(tw, text_w(l, kFont * s));
        float bx = mx + 14 * s, by = b.y0 + 8 * s;
        if (bx + tw + 12 * s > b.x1) bx = mx - 14 * s - tw - 12 * s;
        P.round_rect(bx, by, tw + 12 * s, lh * lines.size() + 8 * s, 3 * s, {0.13f, 0.14f, 0.17f, 0.94f});
        for (size_t i = 0; i < lines.size(); ++i) P.text(bx + 6 * s, by + 4 * s + lh * (i + 0.5f), lines[i], kFont * s, text);
    }
    if (p.truncated) P.text(b.x0 + 6 * s, b.y1 - 10 * s, "recording stopped early (too many minutes in position)", kFont * s, kSell);
    ImGui::End();
}

// Price-axis easing: the fitted range jumps whenever a high or low scrolls in or out of view; the axis glides
// there instead. It snaps on a new session, a timeframe change or the first frame.
struct AxisAnim {
    bool init = false, moving = false;
    double lo = 0, hi = 1;
    int tf = -1;
    size_t cursor = 0;
    double dt = 0;
} Y;

bool chart_animate(double dt) {
    Y.dt = dt;
    if (Z.on) {
        double cur = current_span(), a = 1 - std::exp(-dt * 22.0);  // ~90% of the way in 0.1 s
        double next = std::exp(std::log(cur) + (std::log(Z.target) - std::log(cur)) * a);
        if (std::fabs(std::log(Z.target / next)) < 0.002) next = Z.target, Z.on = false;
        set_span(next);
    }
    if (g_pan_left != 0) {
        double step = g_pan_left * (1 - std::exp(-dt * 22.0));
        if (std::fabs(g_pan_left - step) < 0.01) step = g_pan_left;
        g_pan_left -= step;
        double before = g.xmin;
        pan_now(step);
        if (g.xmin == before) g_pan_left = 0;  // against the end of the data
    }
    return chart_animating();
}

bool chart_animating() { return Z.on || Y.moving || g_pan_left != 0; }

void chart_set_async(bool on) {
    g_async = on;
    if (on && !g_worker.on_done) g_worker.on_done = poke;  // a finished result redraws the chart
}

// ---------------------------------------------------------------- strategy plots
// A strategy's recorded ctx:plot values (StratTrace) as indicator-like results: one on the price pane and one per
// named pane, filled for the bars in view only. A value belongs to the chart bar holding the minute that closed its
// strategy bar; on a finer chart it carries forward until the strategy's next bar, so lines stay joined.
std::deque<ScriptDef> g_strat_defs;  // the results' definitions, rebuilt each frame

void add_strategy_plots(long vis0, long vis1) {
    g_strat_defs.clear();
    const StratTrace* tr = nullptr;
    const char* src = "";
    if (g.auto_trade && g.strat.running() && !g.strat_trace.plots.empty()) tr = &g.strat_trace, src = "replay";
    else if (g.bt_result.trace && !g.bt_result.trace->plots.empty()) tr = g.bt_result.trace.get(), src = "backtest";
    const Series& s = g.s;
    if (!g.strat_plots || !tr || s.n() == 0) return;
    // panes in order of first appearance; "" (the price chart) always first
    std::vector<std::string> panes{""};
    std::vector<int> pane_of(tr->plots.size()), local(tr->plots.size());
    for (size_t k = 0; k < tr->plots.size(); ++k) {
        const std::string& name = tr->plots[k].pane;
        auto it = std::find(panes.begin(), panes.end(), name);
        pane_of[k] = static_cast<int>(it - panes.begin());
        if (it == panes.end()) panes.push_back(name);
    }
    long a = std::max(0L, vis0 - 2), b = std::min(static_cast<long>(s.n()) - 1, vis1 + 2);
    if (b < a) return;
    long n = b - a + 1;
    std::vector<std::shared_ptr<IndOutput>> outs;
    for (size_t pi = 0; pi < panes.size(); ++pi) {
        ScriptDef& d = g_strat_defs.emplace_back();
        d.overlay = panes[pi].empty();
        for (size_t k = 0; k < tr->plots.size(); ++k) {
            if (pane_of[k] != static_cast<int>(pi)) continue;
            const PlotDef& p = tr->plots[k];
            local[k] = static_cast<int>(d.plots.size());
            d.plots.push_back(p);
            if (p.has_range) d.has_range = true, d.range_lo = p.range_lo, d.range_hi = p.range_hi;
            d.levels.insert(d.levels.end(), p.levels.begin(), p.levels.end());
        }
        auto out = std::make_shared<IndOutput>();
        out->x0 = s.x0 + a, out->n = n;
        out->plots.assign(d.plots.size(), Vec(n, NAN));
        outs.push_back(out);
    }
    // rows closed by now, from the last one before the view to the end of the view
    const int64_t now = g.now(), t_lo = static_cast<int64_t>(s.t[a]);
    const int64_t t_hi = b + 1 < static_cast<long>(s.n()) ? static_cast<int64_t>(s.t[b + 1]) : now;
    auto bucket = [&](int64_t t) {  // series index of the bar holding minute t, relative to a
        return static_cast<long>(std::upper_bound(s.t.begin(), s.t.end(), static_cast<double>(t)) - s.t.begin()) - 1 - a;
    };
    const std::vector<int32_t>& T = tr->t;
    size_t r = static_cast<size_t>(std::lower_bound(T.begin(), T.end(), static_cast<int32_t>(t_lo)) - T.begin());
    if (r > 0) --r;
    for (; r < T.size() && T[r] < t_hi && T[r] + 1 <= now; ++r) {
        long j = bucket(T[r]), jn = j + 1;
        bool next_shown = r + 1 < T.size() && T[r + 1] + 1 <= now;
        if (next_shown && tr->bar[r + 1] == tr->bar[r] + 1) jn = std::max(jn, bucket(T[r + 1]));
        else if (!next_shown && (r + 1 >= T.size() || tr->bar[r + 1] == tr->bar[r] + 1))
            jn = std::max(jn, n);  // the latest value shown: on to the forming bar
        if (jn <= 0 || j >= n) continue;
        for (size_t k = 0; k < tr->plots.size(); ++k) {
            float v = tr->v[k][r];
            if (!std::isfinite(v) || tr->plots[k].hold) continue;
            Vec& col = outs[pane_of[k]]->plots[local[k]];
            // lines run straight to the next bar's value; steps and histograms hold the value
            float v1 = next_shown && jn > j + 1 && tr->plots[k].style == PlotDef::Line ? tr->v[k][r + 1] : NAN;
            bool lerp = std::isfinite(v1) && tr->bar[r + 1] == tr->bar[r] + 1;
            for (long jj = std::max(0L, j); jj < std::min(jn, n); ++jj)
                col[jj] = lerp ? v + (v1 - v) * static_cast<double>(jj - j) / static_cast<double>(jn - j) : v;
        }
    }
    // held plots: each value lasts until the plot's next value, a nil (INFINITY), or the latest bar shown
    size_t r_end = r;  // rows [r_start, r_end) were in range
    size_t r_start = static_cast<size_t>(std::lower_bound(T.begin(), T.end(), static_cast<int32_t>(t_lo)) - T.begin());
    for (size_t k = 0; k < tr->plots.size(); ++k) {
        if (!tr->plots[k].hold) continue;
        const std::vector<float>& V = tr->v[k];
        Vec& col = outs[pane_of[k]]->plots[local[k]];
        long pj = 0;
        float pv = NAN;
        for (size_t q = r_start; q-- > 0 && r_start - q < 200000;)  // the value carried into the view
            if (!std::isnan(V[q])) {
                pv = V[q];
                break;
            }
        for (size_t q = r_start; q < r_end; ++q) {
            float v = V[q];
            if (std::isnan(v)) continue;
            long j = bucket(T[q]);
            if (std::isfinite(pv))
                for (long jj = std::max(0L, pj); jj < std::min(j, n); ++jj) col[jj] = pv;
            pv = v, pj = std::max(0L, j);
        }
        if (std::isfinite(pv))
            for (long jj = pj; jj < n; ++jj) col[jj] = pv;
    }
    auto mk = std::lower_bound(tr->marks.begin(), tr->marks.end(), static_cast<int32_t>(t_lo),
                               [](const StratTrace::Mark& m, int32_t t) { return m.t < t; });
    for (; mk != tr->marks.end() && mk->t < t_hi && mk->t + 1 <= now; ++mk) {
        long j = bucket(mk->t);
        if (j < 0 || j >= n) continue;
        outs[pane_of[mk->plot]]->markers.push_back({j, mk->price, mk->up, local[mk->plot]});
    }
    if (tr->truncated && !g_strat_defs[0].plots.empty()) outs[0]->notes.push_back({"recording stopped early (too many bars)", 0});
    for (size_t pi = 0; pi < panes.size(); ++pi) {
        if (g_strat_defs[pi].plots.empty()) continue;
        IndResult res;
        res.uid = -1 - static_cast<int>(pi), res.def = &g_strat_defs[pi], res.out = outs[pi];
        res.label = tr->name + (panes[pi].empty() ? "" : ": " + panes[pi]) + " (" + src + ")";
        res.col = {0.88f, 0.88f, 0.9f, 1};
        M.results.push_back(std::move(res));
        int idx = static_cast<int>(M.results.size()) - 1;
        if (panes[pi].empty()) {
            M.overlays.push_back(idx);
            continue;
        }
        const IndResult& rr = M.results.back();
        PaneModel pm;
        pm.price = false, pm.result = idx;
        if (rr.def->has_range) {
            pm.ymin = rr.def->range_lo, pm.ymax = rr.def->range_hi;
        } else {
            double lo = INFINITY, hi = -INFINITY;
            for (const Vec& y : rr.out->plots) {
                double p0, p1;
                fit(p0, p1, {&y}, 0.0, rr.out->x0);
                if (p0 != 0 || p1 != 1) lo = std::min(lo, p0), hi = std::max(hi, p1);
            }
            for (double lv : rr.def->levels) lo = std::min(lo, lv), hi = std::max(hi, lv);
            if (!std::isfinite(lo)) lo = 0, hi = 1;
            double pad = std::max((hi - lo) * 0.08, 1e-9);
            pm.ymin = lo - pad, pm.ymax = hi + pad;
        }
        M.panes.push_back(pm);
    }
}

void chart_prepare() {
    update_view();
    const Series& s = g.s;
    M.overlays.clear();
    M.panes.clear();
    M.results.clear();
    M.n = s.n();
    PaneModel price;
    fit(price.ymin, price.ymax, {&s.l, &s.h}, 0.0, s.x0);
    double pad = std::max((price.ymax - price.ymin) * 0.08, 2.0);
    price.ymin -= pad, price.ymax += pad;
    bool jump = g.cursor + 1 < Y.cursor || g.cursor > Y.cursor + 2000;  // new session / start here
    if (!Y.init || Y.tf != g.tf() || jump || Y.dt <= 0) {
        Y.lo = price.ymin, Y.hi = price.ymax, Y.moving = false;
    } else {
        double a = 1 - std::exp(-Y.dt * 16.0), range = price.ymax - price.ymin;
        Y.lo += (price.ymin - Y.lo) * a, Y.hi += (price.ymax - Y.hi) * a;
        Y.moving = std::fabs(Y.lo - price.ymin) + std::fabs(Y.hi - price.ymax) > range * 0.002;
        if (!Y.moving) Y.lo = price.ymin, Y.hi = price.ymax;
    }
    Y.init = true, Y.tf = g.tf(), Y.cursor = g.cursor, Y.dt = 0;
    price.ymin = Y.lo, price.ymax = Y.hi;
    M.panes.push_back(price);
    for (IndDone& done : g_worker.take()) {  // results from the worker that still match their indicator
        for (std::string& m : done.log) g_scripts.messages.push_back(std::move(m));
        auto it = g_cache.find(done.uid);
        if (it == g_cache.end()) continue;
        CachedResult& c = it->second;
        if (done.gen == c.gen && done.tf == c.tf && done.script == c.script && done.params == c.params && done.series > c.series)
            c.out = std::move(done.out), c.series = done.series;
    }
    long vis0, vis1;
    visible_range(vis0, vis1);
    for (const Ind& d : g.inds) {
        if (!d.on) continue;
        IndResult r;
        r.uid = d.uid, r.def = d.def(), r.label = d.label(), r.col = d.col;
        if (!r.def) {
            r.error = "script " + d.script + " not found";
        } else {
            CachedResult& c = g_cache[d.uid];
            int gen = g_scripts.generation();
            bool same = c.out && c.gen == gen && c.tf == g.tf() && c.script == d.script && c.params == d.params;
            // A stale result can stand in if it starts at or before the view and reaches into it: its newest bars may
            // lag while the replay plays faster than the worker computes, and catch up when it finishes.
            int64_t a0 = s.x0 + vis0;
            bool covers = same && c.out->x0 <= a0 && c.out->x0 + c.out->n > a0 + (vis1 - vis0) / 2;
            if (c.series != g.s_version && (!same || !g_async || !covers)) {
                auto out = std::make_shared<IndOutput>();  // a new object: earlier frames' results may still use the old
                run_indicator(*r.def, d.params, s, g.tf(), g.s_version, *out);
                c.out = std::move(out);
                c.series = g.s_version, c.gen = gen, c.tf = g.tf(), c.script = d.script, c.params = d.params;
            } else if (c.series != g.s_version && c.queued != g.s_version) {
                if (g_snap_version != g.s_version) g_snap = std::make_shared<Series>(s), g_snap_version = g.s_version;
                IndJob job;
                job.uid = d.uid, job.def = *r.def, job.gen = gen, job.params = d.params, job.tf = g.tf();
                job.series = g.s_version, job.s = g_snap;
                g_worker.submit(std::move(job));
                c.queued = g.s_version;
            }
            r.out = c.out;
            r.error = c.out->error.empty() ? r.def->error : c.out->error;
        }
        if (!r.error.empty() && g_errors[d.uid] != r.error) {  // report each new error once
            g_errors[d.uid] = r.error;
            g.broker.log.push_back(r.label + ": " + r.error.substr(0, r.error.find('\n')));
            g_scripts.messages.push_back(r.error);
        }
        M.results.push_back(std::move(r));
        int idx = static_cast<int>(M.results.size()) - 1;
        const IndResult& res = M.results.back();
        if (!res.def || res.def->overlay) {
            M.overlays.push_back(idx);
            continue;
        }
        PaneModel pm;
        pm.price = false, pm.result = idx;
        if (res.def->has_range) {
            pm.ymin = res.def->range_lo, pm.ymax = res.def->range_hi;
        } else {
            std::vector<const Vec*> ys;
            for (size_t k = 0; k < res.def->plots.size(); ++k)
                if (res.def->plots[k].style != PlotDef::Markers && k < res.out->plots.size()) ys.push_back(&res.out->plots[k]);
            double lo = INFINITY, hi = -INFINITY;
            for (const Vec* y : ys) {
                double a, b;
                fit(a, b, {y}, 0.0, res.out->x0);
                if (a != 0 || b != 1) lo = std::min(lo, a), hi = std::max(hi, b);
            }
            if (!std::isfinite(lo)) lo = 0, hi = 1;
            if (res.def->zero_based) lo = std::min(lo, 0.0);
            double pad = std::max((hi - lo) * 0.08, 1e-9);
            pm.ymin = res.def->zero_based && lo == 0 ? 0 : lo - pad, pm.ymax = hi + pad;
        }
        M.panes.push_back(pm);
    }
    add_strategy_plots(vis0, vis1);
}

