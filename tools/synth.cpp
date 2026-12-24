// synth OUT.itch MINUTES SEED SYMBOL...: write an invented trading session in ITCH 5.0 format, from 09:30 for MINUTES.
//
// For tests, CI and the public viewer, which must not contain Nasdaq data. It is a toy: a hidden value wanders and
// sometimes jumps; fast traders then sweep orders priced on the wrong side of it while their owners race to cancel.
// Do not read market conclusions into it.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <queue>
#include <random>
#include <string>
#include <vector>

#include "encode.hpp"
#include "session.hpp"

using namespace daybook;

namespace {

constexpr std::uint64_t kUs = 1'000, kMs = 1'000'000;
constexpr std::int64_t kTickSize = 100;

struct Resting {
    std::uint64_t ref;
    std::uint32_t shares;
};
struct Stock {
    std::string name;
    std::uint16_t locate;
    double value;                                                  // ticks
    std::map<std::int64_t, std::deque<Resting>> side[2];           // price in ticks -> queue; 0 = bids, 1 = asks
    [[nodiscard]] std::int64_t bid() const { return side[0].empty() ? 0 : side[0].rbegin()->first; }
    [[nodiscard]] std::int64_t ask() const { return side[1].empty() ? 1'000'000 : side[1].begin()->first; }
};
struct Event {
    std::uint64_t time;
    enum Kind { Background, Jump, Sweep, Cancel } kind;
    std::size_t stock;
    std::uint64_t ref = 0;
    int s = 0;               // side of the resting order (Cancel) or the side being swept (Sweep)
    std::int64_t price = 0;
    bool operator>(const Event& o) const { return time > o.time; }
};

class Exchange {
public:
    Exchange(std::vector<std::string> names, std::uint64_t seed) : rng_(seed) {
        for (std::size_t i = 0; i < names.size(); ++i)
            stocks_.push_back({names[i], static_cast<std::uint16_t>(i + 1), 5000.0 + 1000.0 * static_cast<double>(i), {}});
    }

    std::vector<std::byte> run(std::uint64_t minutes) {
        const std::uint64_t open = clock_time(9, 30), close = open + minutes * kMinute;
        out_.begin('S', 0, clock_time(3, 0)).chr('O').end();
        for (const Stock& s : stocks_) {
            out_.begin('R', s.locate, clock_time(3, 1)).text(s.name, 8).chr('Q').chr('N').num(100u).chr('N').chr('C').text("Z", 2);
            out_.chr('P').chr('N').chr('N').chr('1').chr('N').num(0u).chr('N').end();
        }
        for (const Stock& s : stocks_) {
            out_.begin('H', s.locate, clock_time(3, 2)).text(s.name, 8).chr('T').chr(' ').text("", 4).end();
        }
        out_.begin('S', 0, clock_time(4, 0)).chr('S').end();
        for (int i = 0; i < 80; ++i)
            for (Stock& s : stocks_) add(s, clock_time(9, 0) + static_cast<std::uint64_t>(i) * kMs);
        out_.begin('S', 0, open).chr('Q').end();
        for (std::size_t i = 0; i < stocks_.size(); ++i) {
            const Stock& s = stocks_[i];
            out_.begin('Q', s.locate, open + 1).num(std::uint64_t{1000}).text(s.name, 8).num(price(std::llround(s.value)));
            out_.num(++match_).chr('O').end();
            events_.push({open + 2, Event::Background, i});
            events_.push({open + pick(20 * kSecond), Event::Jump, i});
        }
        std::uint64_t now = open;
        while (events_.top().time < close) {
            const Event e = events_.top();
            events_.pop();
            now = std::max(now + 1, e.time);
            handle(e, now);
        }
        now = std::max(now + 1, close);
        out_.begin('S', 0, now).chr('M').end();
        for (Stock& s : stocks_)
            for (auto& side : s.side)
                for (auto& [p, queue] : side)
                    for (const Resting& r : queue) out_.begin('D', s.locate, ++now).num(r.ref).end();
        out_.begin('S', 0, now + 1).chr('E').end();
        out_.begin('S', 0, now + 2).chr('C').end();
        return std::move(out_.out);
    }

private:
    std::uint64_t pick(std::uint64_t n) { return rng_() % n; }
    double exponential(double mean) { return std::exponential_distribution<double>(1 / mean)(rng_); }
    static std::uint32_t price(std::int64_t ticks) { return static_cast<std::uint32_t>(ticks * kTickSize); }

    void add(Stock& s, std::uint64_t now) {
        const int side = static_cast<int>(pick(2));
        const auto away = static_cast<std::int64_t>(exponential(3.0));
        std::int64_t p = side == 0 ? static_cast<std::int64_t>(std::floor(s.value - 0.4)) - away : static_cast<std::int64_t>(std::ceil(s.value + 0.4)) + away;
        p = side == 0 ? std::min(p, s.ask() - 1) : std::max(p, s.bid() + 1);
        const auto shares = static_cast<std::uint32_t>(100 * (1 + pick(5)));
        const std::uint64_t ref = ++ref_;
        const bool named = pick(20) == 0;
        out_.begin(named ? 'F' : 'A', s.locate, now).num(ref).chr(side == 0 ? 'B' : 'S').num(shares).text(s.name, 8).num(price(p));
        if (named) out_.text("NSDQ", 4);
        out_.end();
        s.side[side][p].push_back({ref, shares});
    }

