#include "strategy.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

#include "civil.h"
#include "datafeed.h"
#include "lua.hpp"

namespace {

template <int (StrategyRun::*F)(lua_State*)>
int bound(lua_State* L) {
    return (static_cast<StrategyRun*>(lua_touserdata(L, lua_upvalueindex(1)))->*F)(L);
}

int64_t session_of(int64_t t) { return floor_div(t + 360, 1440); }  // Globex session: 18:00 starts the next

std::string clock(int64_t t) {
    int64_t day = floor_div(t, 1440), tod = t - day * 1440;
    int y, m, d;
    civil_from_days(day, y, m, d);
    char b[32];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", y, m, d, static_cast<int>(tod / 60), static_cast<int>(tod % 60));
    return b;
}

const char* const kBarKeys[7] = {"open", "high", "low", "close", "volume", "time", "adj"};

const char* type_name(OrderType t) { return t == OrderType::Market ? "market" : t == OrderType::Limit ? "limit" : "stop"; }

}  // namespace

// ---------------------------------------------------------------- run
bool StrategyRun::start(lua_State* L, const ScriptDef& def, const Params& p, Broker* broker, const Market* m,
                        const Agg* agg, size_t at, std::vector<std::string>* log, int64_t trade_from) {
    stop();
    error_.clear();
    L_ = L, b_ = broker, m_ = m, agg_ = def.timeframe > 1 ? agg : nullptr, log_ = log, name_ = def.name, i_ = at;
    trade_from_ = trade_from, tf_ = def.timeframe;
    if (def.ref < 0) return fail(def.error.empty() ? "the strategy did not load" : def.error), false;
    lua_rawgeti(L, LUA_REGISTRYINDEX, def.ref);
    ref_ = luaL_ref(L, LUA_REGISTRYINDEX);  // our own reference: survives a script reload
    push_params(L, def, p);
    p_ref_ = luaL_ref(L, LUA_REGISTRYINDEX);

    lua_newtable(L);  // core: the C functions behind ctx (prelude.lua's __make_ctx)
    const std::pair<const char*, lua_CFunction> fns[] = {
        {"get", bound<&StrategyRun::get_bar>},          {"count", bound<&StrategyRun::count>},
        {"now", bound<&StrategyRun::now>},              {"position", bound<&StrategyRun::position>},
        {"last", bound<&StrategyRun::last>},            {"submit", bound<&StrategyRun::submit>},
        {"cancel", bound<&StrategyRun::cancel>},        {"cancel_all", bound<&StrategyRun::cancel_all>},
        {"modify", bound<&StrategyRun::modify>},        {"orders", bound<&StrategyRun::orders>},
        {"log", bound<&StrategyRun::log>},              {"point_value", bound<&StrategyRun::point_value>},
        {"trading", bound<&StrategyRun::is_trading>},   {"open_next", bound<&StrategyRun::open_next>},
        {"bar_end", bound<&StrategyRun::bar_end>},      {"adj", bound<&StrategyRun::roll_adj>},
        {"plot", bound<&StrategyRun::plot>},            {"marker", bound<&StrategyRun::marker>}};
    for (auto& [name, fn] : fns) {
        lua_pushlightuserdata(L, this);
        lua_pushcclosure(L, fn, 1);
        lua_setfield(L, -2, name);
    }
    lua_getglobal(L, "__make_ctx");
    lua_insert(L, -2);
    std::string err;
    if (!call_script(L, 1, 1, err)) return fail(err), false;
    ctx_ref_ = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref_);
    lua_getfield(L, -1, "on_bar");
    on_bar_ref_ = lua_isfunction(L, -1) ? luaL_ref(L, LUA_REGISTRYINDEX) : (lua_pop(L, 1), -1);
    lua_pop(L, 1);
    lua_createtable(L, 7, 0);
    for (int k = 0; k < 7; ++k) lua_pushstring(L, kBarKeys[k]), lua_rawseti(L, -2, k + 1);
    keys_ref_ = luaL_ref(L, LUA_REGISTRYINDEX);

    if (agg_) {  // the last strategy bar that has fully closed at minute `at`
        long b = static_cast<long>(agg_->bucket_of(at));
        bool last_minute = static_cast<size_t>(b + 1) < agg_->first.size() && agg_->first[b + 1] == static_cast<int64_t>(at + 1);
        done_ = last_minute ? b : b - 1;
    } else {
        done_ = static_cast<long>(at);
    }
    session_ = session_of(m->t[at]);
    fills_seen_ = broker->fills.size();
    if (trace_) trace_->reset(def.name, def.plots);
    if (!call("init", 0) || !call("on_day", 0)) return false;
    return true;
}

