#include <doctest/doctest.h>

#include "encode.hpp"
#include "jumps.hpp"

using namespace daybook;
using namespace daybook::jumps;

namespace {

// Builds a one-symbol feed: locate 1, opened at 09:30, tick $0.01 = 100 units.
struct Tape {
    Encoder e;
    Ref next = 1;
    Price last = 500'000;
    static constexpr std::uint16_t kLoc = 1;
    Tape() {
        e.begin('R', kLoc, 1).text("T", 8).chr('Q').chr('N').num(100u).chr('N').chr('C').text("Z", 2).chr('P').chr('N');
        e.chr('N').chr('1').chr('N').num(0u).chr('N').end();
        e.begin('H', kLoc, 2).text("T", 8).chr('T').chr(' ').text("", 4).end();
        e.begin('S', 0, clock_time(9, 30)).chr('Q').end();
        e.begin('Q', kLoc, clock_time(9, 30)).num(std::uint64_t{0}).text("T", 8).num(0u).num(std::uint64_t{1}).chr('O').end();
    }
    Ref add(std::uint64_t t, char side, std::uint32_t shares, Price price) {
        e.begin('A', kLoc, t).num(next).chr(side).num(shares).text("T", 8).num(price).end();
        return next++;
    }
    void exec(std::uint64_t t, Ref r, std::uint32_t shares) { e.begin('E', kLoc, t).num(r).num(shares).num(std::uint64_t{1}).end(); }
    Ref move(std::uint64_t t, Ref r, Price price) {
        e.begin('U', kLoc, t).num(r).num(next).num(100u).num(price).end();
        return next++;
    }
    void del(std::uint64_t t, Ref r) { e.begin('D', kLoc, t).num(r).end(); }
};

constexpr std::uint64_t T0 = clock_time(11, 0);

// Bid 10.00, asks 10.01 (100 sh), 10.02 (200), 10.03 (300), 10.10 (1000). At T0 a buyer takes 10.01, 30 us later 10.02;
// the owner of 10.03 cancels after 40 us. Then bids rise to 10.08, so V = (10.08 + 10.10) / 2 = 10.09.
struct Sweep : Tape {
    Ref a1, a2, a3;
    Sweep() {
        add(clock_time(9, 31), 'B', 500, 100'000);
        a1 = add(clock_time(9, 31), 'S', 100, 100'100);
        a2 = add(clock_time(9, 31), 'S', 200, 100'200);
        a3 = add(clock_time(9, 31), 'S', 300, 100'300);
        add(clock_time(9, 31), 'S', 1000, 101'000);
        exec(T0, a1, 100);
        exec(T0 + 30 * kMicro, a2, 200);
        del(T0 + 40 * kMicro, a3);
        add(T0 + 60 * kMicro, 'B', 100, 100'800);
        add(T0 + 20 * kSecond, 'B', 1, 90'000);
    }
};

}  // namespace

TEST_CASE("a hand-built sweep: onset, trigger, losses by latency, and the race") {
    const Sweep tape;
    const Params p;
    const auto q = quotes(tape.e.out);
    CHECK(mean_spread(q, p.calibrate_from, p.calibrate_to).value() == doctest::Approx(100));
    const auto jumps = find_jumps(q, threshold(100, p), p);
    REQUIRE(jumps.size() == 1);
    CHECK(jumps[0].dir == 1);
    CHECK(jumps[0].onset == T0);                    // mid 10.005 -> 10.01
    CHECK(jumps[0].trigger == T0 + 40 * kMicro);    // mid 10.05: the first move of 2 cents or more

    const Clock at_onset[] = {{jumps[0].onset, 1, 0}};
    const auto o = measure(tape.e.out, q, at_onset, p);
    REQUIRE(o.size() == 1);
    CHECK(o[0].half_spread == doctest::Approx(0.005));
    CHECK(o[0].mid == doctest::Approx(10.005));
    CHECK(o[0].value[1] == doctest::Approx(10.09));
    CHECK(o[0].exposed == 600);  // 10.01, 10.02 and 10.03 are below V, 10.10 is not
    // Bucket 0 is the clock's own timestamp; 30 us falls in (20, 50].
    CHECK(o[0].shares[0] == 100);
    CHECK(o[0].early_shares == 0);
    CHECK(o[0].shares[2] == 100);
    CHECK(o[0].shares[3] == 300);
    CHECK(o[0].shares[16] == 300);
    const double loss = 10.09 * o[0].shares[16] - o[0].notional[16];
    CHECK(loss == doctest::Approx(100 * 0.08 + 200 * 0.07));
    CHECK(o[0].executed[16] == 300);
    CHECK(o[0].cancelled[2] == 0);
    CHECK(o[0].cancelled[3] == 300);

    const Clock at_trigger[] = {{jumps[0].trigger, 1, 0}};
    const auto t = measure(tape.e.out, q, at_trigger, p);
    CHECK(t[0].shares[0] == 300);   // everything was already gone when the jump became visible
    CHECK(t[0].shares[16] == 300);
    CHECK(t[0].early_shares == 300);
}

TEST_CASE("an order placed or replaced after the clock is not counted as caught") {
    Sweep tape;
    tape.e.out.clear();
    Tape t;
    t.add(clock_time(9, 31), 'B', 500, 100'000);
    const Ref old = t.add(clock_time(9, 31), 'S', 100, 100'100);
    t.add(clock_time(9, 31), 'S', 1000, 101'000);
    const Ref late = t.add(T0 + 10, 'S', 50, 100'100);
    t.exec(T0 + 20, old, 100);
    t.exec(T0 + 20, late, 50);
    t.add(T0 + 5 * kSecond, 'B', 1, 1);
    const auto q = quotes(t.e.out);
    const Clock c[] = {{T0, 1, 0}};
    CHECK(measure(t.e.out, q, c, Params{})[0].shares[16] == 100);
}

TEST_CASE("detection does not look ahead: cutting the tape never changes an earlier trigger") {
    // A long random walk with sudden moves.
    Tape t;
    std::mt19937 rng(4);
    Price base = 500'000;
    Ref bid = t.add(clock_time(9, 31), 'B', 100, base);
    Ref ask = t.add(clock_time(9, 31), 'S', 100, base + 100);
    std::uint64_t now = clock_time(10, 0);
    for (int i = 0; i < 4000; ++i) {
        now += rng() % (400 * kMilli);
        const int ticks = rng() % 40 == 0 ? 5 : 1;
        base = rng() % 2 ? base + 100 * static_cast<Price>(ticks) : base - 100 * static_cast<Price>(ticks);
        const bool up = base > t.last;  // move the far side first, so the book never crosses
        if (up) ask = t.move(now, ask, base + 100);
        bid = t.move(now + 1, bid, base);
        if (!up) ask = t.move(now + 2, ask, base + 100);
        t.last = base;
    }
    const Params p;
    const auto q = quotes(t.e.out);
    const auto all = find_jumps(q, 200, p);
    REQUIRE(all.size() > 20);
    for (const std::uint64_t cut : {clock_time(10, 2), clock_time(10, 5), all[10].trigger, all[10].trigger - 1}) {
        std::vector<Quote> past;
        for (const Quote& x : q)
            if (x.time <= cut) past.push_back(x);
        const auto seen = find_jumps(past, 200, p);
        const auto want = std::ranges::count_if(all, [&](const Jump& j) { return j.trigger <= cut; });
        REQUIRE(seen.size() == static_cast<std::size_t>(want));
        for (std::size_t i = 0; i < seen.size(); ++i) {
            CHECK(seen[i].trigger == all[i].trigger);
            CHECK(seen[i].onset == all[i].onset);
        }
    }
    // Followed periods never overlap, and placebo moments keep clear of every jump and of each other.
    std::vector<Clock> clocks;
    for (std::size_t i = 0; i < all.size(); ++i) clocks.push_back({all[i].onset, all[i].dir, i});
    for (std::size_t i = 1; i < all.size(); ++i) CHECK(all[i].onset > all[i - 1].trigger + p.follow + p.window);
    const auto quiet = placebo(clocks, all, p, 1);
    CHECK(quiet.size() > clocks.size() / 2);
    for (std::size_t i = 0; i < quiet.size(); ++i) {
        CHECK(quiet[i].time / (5 * kMinute) == clocks[quiet[i].jump].time / (5 * kMinute));
        if (i > 0) CHECK(quiet[i].time - quiet[i - 1].time > p.window + p.follow);
        for (const Jump& j : all) CHECK((quiet[i].time > j.onset ? quiet[i].time - j.onset : j.onset - quiet[i].time) > p.follow);
    }
    CHECK(measure(t.e.out, q, clocks, p).size() == clocks.size());
}