    // Trade up to `shares` against one side, best price first, no worse than `limit`.
    void take(Stock& s, int side, std::uint32_t shares, std::int64_t limit, std::uint64_t now) {
        while (shares > 0 && !s.side[side].empty()) {
            const auto best = side == 0 ? std::prev(s.side[0].end()) : s.side[1].begin();
            if (side == 0 ? best->first < limit : best->first > limit) return;
            Resting& r = best->second.front();
            const std::uint32_t n = std::min(shares, r.shares);
            if (pick(50) == 0)  // now and then at a price other than the displayed one
                out_.begin('C', s.locate, now).num(r.ref).num(n).num(++match_).chr('Y').num(price(best->first)).end();
            else
                out_.begin('E', s.locate, now).num(r.ref).num(n).num(++match_).end();
            shares -= n;
            r.shares -= n;
            if (r.shares == 0) best->second.pop_front();
            if (best->second.empty()) s.side[side].erase(best);
        }
    }

    void handle(const Event& e, std::uint64_t now) {
        Stock& s = stocks_[e.stock];
        switch (e.kind) {
            case Event::Background: background(s, now); events_.push({now + 1 + static_cast<std::uint64_t>(exponential(40.0 * kMs)), Event::Background, e.stock}); return;
            case Event::Jump: {
                const bool up = pick(2) == 0;
                s.value += (up ? 1.0 : -1.0) * static_cast<double>(3 + pick(5));
                const int stale = up ? 1 : 0;
                for (int i = 0; i < 3; ++i) events_.push({now + 20 * kUs + pick(400 * kUs), Event::Sweep, e.stock, 0, stale});
                for (const auto& [p, queue] : s.side[stale])  // owners of mispriced orders race to cancel
                    if (up ? static_cast<double>(p) < s.value : static_cast<double>(p) > s.value)
                        for (const Resting& r : queue)
                            events_.push({now + 50 * kUs + static_cast<std::uint64_t>(exponential(600.0 * kUs)), Event::Cancel, e.stock, r.ref, stale, p});
                events_.push({now + 5 * kSecond + static_cast<std::uint64_t>(exponential(30.0 * kSecond)), Event::Jump, e.stock});
                return;
            }
            case Event::Sweep: {
                const auto limit = static_cast<std::int64_t>(e.s == 1 ? std::floor(s.value) : std::ceil(s.value));
                take(s, e.s, static_cast<std::uint32_t>(300 + 100 * pick(12)), limit, now);
                return;
            }
            case Event::Cancel: remove(s, e.s, e.price, e.ref, now); return;
        }
    }

    void remove(Stock& s, int side, std::int64_t p, std::uint64_t ref, std::uint64_t now) {
        const auto level = s.side[side].find(p);
        if (level == s.side[side].end()) return;
        const auto it = std::ranges::find(level->second, ref, &Resting::ref);
        if (it == level->second.end()) return;  // too late
        out_.begin('D', s.locate, now).num(ref).end();
        level->second.erase(it);
        if (level->second.empty()) s.side[side].erase(level);
    }

    void background(Stock& s, std::uint64_t now) {
        s.value += std::normal_distribution<double>(0, 0.05)(rng_);
        std::size_t orders = 0;
        for (const auto& side : s.side)
            for (const auto& [p, queue] : side) orders += queue.size();
        const std::uint64_t dice = pick(100);
        if (orders < 60 || dice < 40) {
            add(s, now);
        } else if (dice < 80) {
            const int side = static_cast<int>(pick(2));
            if (s.side[side].size() < 3) return;
            auto level = s.side[side].begin();
            std::advance(level, static_cast<std::ptrdiff_t>(pick(s.side[side].size())));
            Resting& r = level->second[pick(level->second.size())];
            if (dice < 70) {
                remove(s, side, level->first, r.ref, now);
            } else if (dice < 75 && r.shares > 100) {
                out_.begin('X', s.locate, now).num(r.ref).num(100u).end();
                r.shares -= 100;
            } else {  // replace with a new size at the same price: back of the queue
                const Resting fresh{++ref_, static_cast<std::uint32_t>(100 * (1 + pick(5)))};
                out_.begin('U', s.locate, now).num(r.ref).num(fresh.ref).num(fresh.shares).num(price(level->first)).end();
                const std::uint64_t old = r.ref;
                std::erase_if(level->second, [&](const Resting& x) { return x.ref == old; });
                level->second.push_back(fresh);
            }
        } else if (dice < 97) {
            const int side = static_cast<int>(pick(2));
            take(s, side, static_cast<std::uint32_t>(100 * (1 + pick(3))), side == 0 ? 0 : 1'000'000, now);
        } else {
            out_.begin('P', s.locate, now).num(std::uint64_t{0}).chr('B').num(100u).text(s.name, 8);
            out_.num(static_cast<std::uint32_t>((s.bid() + s.ask()) * kTickSize / 2)).num(++match_).end();
        }
    }

    std::mt19937_64 rng_;
    Encoder out_;
    std::vector<Stock> stocks_;
    std::priority_queue<Event, std::vector<Event>, std::greater<>> events_;
    std::uint64_t ref_ = 0, match_ = 0;
};

}  // namespace

int main(int argc, char** argv) try {
    if (argc < 5) {
        std::fprintf(stderr, "usage: %s OUT.itch MINUTES SEED SYMBOL...\n", argv[0]);
        return 2;
    }
    Exchange exchange(std::vector<std::string>(argv + 4, argv + argc), std::strtoull(argv[3], nullptr, 10));
    const std::vector<std::byte> bytes = exchange.run(std::strtoull(argv[2], nullptr, 10));
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(argv[1], "wb"), std::fclose);
    if (!f || std::fwrite(bytes.data(), 1, bytes.size(), f.get()) != bytes.size()) throw std::runtime_error("cannot write the file");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