void StrategyRun::stop() {
    if (L_) {
        for (int* r : {&ref_, &ctx_ref_, &p_ref_, &on_bar_ref_, &keys_ref_}) {
            if (*r >= 0) luaL_unref(L_, LUA_REGISTRYINDEX, *r);
            *r = -2;
        }
    }
    ref_ = ctx_ref_ = p_ref_ = on_bar_ref_ = keys_ref_ = -2;
}

void StrategyRun::fail(const std::string& e) {
    error_ = e;
    if (log_) log_->push_back(name_ + " stopped: " + e);
}

// def[fn](ctx, p, <nargs values already pushed>); a missing optional function is fine.
bool StrategyRun::call(const char* fn, int nargs) {
    if (!running()) {
        lua_pop(L_, nargs);
        return false;
    }
    int base = lua_gettop(L_) - nargs;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref_);
    lua_getfield(L_, -1, fn);
    lua_remove(L_, -2);
    if (!lua_isfunction(L_, -1)) {
        lua_settop(L_, base);
        return true;
    }
    lua_insert(L_, base + 1);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ctx_ref_);
    lua_insert(L_, base + 2);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, p_ref_);
    lua_insert(L_, base + 3);
    std::string err;
    set_script_deadline(L_, 1.0);
    bool ok = call_script(L_, nargs + 2, 0, err);
    lua_settop(L_, base);
    if (!ok) fail(err);
    return ok;
}

void StrategyRun::after_minute(size_t i) {
    if (!running()) return;
    i_ = i;
    for (; fills_seen_ < b_->fills.size() && running(); ++fills_seen_) {
        const Fill& f = b_->fills[fills_seen_];
        lua_createtable(L_, 0, 6);
        lua_pushinteger(L_, f.side), lua_setfield(L_, -2, "side");
        lua_pushinteger(L_, f.qty), lua_setfield(L_, -2, "qty");
        lua_pushnumber(L_, f.price), lua_setfield(L_, -2, "price");
        lua_pushinteger(L_, f.time), lua_setfield(L_, -2, "time");
        lua_pushstring(L_, f.why.c_str()), lua_setfield(L_, -2, "why");
        lua_pushboolean(L_, f.protective), lua_setfield(L_, -2, "protective");
        call("on_fill", 1);
    }
    int64_t s = session_of(m_->t[i]);
    if (s != session_) {
        session_ = s;
        if (!call("on_day", 0)) return;
    }
    long b;
    bool closed;
    if (agg_) {
        b = static_cast<long>(agg_->bucket_of(i));
        closed = static_cast<size_t>(b + 1) < agg_->first.size() ? agg_->first[b + 1] == static_cast<int64_t>(i + 1) : false;
    } else {
        b = static_cast<long>(i), closed = true;
    }
    if (!closed || b <= done_) return;
    done_ = b;
    if (on_bar_ref_ < 0 || !running()) return;
    // on_bar(ctx, p, bar), pushed in call order; this runs once per bar, so field names come from keys_ref_
    // (no C-string lookups) and the function was looked up at start.
    int base = lua_gettop(L_);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, on_bar_ref_);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ctx_ref_);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, p_ref_);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, keys_ref_);
    int keys = lua_gettop(L_);
    lua_createtable(L_, 0, 7);
    double v[5];
    int64_t t;
    if (agg_) {
        const Agg& a = *agg_;
        v[0] = a.o[b], v[1] = a.h[b], v[2] = a.l[b], v[3] = a.c[b], v[4] = a.v[b], t = a.t[b];
    } else {
        const Market& m = *m_;
        v[0] = m.o[b], v[1] = m.h[b], v[2] = m.l[b], v[3] = m.c[b], v[4] = m.v[b], t = m.t[b];
    }
    for (int k = 0; k < 7; ++k) {
        lua_rawgeti(L_, keys, k + 1);
        if (k < 5) lua_pushnumber(L_, v[k]);
        else if (k == 5) lua_pushinteger(L_, t);
        else lua_pushnumber(L_, m_->adj[i]);  // roll adjustment: price - adj is continuous
        lua_rawset(L_, -3);
    }
    lua_remove(L_, keys);
    std::string err;
    set_script_deadline(L_, 1.0);
    bool ok = call_script(L_, 3, 0, err);
    lua_settop(L_, base);
    if (!ok) fail(err);
}

