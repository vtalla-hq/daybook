#include <doctest/doctest.h>

#include <functional>
#include <random>

#include "backtest.hpp"
#include "calibrate.hpp"
#include "tape.hpp"

using namespace daybook;
using namespace daybook::backtest;

namespace {

constexpr std::uint64_t T0 = clock_time(11, 0);
constexpr std::uint64_t kMs = 1'000'000;

struct Fixed {  // quotes the same prices whatever happens
    Quotes q;
    Quotes operator()(const Market&) const { return q; }
};

Settings settings(Fill fill, std::uint64_t latency = 0) {
    Settings s;
    s.fill = fill;
    s.latency = latency;
    s.from = clock_time(10, 0);
    s.to = clock_time(12, 0);
    return s;
}

std::vector<std::int64_t> bought(const Result& r) {
    std::vector<std::int64_t> out;
    for (const Trade& t : r.trades)
        if (t.side > 0) out.push_back(t.shares);
    return out;
}

std::vector<std::int64_t> sold(const Result& r) {
    std::vector<std::int64_t> out;
    for (const Trade& t : r.trades)
        if (t.side < 0) out.push_back(t.shares);
    return out;
}

using Shares = std::vector<std::int64_t>;

// Bid 10.00 holds `first` (300) when we join, `behind` (200) comes later. Ask 10.02.
struct Queue : Tape {
    Ref first, behind;
    Queue() {
        first = add(clock_time(9, 31), 'B', 300, 100'000);
        add(clock_time(9, 31), 'B', 1000, 99'900);
        add(clock_time(9, 31), 'S', 1000, 100'200);
        add(clock_time(10, 1), 'S', 1, 100'300);  // the maker sees this and sends its quote
        behind = add(T0 - kSecond, 'B', 200, 100'000);
    }
    void finish() { add(clock_time(12, 30), 'S', 1, 100'300); }
};

std::array<Result, 3> run_all(const Tape& tape, Quotes q, std::uint64_t latency = 0) {
    std::vector<Maker<Fixed>> makers;
    for (const Fill f : {Fill::Optimistic, Fill::Queue, Fill::Pessimistic}) makers.emplace_back(settings(f, latency), Fixed{q});
    replay(tape.e.out, makers);
    return {makers[0].result(), makers[1].result(), makers[2].result()};
}

// A drifting two-sided book with trades, cancels and quote changes. After `cut` the random numbers come from another seed.
Tape busy_market(std::uint64_t cut, unsigned future_seed) {
    Tape t;
    std::mt19937 rng(8), other(future_seed);
    Price base = 500'000;
    Ref bid = t.add(clock_time(9, 31), 'B', 400, base), ask = t.add(clock_time(9, 31), 'S', 400, base + 200);
    std::uint64_t now = clock_time(10, 0);
    while (now < clock_time(10, 40)) {
        auto& r = now > cut ? other : rng;
        now += 1 + r() % (r() % 2 == 0 ? 400 * kMs : kMs);  // quiet spells and bursts
        switch (r() % 5) {
            case 0: base += 100; ask = t.move(now, ask, base + 200); bid = t.move(now + 1, bid, base); break;
            case 1: base -= 100; bid = t.move(now, bid, base); ask = t.move(now + 1, ask, base + 200); break;
            case 2: { const Ref b = t.add(now, 'B', 100, base); t.exec(now + 1, b, 100); break; }
            case 3: { const Ref a = t.add(now, 'S', 100, base + 200); t.exec(now + 1, a, 100); break; }
            default: t.del(now + 1, t.add(now, 'B', 50, base - 100));
        }
        now += 2;
    }
    return t;
}

}  // namespace

TEST_CASE("queue position: orders ahead trade first, orders behind mean it was our turn") {
    Queue tape;
    tape.exec(T0, tape.first, 100);  // ahead of us
    tape.exec(T0 + 1, tape.first, 200);
    tape.exec(T0 + 2, tape.behind, 60);  // a real order behind us traded, so we would have
    tape.finish();
    const auto [optimistic, queue, pessimistic] = run_all(tape, {100'000, 0});
    CHECK(bought(optimistic) == Shares{100, 100, 60});  // refilled after each full fill
    CHECK(bought(queue) == Shares{60});
    CHECK(bought(pessimistic).empty());
}

TEST_CASE("a cancel ahead moves us up; a cancel behind does not") {
    Queue tape;
    tape.del(T0, tape.first);
    tape.exec(T0 + 1, tape.behind, 200);
    tape.finish();
    CHECK(bought(run_all(tape, {100'000, 0})[1]) == Shares{100});
}

TEST_CASE("trading through our price fills every model") {
    Tape tape;
    tape.add(clock_time(9, 31), 'B', 500, 99'900);
    tape.add(clock_time(9, 31), 'S', 500, 100'200);
    tape.add(clock_time(10, 1), 'S', 1, 100'300);
    tape.exec(T0, 1, 30);  // at 9.99 while we bid 10.00
    tape.hidden(T0 + 1, 40, 99'950);
    tape.add(T0 + 2, 'S', 10, 99'980);  // would have hit our bid instead of resting
    tape.add(clock_time(12, 30), 'S', 1, 100'300);
    for (const Result& r : run_all(tape, {100'000, 0})) CHECK(bought(r) == Shares{30, 40, 10});
}

TEST_CASE("a hidden trade at our price counts only in the optimistic model") {
    Queue tape;
    tape.hidden(T0, 50, 100'000);
    tape.finish();
    const auto r = run_all(tape, {100'000, 0});
    CHECK(bought(r[0]) == Shares{50});
    CHECK(bought(r[1]).empty());
    CHECK(bought(r[2]).empty());
}

TEST_CASE("latency: a quote does nothing before it arrives, and a late cancel does not save us") {
    Queue tape;
    tape.exec(T0, 2, 100);  // a trade at 9.99, through our 10.00, so only being there matters
    tape.finish();
    CHECK(bought(run_all(tape, {100'000, 0}, clock_time(11, 0) - clock_time(10, 1) - 1)[1]) == Shares{100});
    CHECK(bought(run_all(tape, {100'000, 0}, clock_time(11, 0) - clock_time(10, 1))[1]).empty());  // a tie goes to the market

    // The strategy withdraws when it sees the first trade; the second comes 5 ms later.
    struct Withdraw {
        std::uint64_t at;
        Quotes operator()(const Market& m) const { return m.time < at ? Quotes{100'000, 0} : Quotes{}; }
    };
    Queue two;
    two.del(clock_time(10, 2), two.first);
    two.add(T0, 'S', 1, 100'400);
    two.exec(T0 + 5 * kMs, two.behind, 100);
    two.finish();
    for (const auto& [latency, fills] : {std::pair{4 * kMs, 0u}, std::pair{6 * kMs, 1u}}) {
        std::vector<Maker<Withdraw>> m;
        m.emplace_back(settings(Fill::Queue, latency), Withdraw{T0});
        replay(two.e.out, m);
        CHECK(m[0].result().trades.size() == fills);
    }
}

TEST_CASE("post-only: a quote that would trade on arrival is refused") {
    Queue tape;
    tape.finish();
    const auto r = run_all(tape, {100'200, 0});
    CHECK(r[0].trades.empty());
    CHECK(r[0].rejected > 0);
}

TEST_CASE("money adds up: edge, rebates, inventory gains and the closing trade") {
    Tape tape;
    const Ref b = tape.add(clock_time(9, 31), 'B', 500, 100'000);
    const Ref s = tape.add(clock_time(9, 31), 'S', 500, 100'200);
    tape.add(clock_time(10, 1), 'S', 1, 100'300);
    tape.exec(T0, b, 100);  // optimistic: we buy 100 at 10.00, mid 10.01
    // The market then falls: bid 9.90, ask 9.92, and we close there.
    tape.add(T0 + kSecond, 'B', 500, 99'000);
    tape.del(T0 + kSecond, b);
    tape.add(T0 + 2 * kSecond, 'S', 500, 99'200);
    tape.add(clock_time(12, 30), 'S', 1, 100'300);
    static_cast<void>(s);
    Settings set = settings(Fill::Optimistic);
    set.max_position = 100;
    std::vector<Maker<Fixed>> m;
    m.emplace_back(set, Fixed{{100'000, 0}});
    replay(tape.e.out, m);
    const Result& r = m[0].result();
    REQUIRE(r.trades.size() == 1);
    CHECK(r.edge == doctest::Approx(1.00));
    CHECK(r.rebates == doctest::Approx(0.18));
    CHECK(r.closing_cost == doctest::Approx(100 * (0.01 + 0.0030)));
    // Bought at 10.00, sold at the 9.90 bid, plus rebate, minus fee.
    CHECK(r.final == doctest::Approx(-100 * 0.10 + 0.18 - 0.30));
    CHECK(r.equity.size() == 25);  // 24 five-minute marks, then the close
    CHECK(r.equity.back() == doctest::Approx(r.final));
    CHECK(r.max_abs_position == 100);
}

TEST_CASE("Avellaneda-Stoikov: skews against its position, widens with risk, never crosses") {
    const auto quote = [](double variance, std::int64_t position) {
        AvellanedaStoikov s{.gamma = 0.1, .k = 1.0, .variance = variance};
        return s({clock_time(11, 0), 1'000'000, 1'000'600, position});
    };
    const Quotes flat = quote(0.05, 0);
    CHECK(1'000'300 - flat.bid == flat.ask - 1'000'300);  // symmetric around the mid when flat
    // Half spread by hand: 0.1 * 0.05 * 60 / 2 + ln(1.1) / 0.1 = 0.15 + 0.953 = 1.10 ticks, rounded outwards to 2.
    CHECK(flat.bid == 1'000'100);
    CHECK(quote(0.05, 500).bid < flat.bid);
    CHECK(quote(0.05, 500).ask < flat.ask);
    CHECK(quote(0.05, -500).ask > flat.ask);
    CHECK(quote(0.5, 0).ask > flat.ask);
    CHECK(quote(0.5, 500).ask > 1'000'000);
    CHECK(quote(0.5, -500).bid < 1'000'600);
}

TEST_CASE("no look-ahead: a strategy is shown the same market up to a cut, whatever happens after it") {
    struct Watch {  // joins the best prices and writes down everything it is shown
        std::vector<Market>* log;
        Quotes operator()(const Market& m) {
            log->push_back(m);
            return {m.bid, m.ask};
        }
    };
    const auto shown = [](const Tape& t) {
        std::vector<Market> log;
        std::vector<Maker<Watch>> maker;
        maker.emplace_back(settings(Fill::Queue, 5 * kMs), Watch{&log});
        replay(t.e.out, maker);
        return log;
    };
    const auto whole = shown(busy_market(clock_time(10, 40), 1));
    int futures_differ = 0;
    for (std::size_t i = 1000; i < whole.size(); i += whole.size() / 40) {
        const std::uint64_t cut = whole[i].time;  // at an event: the next one may follow within microseconds
        const auto log = shown(busy_market(cut, 2));
        std::size_t n = 0;
        while (n < whole.size() && whole[n].time <= cut) ++n;
        REQUIRE(log.size() >= n);
        for (std::size_t j = 0; j < n; ++j) {
            const Market &x = whole[j], &y = log[j];
            const bool same = x.time == y.time && x.bid == y.bid && x.ask == y.ask && x.position == y.position;
            REQUIRE(same);
        }
        futures_differ += log.size() != whole.size() || log.back().bid != whole.back().bid;
    }
    CHECK(futures_differ > 30);  // otherwise the test would prove nothing
}

TEST_CASE("no look-ahead: trades before a cut are the same when the future is replaced") {
    const auto run = [](const Tape& t) {
        std::vector<Maker<AvellanedaStoikov>> as;
        std::vector<Maker<Join>> join;
        for (const Fill f : {Fill::Optimistic, Fill::Queue, Fill::Pessimistic})
            for (const std::uint64_t latency : {std::uint64_t{0}, 50 * kMs}) {
                as.emplace_back(settings(f, latency), AvellanedaStoikov{.gamma = 0.05, .k = 1.0, .variance = 0.1});
                join.emplace_back(settings(f, latency), Join{});
            }
        replay(t.e.out, as, join);
        std::vector<Result> out;
        for (const auto& m : as) out.push_back(m.result());
        for (const auto& m : join) out.push_back(m.result());
        return out;
    };
    const std::uint64_t cut = clock_time(10, 20);
    const auto a = run(busy_market(cut, 1)), b = run(busy_market(cut, 2));
    std::size_t compared = 0;
    bool futures_differ = false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        std::size_t n = 0;
        while (n < a[i].trades.size() && a[i].trades[n].time <= cut) ++n;
        REQUIRE(b[i].trades.size() >= n);
        for (std::size_t j = 0; j < n; ++j) {
            CHECK(a[i].trades[j].time == b[i].trades[j].time);
            CHECK(a[i].trades[j].side == b[i].trades[j].side);
            CHECK(a[i].trades[j].price == b[i].trades[j].price);
            CHECK(a[i].trades[j].shares == b[i].trades[j].shares);
        }
        for (std::size_t j = 0; j < 4; ++j) CHECK(a[i].equity[j] == b[i].equity[j]);  // marks up to 10:20
        compared += n;
        futures_differ |= a[i].final != b[i].final;
        CHECK(a[i].max_abs_position <= 600);
    }
    CHECK(compared > 200);
    CHECK(futures_differ);  // otherwise the test would prove nothing
}

// Everything below was added after an independent review planted bugs that the tests above did not catch.

namespace {

// The mirror image of Queue: the ask 10.02 holds `first` (300) when we join, `behind` (200) comes later. Bid 10.00.
struct SellQueue : Tape {
    Ref first, behind;
    SellQueue() {
        first = add(clock_time(9, 31), 'S', 300, 100'200);
        add(clock_time(9, 31), 'S', 1000, 100'300);
        add(clock_time(9, 31), 'B', 1000, 100'000);
        add(clock_time(10, 1), 'B', 1, 99'900);
        behind = add(T0 - kSecond, 'S', 200, 100'200);
    }
    void finish() { add(clock_time(12, 30), 'B', 1, 99'900); }
};

}  // namespace

TEST_CASE("selling follows the same rules as buying") {
    SellQueue q;
    q.exec(T0, q.first, 100);
    q.exec(T0 + 1, q.first, 200);
    q.exec(T0 + 2, q.behind, 60);
    q.hidden(T0 + 3, 20, 100'200);
    q.finish();
    const auto r = run_all(q, {0, 100'200});
    CHECK(sold(r[0]) == Shares{100, 100, 60, 20});
    CHECK(sold(r[1]) == Shares{60});
    CHECK(sold(r[2]).empty());
    for (const Result& x : r) CHECK(bought(x).empty());

    SellQueue through;
    through.exec_at(T0, through.first, 30, 100'250);
    through.hidden(T0 + 1, 40, 100'300);
    through.add(T0 + 2, 'B', 10, 100'400);  // would have hit our offer
    through.finish();
    for (const Result& x : run_all(through, {0, 100'200})) CHECK(sold(x) == Shares{30, 40, 10});
}

TEST_CASE("money adds up for a short position too") {
    Tape tape;
    tape.add(clock_time(9, 31), 'B', 500, 100'000);
    const Ref s = tape.add(clock_time(9, 31), 'S', 500, 100'200);
    tape.add(clock_time(10, 1), 'B', 1, 99'900);
    tape.exec(T0, s, 100);  // optimistic: we sell 100 at 10.02, mid 10.01
    // The market then rises: ask 10.12, bid 10.10, and we buy back there.
    tape.add(T0 + kSecond, 'S', 500, 101'200);
    tape.del(T0 + kSecond, s);
    tape.add(T0 + 2 * kSecond, 'B', 500, 101'000);
    tape.add(clock_time(12, 30), 'B', 1, 99'900);
    Settings set = settings(Fill::Optimistic);
    set.max_position = 100;
    std::vector<Maker<Fixed>> m;
    m.emplace_back(set, Fixed{{0, 100'200}});
    replay(tape.e.out, m);
    const Result& r = m[0].result();
    REQUIRE(r.trades.size() == 1);
    CHECK(r.edge == doctest::Approx(1.00));
    CHECK(r.rebates == doctest::Approx(0.18));
    CHECK(r.closing_cost == doctest::Approx(100 * (0.01 + 0.0030)));
    CHECK(r.final == doctest::Approx(-100 * 0.10 + 0.18 - 0.30));  // sold at 10.02, bought back at the 10.12 ask
    CHECK(r.max_abs_position == 100);
}

TEST_CASE("the edge of a fill is measured from the mid before the trade, not after it") {
    Tape tape;
    const Ref b = tape.add(clock_time(9, 31), 'B', 500, 100'000);
    tape.add(clock_time(9, 31), 'B', 500, 99'000);
    tape.add(clock_time(9, 31), 'S', 500, 100'200);
    tape.add(clock_time(10, 1), 'S', 1, 100'300);
    tape.exec(T0, b, 500);  // empties the best price: the mid drops from 10.01 to 9.96
    tape.add(clock_time(12, 30), 'S', 1, 100'300);
    const Result r = run_all(tape, {100'000, 0})[0];
    REQUIRE(!r.trades.empty());
    CHECK(r.trades[0].mid == doctest::Approx(10.01));
    CHECK(r.edge == doctest::Approx(1.00));
}

TEST_CASE("quotes are pulled when trading stops, and come back when it resumes") {
    for (const char stopped : {'H', 'P', 'Q'}) {
        Queue tape;
        tape.state(T0, stopped);
        const Ref queued = tape.add(T0 + kSecond, 'S', 70, 99'800);  // waits for the reopening; would have hit a live bid
        tape.del(T0 + 2 * kSecond, queued);
        tape.state(T0 + 3 * kSecond, 'T');
        tape.add(T0 + 4 * kSecond, 'S', 1, 100'400);  // the maker sees trading again and sends its quote
        tape.add(T0 + 5 * kSecond, 'S', 1, 100'400);
        tape.hidden(T0 + 6 * kSecond, 40, 99'900);
        tape.finish();
        for (const Result& r : run_all(tape, {100'000, 0})) CHECK(bought(r) == Shares{40});
    }
    Queue closed;  // the market closes early, as on a half day
    closed.event(T0, 'M');
    closed.add(T0 + kSecond, 'B', 1, 99'000);
    closed.add(T0 + 2 * kSecond, 'S', 70, 99'800);
    closed.finish();
    for (const Result& r : run_all(closed, {100'000, 0})) CHECK(bought(r).empty());
}

TEST_CASE("a symbol trades continuously only after its opening, IPO or halt cross") {
    const auto fills = [](char cross) {
        Tape tape(cross);
        const Ref b = tape.add(clock_time(9, 31), 'B', 500, 100'000);
        tape.add(clock_time(9, 31), 'S', 500, 100'200);
        tape.add(clock_time(10, 1), 'S', 1, 100'300);
        tape.exec(T0, b, 30);
        tape.add(clock_time(12, 30), 'S', 1, 100'300);
        return bought(run_all(tape, {100'000, 0})[0]);
    };
    CHECK(fills('O') == Shares{30});
    CHECK(fills('H') == Shares{30});
    CHECK(fills('C').empty());
    CHECK(fills(0).empty());
}

TEST_CASE("an execution with its own price: that price decides, and shares printed in a cross are not ours") {
    Queue tape;
    tape.exec_at(T0, tape.first, 30, 99'900);  // the order says 10.00, the trade was at 9.99: through our bid
    tape.exec_at(T0 + 1, tape.first, 50, 99'900, 'N');
    tape.finish();
    for (const Result& r : run_all(tape, {100'000, 0})) CHECK(bought(r) == Shares{30});
}

TEST_CASE("asking again for the same price keeps our place in the queue") {
    struct AddsAnAsk {  // the bid never changes; an ask is added later, which sends a new request
        Quotes operator()(const Market& m) const { return {100'000, m.time < T0 ? 0 : 100'900}; }
    };
    Queue tape;
    tape.add(T0, 'S', 1, 100'400);  // the new request, after `behind` has joined
    tape.del(T0 + 1, tape.first);
    tape.exec(T0 + 2, tape.behind, 60);
    tape.finish();
    std::vector<Maker<AddsAnAsk>> m;
    m.emplace_back(settings(Fill::Queue), AddsAnAsk{});
    replay(tape.e.out, m);
    CHECK(bought(m[0].result()) == Shares{60});
}

TEST_CASE("a replaced order goes behind us, and one replaced to our price or better hits us") {
    Queue back;
    const Ref moved = back.move(T0, back.first, 100'000);  // same price, new number: last in the queue
    back.exec(T0 + 1, moved, 50);
    back.finish();
    CHECK(bought(run_all(back, {100'000, 0})[1]) == Shares{50});

    Queue cross;
    cross.move(T0, cross.add(clock_time(10, 2), 'S', 100, 100'500), 99'980);
    cross.finish();
    for (const Result& r : run_all(cross, {100'000, 0})) CHECK(bought(r) == Shares{100});
}

TEST_CASE("Avellaneda-Stoikov: the variance forgets at the stated half-life") {
    AvellanedaStoikov s{.gamma = 0.1, .k = 1.0, .variance = 1.0, .half_life = 2 * kSecond};
    s({T0, 1'000'000, 1'000'200, 0});
    s({T0 + kSecond, 1'000'200, 1'000'400, 0});  // the mid moves 2 ticks in a second
    const double w = std::exp2(-0.5);
    CHECK(s.variance == doctest::Approx(w * 1.0 + (1 - w) * 4.0));
}

TEST_CASE("calibration: by hand, and blind to everything outside 09:45 to 10:00") {
    const auto calibrated = [](bool noise) {
        Tape tape;
        const Ref b = tape.add(clock_time(9, 31), 'B', 5000, 100'000);
        const Ref a = tape.add(clock_time(9, 31), 'S', 5000, 100'200);
        if (noise) tape.exec(clock_time(9, 40), tape.add(clock_time(9, 40), 'B', 900, 99'000), 900);
        tape.exec(clock_time(9, 50), b, 100);  // 1 tick from the mid
        const Ref wide = tape.move(clock_time(9, 55), a, 100'400);  // the spread goes from 2 to 4 ticks, the mid moves 1 tick
        tape.exec(clock_time(9, 56), wide, 50);  // 2 ticks from the mid
        if (noise) {
            tape.exec(clock_time(10, 0), b, 700);
            const Ref far = tape.move(clock_time(10, 1), wide, 109'000);
            tape.exec(clock_time(10, 2), far, 10);
        }
        tape.add(clock_time(10, 30), 'B', 1, 90'000);
        return calibrate(tape.e.out, jumps::quotes(tape.e.out));
    };
    for (const bool noise : {false, true}) {
        const Calibration c = calibrated(noise);
        CHECK(c.spread == doctest::Approx((10 * 2.0 + 5 * 4.0) / 15));
        CHECK(c.variance == doctest::Approx(1.0 / 900));  // one move of one tick in 900 seconds
        CHECK(c.distance == doctest::Approx((100 * 1.0 + 50 * 2.0) / 150));
    }
    CHECK(calibrated(false).nasdaq_listed);
    CHECK(Calibration{.nasdaq_listed = true}.rebate() == 0.0013);
    CHECK(Calibration{.nasdaq_listed = false}.rebate() == 0.0018);
}
