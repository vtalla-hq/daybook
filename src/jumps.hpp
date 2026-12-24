#pragma once
// Finds sudden price jumps in one symbol and measures what happened to the orders resting in their way.
// Definitions are fixed in HYPOTHESES.md; this file implements them.
//
// Two passes over one symbol's messages. The first records every change of the best bid and ask and finds jumps in that
// record. The second replays the book and follows the orders around each jump. Detecting a jump (the trigger) uses only
// the past. The settled value V is an outcome, measured afterwards, and never feeds back into detection.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <random>
#include <span>
#include <vector>

#include "book.hpp"
#include "session.hpp"

namespace daybook::jumps {

inline constexpr std::uint64_t kMicro = 1'000, kMilli = 1'000'000;

struct Params {
    std::uint64_t window = 10 * kMilli;  // "sudden": the move happens within this long
    double spreads = 2.0;                // threshold in average spreads ...
    std::int64_t min_move = 200;         // ... but never less than this ($0.02)
    std::uint64_t follow = kSecond;      // how long orders are followed; also the main horizon for V
    std::uint64_t calibrate_from = clock_time(9, 45), calibrate_to = clock_time(10, 0);
    std::uint64_t from = clock_time(10, 0), to = clock_time(15, 45);
};

// Reaction latencies at which cumulative losses are reported. Index 0 of the arrays below is "at or before the clock".
inline constexpr std::array<std::uint64_t, 16> kLatency = {
    10 * kMicro,  20 * kMicro, 50 * kMicro, 100 * kMicro, 200 * kMicro, 500 * kMicro, kMilli,       2 * kMilli,
    5 * kMilli,   10 * kMilli, 20 * kMilli, 50 * kMilli,  100 * kMilli, 200 * kMilli, 500 * kMilli, kSecond};
inline constexpr std::array<std::uint64_t, 3> kHorizon = {100 * kMilli, kSecond, 10 * kSecond};

struct Quote {
    std::uint64_t time;
    Price bid, ask;  // both 0 when there is no two-sided continuous market
    [[nodiscard]] bool valid() const { return bid != 0; }
    [[nodiscard]] std::int64_t mid2() const { return std::int64_t{bid} + ask; }  // twice the mid, so it stays whole
};

struct Jump {
    std::uint64_t onset;    // first change of the mid away from where it was: known to be a jump only afterwards
    std::uint64_t trigger;  // the move reached the threshold: knowable at that moment
    int dir;                // +1 up, -1 down
    std::int64_t from_mid2, at_mid2;
};

// Every change of the best bid or ask.
inline std::vector<Quote> quotes(std::span<const std::byte> messages) {
    std::vector<Quote> out;
    Session session;
    Book<> book;
    static_cast<void>(itch::parse_frames(messages, [&](const auto& m) {
        session(m);
        static_cast<void>(apply(book, m));
        const std::uint16_t symbol = m.locate();
        if (symbol == 0 && out.empty()) return;
        Quote q{m.timestamp(), 0, 0};
        if (symbol == 0) {  // the market opened or closed
            if (session.market_hours) return;
        } else if (session.continuous(symbol)) {
            const Level* bid = book.best(symbol, Side::Buy);
            const Level* ask = book.best(symbol, Side::Sell);
            if (bid && ask && to_price(Side::Buy, bid->key) < to_price(Side::Sell, ask->key) && bid->key != 0)
                q.bid = to_price(Side::Buy, bid->key), q.ask = to_price(Side::Sell, ask->key);
        }
        if (out.empty() ? q.valid() : (q.bid != out.back().bid || q.ask != out.back().ask)) out.push_back(q);
    }));
    return out;
}

// The quote in force just after time t.
inline const Quote* quote_at(std::span<const Quote> q, std::uint64_t t) {
    const auto it = std::upper_bound(q.begin(), q.end(), t, [](std::uint64_t x, const Quote& y) { return x < y.time; });
    return it == q.begin() || !(it - 1)->valid() ? nullptr : &*(it - 1);
}

// Time-weighted average spread, or nothing if there was no two-sided market.
inline std::optional<double> mean_spread(std::span<const Quote> q, std::uint64_t from, std::uint64_t to) {
    double sum = 0, time = 0;
    for (std::size_t i = 0; i < q.size() && q[i].time < to; ++i) {
        const std::uint64_t a = std::max(q[i].time, from), b = std::min(i + 1 < q.size() ? q[i + 1].time : to, to);
        if (b <= a || !q[i].valid()) continue;
        sum += static_cast<double>(q[i].ask - q[i].bid) * static_cast<double>(b - a);
        time += static_cast<double>(b - a);
    }
    if (time == 0) return std::nullopt;
    return sum / time;
}

inline std::int64_t threshold(double spread, const Params& p) {
    return std::max(p.min_move, static_cast<std::int64_t>(std::ceil(p.spreads * spread)));
}

// Jumps whose followed periods do not overlap. `move` is the threshold in price units.
inline std::vector<Jump> find_jumps(std::span<const Quote> q, std::int64_t move, const Params& p) {
    std::vector<Jump> out;
    std::size_t first = 0;         // oldest quote still in force somewhere in the window
    std::uint64_t free_after = 0;  // the previous jump's orders are followed until here
    for (std::size_t i = 0; i < q.size(); ++i) {
        if (!q[i].valid()) {
            first = i + 1;
            continue;
        }
        while (first < i && q[first + 1].time + p.window <= q[i].time) ++first;
        if (q[i].time < p.from) continue;
        if (q[i].time >= p.to) break;
        std::size_t lo = first, hi = first;  // latest position of the lowest and highest mid
        for (std::size_t j = first; j < i; ++j) {
            if (q[j].mid2() <= q[lo].mid2()) lo = j;
            if (q[j].mid2() >= q[hi].mid2()) hi = j;
        }
        const std::int64_t up = q[i].mid2() - q[lo].mid2(), down = q[hi].mid2() - q[i].mid2();
        if (std::max(up, down) < 2 * move) continue;
        const std::size_t from = up >= down ? lo : hi;
        const Jump jump{q[from + 1].time, q[i].time, up >= down ? 1 : -1, q[from].mid2(), q[i].mid2()};
        if (jump.onset <= free_after + p.window || jump.onset < p.from) continue;
        out.push_back(jump);
        free_after = jump.trigger + p.follow;
    }
    return out;
}

// One moment from which orders are followed. `dir` says which way the price is going: +1 threatens resting sells.
struct Clock {
    std::uint64_t time;
    int dir;
    std::size_t jump;  // index of the jump this belongs to
};

struct Outcome {
    Clock clock;
    double half_spread = 0;                    // just before the clock, dollars
    double mid = 0;                            // just before the clock, dollars
    std::array<double, 3> value{};             // mid at each horizon after the clock, dollars; NaN if no market
    // Cumulative over executions of threatened orders that were already resting at the clock.
    // [0]: from one window before the clock up to its own timestamp; [k]: up to kLatency[k-1] after it.
    std::array<double, 17> shares{}, notional{};
    double early_shares = 0, early_notional = 0;  // the part of [0] strictly before the clock
    // Threatened orders resting just before the clock at prices worse for their owner than V(1 s).
    double exposed = 0;
    std::array<double, 17> executed{}, cancelled{};  // [0]: at the clock's own timestamp
};

// Follow the resting orders around each clock. Clocks must be sorted and at least window + follow apart.
inline std::vector<Outcome> measure(std::span<const std::byte> messages, std::span<const Quote> q, std::span<const Clock> clocks,
                                    const Params& p) {
    std::vector<Outcome> out;
    Book<> book;
    std::vector<std::uint64_t> arrived;   // by pool slot: when the order entered or was last replaced
    std::vector<std::uint32_t> watched;   // by pool slot: exposed shares still resting
    std::size_t next = 0;
    std::optional<Outcome> cur;
    bool walked = false;
    std::uint16_t symbol = 0;

    const auto bucket = [](std::uint64_t dt) {
        return static_cast<std::size_t>(std::lower_bound(kLatency.begin(), kLatency.end(), dt) - kLatency.begin()) + 1;
    };
    const auto finish = [&] {
        for (std::size_t k = 1; k < 17; ++k) {
            cur->shares[k] += cur->shares[k - 1];
            cur->notional[k] += cur->notional[k - 1];
            cur->executed[k] += cur->executed[k - 1];
            cur->cancelled[k] += cur->cancelled[k - 1];
        }
        out.push_back(*cur);
        cur.reset();
        std::ranges::fill(watched, 0u);
    };
    const auto begin = [&](const Clock& c) {
        cur.emplace();
        cur->clock = c;
        if (const Quote* before = quote_at(q, c.time - 1)) {
            cur->half_spread = (before->ask - before->bid) / 2e4;
            cur->mid = static_cast<double>(before->mid2()) / 2e4;
        }
        for (std::size_t h = 0; h < kHorizon.size(); ++h) {
            const Quote* v = quote_at(q, c.time + kHorizon[h]);
            cur->value[h] = v ? static_cast<double>(v->mid2()) / 2e4 : std::nan("");
        }
        walked = false;
    };

    const auto walk = [&] {  // the book just before the clock's first message
        walked = true;
        const Side side = cur->clock.dir > 0 ? Side::Sell : Side::Buy;
        book.levels(symbol, side).for_each([&](const Level& l) {
            const double price = to_price(side, l.key) / 1e4;
            if (!((cur->value[1] - price) * cur->clock.dir > 0)) return false;  // also stops if V is missing
            for (Slot s = l.head; s != kNone; s = book.at(s).next) watched[s] = book.at(s).shares;
            cur->exposed += static_cast<double>(l.shares);
            return true;
        });
    };

    static_cast<void>(itch::parse_frames(messages, [&]<class M>(const M& m) {
        const std::uint64_t t = m.timestamp();
        const std::uint16_t loc = m.locate();
        if (loc == 0) return;
        symbol = loc;
        for (;;) {  // more than one turn only if a clock passed without a single message
            if (!cur && next < clocks.size() && t + p.window > clocks[next].time) begin(clocks[next++]);
            if (cur && !walked && t >= cur->clock.time) walk();
            if (!cur || t <= cur->clock.time + p.follow) break;
            finish();
        }
        const Side threatened = cur && cur->clock.dir > 0 ? Side::Sell : Side::Buy;

        Slot slot = kNone;  // look the order up first: the change may remove it
        if constexpr (requires { m.old_ref(); }) slot = book.slot_of(m.old_ref());
        else if constexpr (requires { m.ref(); }) slot = book.slot_of(m.ref());
        const Change c = apply(book, m);
        if (c.kind == Change::Kind::None) return;

        if (cur && c.side == threatened && c.kind != Change::Kind::Add) {
            const bool after = t > cur->clock.time;
            const std::size_t k = after ? bucket(t - cur->clock.time) : 0;
            if (c.kind == Change::Kind::Execute && arrived[slot] < cur->clock.time) {
                double price = c.price / 1e4;
                bool counts = true;
                if constexpr (std::same_as<M, itch::OrderExecutedPrice>) {
                    price = m.price() / 1e4;
                    counts = m.printable() == 'Y';  // the rest are part of a cross
                }
                if (counts) {
                    cur->shares[k] += c.shares;
                    cur->notional[k] += price * c.shares;
                    if (t < cur->clock.time) {
                        cur->early_shares += c.shares;
                        cur->early_notional += price * c.shares;
                    }
                }
            }
            if (watched[slot] != 0) {
                (c.kind == Change::Kind::Execute ? cur->executed : cur->cancelled)[k] += c.shares;
                watched[slot] -= c.shares;
            }
        }
        if (c.kind == Change::Kind::Add || c.kind == Change::Kind::Replace) {
            Slot fresh = kNone;
            if constexpr (requires { m.new_ref(); }) fresh = book.slot_of(m.new_ref());
            else if constexpr (requires { m.side(); }) fresh = book.slot_of(m.ref());
            if (fresh >= arrived.size()) arrived.resize(fresh + 1), watched.resize(fresh + 1);
            arrived[fresh] = t;
            watched[fresh] = 0;
        }
    }));
    if (cur) finish();
    // The file may end before a clock is reached; such clocks have no outcome.
    return out;
}

// For each clock, a random quiet moment in the same five minutes, with the same direction, away from every jump.
inline std::vector<Clock> placebo(std::span<const Clock> clocks, std::span<const Jump> all, const Params& p, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<Clock> out;
    const std::uint64_t gap = p.window + p.follow;
    const auto apart = [&](std::uint64_t a, std::uint64_t b) { return (a > b ? a - b : b - a) > gap + p.window; };
    for (const Clock& c : clocks) {
        const std::uint64_t block = c.time / (5 * kMinute) * (5 * kMinute);
        for (int attempt = 0; attempt < 200; ++attempt) {
            const std::uint64_t t = block + rng() % (5 * kMinute);
            const bool ok = std::ranges::all_of(all, [&](const Jump& j) { return apart(t, j.onset) && apart(t, j.trigger); }) &&
                            std::ranges::all_of(out, [&](const Clock& o) { return apart(t, o.time); });
            if (!ok) continue;
            out.push_back({t, c.dir, c.jump});
            break;
        }
    }
    std::ranges::sort(out, {}, &Clock::time);
    return out;
}

}  // namespace daybook::jumps