// ---------------------------------------------------------------- plots
namespace {
constexpr size_t kMaxTraceRows = 12'000'000, kMaxTraceMarks = 2'000'000;  // about 50-150 MB at most
constexpr size_t kMaxPathPoints = 30'000'000;
}  // namespace

void StratTrace::reset(const std::string& strategy, const std::vector<PlotDef>& p) {
    name = strategy, plots = p;
    t.clear(), bar.clear(), marks.clear(), truncated = false;
    v.assign(plots.size(), {});
}

int EquityPath::episode_of(int64_t time) const {
    auto it = std::upper_bound(episodes.begin(), episodes.end(), time, [](int64_t x, const Episode& e) { return x < e.t0; });
    if (it == episodes.begin()) return -1;
    --it;
    return time <= it->t1 ? static_cast<int>(it - episodes.begin()) : -1;
}

int StrategyRun::plot_index(lua_State* L, int arg) {
    const char* name = luaL_checkstring(L, arg);
    if (trace_)
        for (size_t k = 0; k < trace_->plots.size(); ++k)
            if (trace_->plots[k].name == name) return static_cast<int>(k);
    if (trace_) luaL_error(L, "no plot named '%s' (declare it in the strategy's plots)", name);
    return -1;
}

size_t StrategyRun::trace_row() {
    StratTrace& tr = *trace_;
    int32_t bar = static_cast<int32_t>(done_);
    if (!tr.bar.empty() && tr.bar.back() == bar) return tr.bar.size() - 1;
    if (tr.t.size() >= kMaxTraceRows) {
        if (!tr.truncated && log_) log_->push_back(name_ + ": plots stop here (too many bars recorded)");
        tr.truncated = true;
        return SIZE_MAX;
    }
    tr.t.push_back(static_cast<int32_t>(m_->t[i_]));
    tr.bar.push_back(bar);
    for (auto& col : tr.v) col.push_back(NAN);
    return tr.t.size() - 1;
}

// ctx:plot(name, value): the value at the strategy bar that just closed (nil: none).
int StrategyRun::plot(lua_State* L) {
    int k = plot_index(L, 1);
    if (k < 0) return 0;
    bool none = lua_isnoneornil(L, 2);
    if (none && !trace_->plots[k].hold) return 0;
    double v = none ? INFINITY : luaL_checknumber(L, 2);  // held plots: INFINITY ends the held value
    size_t r = trace_row();
    if (r == SIZE_MAX) return 0;
    if (none) return trace_->v[k][r] = INFINITY, 0;
    if (trace_->plots[k].continuous) v += m_->adj[i_];
    trace_->v[k][r] = static_cast<float>(v);
    return 0;
}

