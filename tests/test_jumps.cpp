#include <doctest/doctest.h>

#include "jumps.hpp"
#include "tape.hpp"

using namespace daybook;
using namespace daybook::jumps;

namespace {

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

TEST_CASE("sudden means within the window, and big means the threshold") {
    const Params p;  // 10 ms
    // The mid leaves 10.005 at T0, and completes a 2-cent move `gap` later.
    const auto count = [&](std::uint64_t gap, Price last) {
        const std::vector<Quote> q = {{clock_time(9, 40), 100'000, 100'100}, {T0, 100'100, 100'200}, {T0 + gap, last, last + 100}};
        return find_jumps(q, 200, p).size();
    };
    CHECK(count(10 * kMilli - 1, 100'200) == 1);
    CHECK(count(10 * kMilli, 100'200) == 0);
    CHECK(count(1, 100'199) == 0);
    CHECK(count(1, 99'900) == 1);  // up a cent, then down two: a fall, measured from the top
}

TEST_CASE("the quote at a time is the one in force just after it") {
    const std::vector<Quote> q = {{100, 1, 2}, {200, 3, 4}, {300, 0, 0}};
    CHECK(quote_at(q, 99) == nullptr);
    CHECK(quote_at(q, 199)->bid == 1);
    CHECK(quote_at(q, 200)->bid == 3);
    CHECK(quote_at(q, 300) == nullptr);  // no two-sided market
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

TEST_CASE("an order that arrives at the clock itself was not resting, and shares printed in a cross are not a loss") {
    Tape t;
    t.add(clock_time(9, 31), 'B', 500, 100'000);
    const Ref old = t.add(clock_time(9, 31), 'S', 300, 100'100);
    t.add(clock_time(9, 31), 'S', 1000, 101'000);
    const Ref same = t.add(T0, 'S', 50, 100'100);
    t.exec(T0 + 20, same, 50);
    t.exec_at(T0 + 30, old, 70, 100'100, 'N');
    t.exec_at(T0 + 40, old, 40, 100'100);
    t.add(T0 + 5 * kSecond, 'B', 1, 1);
    const Clock c[] = {{T0, 1, 0}};
    CHECK(measure(t.e.out, quotes(t.e.out), c, Params{})[0].shares[16] == 40);
}

TEST_CASE("there is no quote after the market closes") {
    Tape t;
    t.add(clock_time(9, 31), 'B', 500, 100'000);
    t.add(clock_time(9, 31), 'S', 300, 100'100);
    t.event(clock_time(13, 0), 'M');
    const auto q = quotes(t.e.out);
    CHECK(quote_at(q, clock_time(13, 0) - 1) != nullptr);
    CHECK(quote_at(q, clock_time(13, 0)) == nullptr);
}
