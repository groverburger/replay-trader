// Automated strategies (Lua, see script.h): a StrategyRun drives one strategy against a paper broker, minute
// by minute, either live in the replay or inside a Backtest on its own thread. A strategy sees only bars that
// have closed, on its own timeframe, and its orders fill from the next minute on, exactly like manual orders.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "broker.h"
#include "market.h"
#include "script.h"

// What a strategy drew with ctx:plot / ctx:marker, one row per strategy bar it plotted on. Values are in traded
// prices (continuous plots have the roll adjustment added back when recorded), so they line up with the chart.
struct StratTrace {
    std::string name;                    // the strategy's name
    std::vector<PlotDef> plots;          // its plots, copied when it started
    std::vector<int32_t> t;              // per row: start time of the minute that closed the strategy bar
    std::vector<int32_t> bar;            // per row: strategy bar number (consecutive rows join up on finer charts)
    std::vector<std::vector<float>> v;   // per plot, per row (NaN: no value)
    struct Mark {
        int32_t t;
        float price;
        int16_t plot;
        bool up;
    };
    std::vector<Mark> marks;
    bool truncated = false;              // stopped recording at the size limit
    void reset(const std::string& strategy, const std::vector<PlotDef>& p);
};

// A backtest's equity marked to market at each minute's close while a position is open: the inside of each trade.
// Equity is cumulative $ after commission (realized - fees + open P&L), starting at 0.
struct EquityPath {
    std::vector<int32_t> t;              // minute (New York) the value was taken at the end of
    std::vector<float> v;
    struct Episode {                     // flat -> position -> flat: points [p0, p1), from t0 to t1
        uint32_t p0, p1;
        int32_t t0, t1;
        float eq0, eq1;                  // equity before and after
        float lo, hi;                    // lowest and highest equity inside
    };
    std::vector<Episode> episodes;
    int64_t from = 0, to = 0;            // the test's span
    bool truncated = false;
    int episode_of(int64_t t) const;     // the episode spanning time t, or -1
};

class StrategyRun {
public:
    // `agg` is the strategy timeframe's aggregation of `m` (nullptr for 1-minute strategies). Calls init and
    // on_day at minute `at` (the bar just revealed). Orders are refused until a minute closes at or after
    // `trade_from` (the warm-up). Returns false (with error()) if the script fails.
    bool start(lua_State* L, const ScriptDef& def, const Params& p, Broker* broker, const Market* m, const Agg* agg,
               size_t at, std::vector<std::string>* log, int64_t trade_from = INT64_MIN);
    bool trading() const { return m_->t[i_] + 1 >= trade_from_; }
    // After the broker has processed minute i: fills, then on_day / on_bar when a strategy bar closed.
    void after_minute(size_t i);
    void stop();
    // Records ctx:plot / ctx:marker into `tr` (reset at the next start), or nothing with nullptr.
    void set_trace(StratTrace* tr) { trace_ = tr; }
    bool running() const { return ref_ != -2 && error_.empty(); }
    const std::string& error() const { return error_; }
    const std::string& name() const { return name_; }

    // used by the Lua bindings
    int get_bar(lua_State* L);
    int count(lua_State* L);
    int now(lua_State* L);
    int position(lua_State* L);
    int last(lua_State* L);
    int submit(lua_State* L);
    int cancel(lua_State* L);
    int cancel_all(lua_State* L);
    int modify(lua_State* L);
    int orders(lua_State* L);
    int log(lua_State* L);
    int point_value(lua_State* L);
    int is_trading(lua_State* L);
    int open_next(lua_State* L);
    int bar_end(lua_State* L);
    int roll_adj(lua_State* L);
    int plot(lua_State* L);
    int marker(lua_State* L);

private:
    bool call(const char* fn, int nargs);  // def[fn](ctx, p, ...) with nargs extra values on the stack
    void fail(const std::string& e);
    lua_State* L_ = nullptr;
    int ref_ = -2, ctx_ref_ = -2, p_ref_ = -2;  // definition, ctx and params tables
    int on_bar_ref_ = -2, keys_ref_ = -2;      // def.on_bar (if any) and the bar table's field names, looked up once
    Broker* b_ = nullptr;
    const Market* m_ = nullptr;
    const Agg* agg_ = nullptr;
    size_t i_ = 0;                 // the minute just processed
    long done_ = -1;               // last completed strategy bar (bucket index, or minute for 1-minute)
    int64_t session_ = INT64_MIN;
    size_t fills_seen_ = 0;
    int64_t trade_from_ = INT64_MIN;
    int tf_ = 1;
    std::vector<std::string>* log_ = nullptr;
    StratTrace* trace_ = nullptr;
    int plot_index(lua_State* L, int arg);
    size_t trace_row();                // the row for the current strategy bar (made if needed); SIZE_MAX: full
    std::string error_, name_;
};

struct BacktestStats {
    int trades = 0, wins = 0, days = 0, max_consec_losses = 0;
    double net = 0, gross_win = 0, gross_loss = 0, fees = 0, max_dd = 0, largest_win = 0, largest_loss = 0;
    double sharpe = 0, avg_minutes = 0, pct_days_up = 0;
    // In R (trades whose entry had a risk: opts.risk or a stop_loss; see RoundTrip::r). r_trades = 0: none did.
    int r_trades = 0, r_wins = 0;
    double r_total = 0, r_win = 0, r_loss = 0, r_best = 0, r_worst = 0, r_max_dd = 0;
    double r_sharpe = 0;         // daily, on R per day (scale-free across price levels)
    double r_beyond2 = 0;        // % of trades that lost more than 2 R
};

struct BacktestResult {
    std::string error, summary;
    std::vector<RoundTrip> trips;
    std::vector<double> equity;    // cumulative $ after each trade
    std::shared_ptr<const EquityPath> path;  // equity inside the trades
    std::shared_ptr<const StratTrace> trace; // the strategy's plots
    std::vector<std::string> log;
    BacktestStats stats;
    int64_t from = 0, to = 0;      // New York minutes actually covered
    std::string strategy, params;
    bool qc_rolls = false;
    std::string costs;             // the cost model it ran with (Broker::cost_summary)
};

class Backtest {
public:
    ~Backtest() { cancel(); }
    // Runs `def` (by source, in a fresh Lua state) over [from, to) on a copy of the broker's settings.
    // qc_rolls: on a copy of the data that rolls on QuantConnect's schedule (qc_roll_schedule).
    void start(const ScriptDef& def, const Params& p, const Market* m, int64_t from, int64_t to, const Broker& settings,
               bool qc_rolls = false);
    void cancel();
    bool running() const { return running_; }
    double progress() const { return progress_; }
    int runs() const { return runs_; }
    BacktestResult result() const;
    void (*on_progress)() = nullptr;

private:
    void run(ScriptDef def, Params p, const Market* m, int64_t from, int64_t to, Broker b, bool qc_rolls);
    std::thread th_;
    std::atomic<bool> running_{false}, cancel_{false};
    std::atomic<double> progress_{0};
    std::atomic<int> runs_{0};
    mutable std::mutex mu_;
    BacktestResult result_;
};

BacktestStats compute_stats(const std::vector<RoundTrip>& trips, const Market& m, size_t i0, size_t i1);
bool export_trips_csv(const fs::path& path, const std::vector<RoundTrip>& trips);