// ctx:marker(price, "up" | "down", plot): a triangle at the strategy bar that just closed.
int StrategyRun::marker(lua_State* L) {
    double price = luaL_checknumber(L, 1);
    std::string dir = luaL_checkstring(L, 2);
    int k = plot_index(L, 3);
    if (k < 0) return 0;
    if (trace_->marks.size() >= kMaxTraceMarks) return trace_->truncated = true, 0;
    if (trace_->plots[k].continuous) price += m_->adj[i_];
    trace_->marks.push_back({static_cast<int32_t>(m_->t[i_]), static_cast<float>(price), static_cast<int16_t>(k), dir == "up"});
    return 0;
}

// ---------------------------------------------------------------- bindings
int StrategyRun::get_bar(lua_State* L) {
    long k = static_cast<long>(luaL_checkinteger(L, -2)), f = static_cast<long>(luaL_checkinteger(L, -1));
    long idx = done_ - k;
    if (k < 0 || idx < 0) return lua_pushnil(L), 1;
    if (agg_) {
        const Agg& a = *agg_;
        const std::vector<double>* cols[] = {&a.o, &a.h, &a.l, &a.c, &a.v};
        if (f == 6) lua_pushinteger(L, a.t[idx]);
        else if (f >= 1 && f <= 5) lua_pushnumber(L, (*cols[f - 1])[idx]);
        else lua_pushnil(L);
    } else {
        const Market& m = *m_;
        const std::vector<float>* cols[] = {&m.o, &m.h, &m.l, &m.c, &m.v};
        if (f == 6) lua_pushinteger(L, m.t[idx]);
        else if (f >= 1 && f <= 5) lua_pushnumber(L, (*cols[f - 1])[idx]);
        else lua_pushnil(L);
    }
    return 1;
}

int StrategyRun::count(lua_State* L) { return lua_pushinteger(L, done_ + 1), 1; }
int StrategyRun::now(lua_State* L) { return lua_pushinteger(L, m_->t[i_] + 1), 1; }
int StrategyRun::last(lua_State* L) { return lua_pushnumber(L, m_->c[i_]), 1; }
int StrategyRun::point_value(lua_State* L) { return lua_pushnumber(L, b_->mult), 1; }

int StrategyRun::is_trading(lua_State* L) { return lua_pushboolean(L, trading()), 1; }
int StrategyRun::roll_adj(lua_State* L) { return lua_pushnumber(L, m_->adj[i_]), 1; }

// End of the last closed strategy bar (New York minutes).
int StrategyRun::bar_end(lua_State* L) {
    if (done_ < 0) return lua_pushnil(L), 1;
    int64_t start = agg_ ? agg_->t[done_] : m_->t[done_];
    return lua_pushinteger(L, tf_ >= 1440 ? m_->t[i_] + 1 : start + tf_), 1;
}

// Whether trading continues straight after the last closed bar (the exchange calendar: false before the
// daily break, weekends, holidays and early closes).
int StrategyRun::open_next(lua_State* L) {
    if (done_ < 0 || i_ + 1 >= m_->size()) return lua_pushboolean(L, 0), 1;
    int64_t start = agg_ ? agg_->t[done_] : m_->t[done_];
    int64_t end = tf_ >= 1440 ? m_->t[i_] + 1 : start + tf_;
    return lua_pushboolean(L, m_->t[i_ + 1] == end), 1;
}

int StrategyRun::position(lua_State* L) {
    lua_pushinteger(L, b_->pos);
    lua_pushnumber(L, b_->avg);
    lua_pushnumber(L, b_->unrealized(m_->c[i_]));
    lua_pushnumber(L, b_->realized - b_->fees);
    return 4;
}

int StrategyRun::submit(lua_State* L) {
    int side = luaL_checkinteger(L, 1) > 0 ? 1 : -1;
    int qty = static_cast<int>(luaL_checkinteger(L, 2));
    std::string kind = luaL_checkstring(L, 3);
    double price = luaL_optnumber(L, 4, 0), sl = luaL_optnumber(L, 5, 0), tp = luaL_optnumber(L, 6, 0);
    bool at_close = lua_toboolean(L, 7);
    double slip = luaL_optnumber(L, 8, -1), risk = luaL_optnumber(L, 9, 0);
    if (qty <= 0) return luaL_error(L, "order quantity must be at least 1");
    if (!trading()) return lua_pushnil(L), 1;  // warm-up: no orders yet
    Order o;
    o.side = side, o.qty = qty, o.born = i_, o.slip_pts = slip;
    o.type = kind == "limit" ? OrderType::Limit : kind == "stop" ? OrderType::Stop : OrderType::Market;
    if (o.type != OrderType::Market) {
        if (!(price > 0)) return luaL_error(L, "%s order needs a price", kind.c_str());
        o.price = std::round(price / kTick) * kTick;
    }
    o.stop_pts = std::max(0.0, sl), o.target_pts = std::max(0.0, tp), o.risk_pts = std::max(0.0, risk);
    if (at_close && o.type == OrderType::Market) {  // LEAN-style: at the signal bar's close, plus slippage
        double s = slip >= 0 ? slip : b_->slip_ticks * kTick;
        int64_t when = m_->t[i_] + 1;  // the bar's end, even when its last minute had no trades
        if (agg_ && done_ >= 0 && tf_ < 1440) when = std::max(when, agg_->t[done_] + tf_);
        return lua_pushinteger(L, b_->fill_now(o, m_->c[i_] + side * s, when)), 1;
    }
    return lua_pushinteger(L, b_->submit(o)), 1;
}

int StrategyRun::cancel(lua_State* L) {
    b_->cancel(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

int StrategyRun::cancel_all(lua_State*) {
    b_->cancel_all();
    return 0;
}

int StrategyRun::modify(lua_State* L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    double price = luaL_checknumber(L, 2);
    for (Order& o : b_->orders)
        if (o.id == id && o.type != OrderType::Market && price > 0) {
            o.price = std::round(price / kTick) * kTick;
            return lua_pushboolean(L, 1), 1;
        }
    return lua_pushboolean(L, 0), 1;
}

int StrategyRun::orders(lua_State* L) {
    lua_createtable(L, static_cast<int>(b_->orders.size()), 0);
    int k = 1;
    for (const Order& o : b_->orders) {
        lua_createtable(L, 0, 6);
        lua_pushinteger(L, o.id), lua_setfield(L, -2, "id");
        lua_pushinteger(L, o.side), lua_setfield(L, -2, "side");
        lua_pushstring(L, type_name(o.type)), lua_setfield(L, -2, "type");
        lua_pushnumber(L, o.price), lua_setfield(L, -2, "price");
        lua_pushinteger(L, o.qty), lua_setfield(L, -2, "qty");
        lua_pushboolean(L, o.reduce_only), lua_setfield(L, -2, "protective");
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

int StrategyRun::log(lua_State* L) {
    if (log_) {
        log_->push_back(clock(m_->t[i_] + 1) + "  " + luaL_checkstring(L, 1));
        if (log_->size() > 5000) log_->erase(log_->begin(), log_->begin() + 1000);
    }
    return 0;
}

// ---------------------------------------------------------------- backtest
void Backtest::start(const ScriptDef& def, const Params& p, const Market* m, int64_t from, int64_t to, const Broker& settings,
                     bool qc_rolls) {
    cancel();
    Broker b;
    b.mult = settings.mult, b.commission = settings.commission, b.slip_ticks = settings.slip_ticks;
    b.fee_schedule = settings.fee_schedule;
    b.limit_touch = settings.limit_touch;
    {
        std::lock_guard<std::mutex> l(mu_);
        result_ = {};
    }
    progress_ = 0, cancel_ = false, running_ = true;
    ++runs_;
    ScriptDef copy = def;
    copy.ref = -1;
    th_ = std::thread(&Backtest::run, this, copy, p, m, from, to, b, qc_rolls);
}

void Backtest::cancel() {
    cancel_ = true;
    if (th_.joinable()) th_.join();
    running_ = false;
}

BacktestResult Backtest::result() const {
    std::lock_guard<std::mutex> l(mu_);
    return result_;
}

void Backtest::run(ScriptDef def, Params p, const Market* m, int64_t from, int64_t to, Broker b, bool qc_rolls) {
    BacktestResult r;
    r.strategy = def.name;
    r.qc_rolls = qc_rolls;
    r.costs = b.cost_summary();
    Market qc;
    if (qc_rolls) {
        qc = qc_roll_schedule(*m);
        m = &qc;
    }
    std::string err;
    lua_State* L = new_script_state(err);
    set_script_sink(L, &r.log);
    auto finish = [&] {
        close_script_state(L);
        {
            std::lock_guard<std::mutex> l(mu_);
            result_ = std::move(r);
        }
        running_ = false;
        if (on_progress) on_progress();
    };
    if (!err.empty() || !load_script(L, def)) {
        r.error = err.empty() ? def.error : err;
        return finish();
    }
    r.params = script_label(L, def, p);
    int64_t warm_from = from - static_cast<int64_t>(def.warmup_days) * 1440;
    size_t iw = static_cast<size_t>(std::lower_bound(m->t.begin(), m->t.end(), warm_from) - m->t.begin());
    size_t i0 = static_cast<size_t>(std::lower_bound(m->t.begin(), m->t.end(), from) - m->t.begin());
    size_t i1 = static_cast<size_t>(std::lower_bound(m->t.begin(), m->t.end(), to) - m->t.begin());
    if (i1 <= i0 + 1) {
        r.error = "no data in that date range";
        return finish();
    }
    Agg agg;
    if (def.timeframe > 1) agg.build(*m, def.timeframe);
    auto trace = std::make_shared<StratTrace>();
    auto path = std::make_shared<EquityPath>();
    StrategyRun run;
    run.set_trace(trace.get());
    if (!run.start(L, def, p, &b, m, def.timeframe > 1 ? &agg : nullptr, iw, &r.log, from)) {
        r.error = run.error();
        return finish();
    }
    for (size_t k = iw + 1; k <= i0 && k < m->size() && run.running() && !cancel_; ++k) run.after_minute(k);  // warm-up
    size_t i = i0 + 1;
    int gaps = 0;
    // equity inside trades: a point when a position opens (its first fill, at the equity before), then at each
    // minute's close until it is flat again
    EquityPath& P = *path;
    auto closed_eq = [&] { return b.realized - b.fees; };
    double eq_before = 0;
    bool in_pos = false;
    size_t trips_seen = 0;
    int64_t since = 0;               // pos_since of the open episode
    auto open_episode = [&](int64_t t0, float e) {
        P.episodes.push_back({static_cast<uint32_t>(P.t.size()), 0, static_cast<int32_t>(t0), 0, e, e, e, e});
        P.t.push_back(static_cast<int32_t>(t0)), P.v.push_back(e);
    };
    auto point = [&](int64_t t, float e) {
        P.t.push_back(static_cast<int32_t>(t)), P.v.push_back(e);
        EquityPath::Episode& ep = P.episodes.back();
        ep.lo = std::min(ep.lo, e), ep.hi = std::max(ep.hi, e);
    };
    auto close_episode = [&](int64_t t, float e) {
        EquityPath::Episode& ep = P.episodes.back();
        ep.p1 = static_cast<uint32_t>(P.t.size()), ep.t1 = static_cast<int32_t>(t), ep.eq1 = e;
    };
    auto record = [&](size_t k) {
        if (P.truncated) return;
        if (P.t.size() >= kMaxPathPoints) {
            P.truncated = true;
            r.log.push_back("equity inside trades: stopped recording (too many minutes in position)");
            return;
        }
        int64_t t = m->t[k] + 1;
        bool traded = b.trips.size() > trips_seen;
        if (!in_pos && b.pos == 0) {
            if (traded) {  // in and out within the minute
                open_episode(std::min(b.trips[trips_seen].t_in, t), static_cast<float>(eq_before));
                float e = static_cast<float>(closed_eq());
                point(t, e);
                close_episode(t, e);
            }
            trips_seen = b.trips.size();
            eq_before = closed_eq();
            return;
        }
        float e = static_cast<float>(closed_eq() + b.unrealized(m->c[k]));
        if (!in_pos) {  // opened during minute k
            in_pos = true, since = b.pos_since;
            open_episode(b.pos_since, static_cast<float>(eq_before));
        } else if (b.pos != 0 && b.pos_since != since) {  // closed and reopened, or flipped, within the minute
            float mid = static_cast<float>(closed_eq());
            point(t, mid);
            close_episode(t, mid);
            open_episode(t, mid);
            since = b.pos_since;
        }
        point(t, e);
        if (b.pos == 0) {
            in_pos = false;
            close_episode(t, e);
            eq_before = closed_eq();
        }
        trips_seen = b.trips.size();
    };
    for (; i < i1 && !cancel_; ++i) {
        int64_t gap_from = m->t[i - 1] + 1, gap_to = m->t[i];
        bool usual = gap_from % 1440 == 17 * 60 && gap_to % 1440 == 18 * 60;  // the daily break, weekends
        if (b.pos != 0 && gap_to - gap_from >= 30 && !usual && ++gaps <= 50)  // early closes, holidays, data holes
            r.log.push_back(clock(m->t[i - 1] + 1) + "  position held across a " + std::to_string(m->t[i] - m->t[i - 1] - 1) +
                            "-minute gap in the data (to " + clock(m->t[i]) + ")");
        float d = m->adj[i] - m->adj[i - 1];
        if (d != 0) b.roll(d, m->t[i]);
        b.on_bar(*m, i);
        run.after_minute(i);
        record(i);
        if (!run.running()) break;
        if ((i & 4095) == 0) {
            progress_ = static_cast<double>(i - i0) / static_cast<double>(i1 - i0);
            if (on_progress) on_progress();
        }
    }
    if (!run.error().empty()) r.error = run.error();
    if (cancel_) r.error = "stopped";
    run.stop();
    if (b.pos != 0 && i < m->size()) {  // close what's still open at the next minute's open
        b.cancel_all();
        Order o;
        o.side = b.pos > 0 ? -1 : 1, o.qty = std::abs(b.pos), o.born = i - 1;
        b.submit(o);
        float d = m->adj[i] - m->adj[i - 1];
        if (d != 0) b.roll(d, m->t[i]);
        b.on_bar(*m, i);
        record(i);
        r.log.push_back("open position closed at the end of the test");
    }
    if (in_pos && !P.episodes.empty()) {  // still open (no data after the test): end the episode where it is
        EquityPath::Episode& ep = P.episodes.back();
        ep.p1 = static_cast<uint32_t>(P.t.size()), ep.t1 = P.t.back(), ep.eq1 = P.v.back();
    }
    r.from = m->t[i0], r.to = m->t[std::min(i, m->size() - 1)];
    P.from = r.from, P.to = r.to;
    r.path = path;
    if (!def.plots.empty()) r.trace = trace;
    r.trips = b.trips;
    double eq = 0;
    for (const RoundTrip& t : r.trips) r.equity.push_back(eq += t.pnl);
    r.stats = compute_stats(r.trips, *m, i0, std::min(i, i1));
    r.stats.fees = b.fees;
    progress_ = 1;
    finish();
}

BacktestStats compute_stats(const std::vector<RoundTrip>& trips, const Market& m, size_t i0, size_t i1) {
    BacktestStats s;
    double eq = 0, peak = 0, minutes = 0;
    int consec = 0;
    std::map<int64_t, double> daily, daily_r;
    double req = 0, rpeak = 0;
    int beyond2 = 0;
    for (const RoundTrip& t : trips) {
        if (t.risk_pts > 0) {
            ++s.r_trades, s.r_total += t.r;
            if (t.r > 0) ++s.r_wins, s.r_win += t.r;
            else s.r_loss += t.r;
            s.r_best = std::max(s.r_best, t.r), s.r_worst = std::min(s.r_worst, t.r), beyond2 += t.r < -2;
            req += t.r, rpeak = std::max(rpeak, req), s.r_max_dd = std::max(s.r_max_dd, rpeak - req);
            daily_r[session_of(t.t_out)] += t.r;
        }
        ++s.trades;
        s.net += t.pnl;
        if (t.pnl > 0) ++s.wins, s.gross_win += t.pnl, consec = 0;
        else s.gross_loss -= t.pnl, s.max_consec_losses = std::max(s.max_consec_losses, ++consec);
        s.largest_win = std::max(s.largest_win, t.pnl), s.largest_loss = std::min(s.largest_loss, t.pnl);
        eq += t.pnl, peak = std::max(peak, eq), s.max_dd = std::max(s.max_dd, peak - eq);
        minutes += static_cast<double>(t.t_out - t.t_in);
        daily[session_of(t.t_out)] += t.pnl;
    }
    s.avg_minutes = s.trades ? minutes / s.trades : 0;
    // every session in the range counts, with 0 on days without trades
    std::vector<double> days, days_r;
    int64_t last = INT64_MIN;
    for (size_t i = i0; i < i1 && i < m.size(); ++i) {
        int64_t d = session_of(m.t[i]);
        if (d == last) continue;
        last = d;
        auto it = daily.find(d);
        days.push_back(it == daily.end() ? 0.0 : it->second);
        auto ir = daily_r.find(d);
        days_r.push_back(ir == daily_r.end() ? 0.0 : ir->second);
    }
    s.days = static_cast<int>(days.size());
    auto sharpe = [](const std::vector<double>& v) {
        if (v.size() < 2) return 0.0;
        double mean = 0, var = 0;
        for (double x : v) mean += x;
        mean /= v.size();
        for (double x : v) var += (x - mean) * (x - mean);
        double sd = std::sqrt(var / (v.size() - 1));
        return sd > 0 ? mean / sd * std::sqrt(252.0) : 0.0;
    };
    s.sharpe = sharpe(days);
    if (s.r_trades) {
        s.r_sharpe = sharpe(days_r);
        int losses = s.r_trades - s.r_wins;
        s.r_win = s.r_wins ? s.r_win / s.r_wins : 0, s.r_loss = losses ? s.r_loss / losses : 0;
        s.r_beyond2 = 100.0 * beyond2 / s.r_trades;
    }
    int up = 0;
    for (auto& [d, v] : daily) up += v > 0;
    s.pct_days_up = daily.empty() ? 0 : 100.0 * up / daily.size();
    return s;
}

bool export_trips_csv(const fs::path& path, const std::vector<RoundTrip>& trips) {
    std::FILE* f = open_file(path, "w");
    if (!f) return false;
    std::fprintf(f, "entry_time,exit_time,side,qty,entry,exit,pnl_usd,fee_usd,risk_pts,r\n");
    for (const RoundTrip& r : trips) {
        std::fprintf(f, "%s,%s,%s,%d,%.2f,%.2f,%.2f,%.2f,", clock(r.t_in).c_str(), clock(r.t_out).c_str(),
                     r.side > 0 ? "long" : "short", r.qty, r.p_in, r.p_out, r.pnl, r.fee);
        if (r.risk_pts > 0) std::fprintf(f, "%.4f,%.4f\n", r.risk_pts, r.r);
        else std::fprintf(f, ",\n");
    }
    return std::fclose(f) == 0;
}
