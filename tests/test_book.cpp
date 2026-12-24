#include <doctest/doctest.h>

#include <deque>
#include <map>
#include <random>
#include <unordered_set>

#include "book.hpp"
#include "textbook.hpp"
#include "encode.hpp"

using namespace daybook;
using Kind = Change::Kind;

namespace {

constexpr std::uint16_t kLoc = 9;

// Sends messages through the real parser, so these tests cover the whole path from bytes to book.
template <class B>
struct Feed {
    B book;
    Change send(Encoder& e) {
        e.end();
        Change c;
        const auto r = itch::parse_frames(e.out, [&](const auto& m) { c = apply(book, m); });
        CHECK(r.messages == 1);
        return c;
    }
    Change add(Ref ref, char side, std::uint32_t shares, Price price, std::uint16_t loc = kLoc) {
        Encoder e;
        return send(e.begin('A', loc, 1).num(ref).chr(side).num(shares).text("T", 8).num(price));
    }
    Change exec(Ref ref, std::uint32_t shares, std::uint16_t loc = kLoc) {
        Encoder e;
        return send(e.begin('E', loc, 1).num(ref).num(shares).num(std::uint64_t{1}));
    }
    Change exec_at(Ref ref, std::uint32_t shares, Price price) {
        Encoder e;
        return send(e.begin('C', kLoc, 1).num(ref).num(shares).num(std::uint64_t{1}).chr('Y').num(price));
    }
    Change cancel(Ref ref, std::uint32_t shares) {
        Encoder e;
        return send(e.begin('X', kLoc, 1).num(ref).num(shares));
    }
    Change del(Ref ref) {
        Encoder e;
        return send(e.begin('D', kLoc, 1).num(ref));
    }
    Change replace(Ref old_ref, Ref new_ref, std::uint32_t shares, Price price) {
        Encoder e;
        return send(e.begin('U', kLoc, 1).num(old_ref).num(new_ref).num(shares).num(price));
    }
    std::vector<std::uint32_t> queue(Side side, Price price) {
        std::vector<std::uint32_t> out;
        book.levels(kLoc, side).for_each([&](const Level& l) {
            if (to_price(side, l.key) == price)
                for (Slot s = l.head; s != kNone; s = book.at(s).next) out.push_back(book.at(s).shares);
            return true;
        });
        return out;
    }
};

using Queue = std::vector<std::uint32_t>;

}  // namespace

#define BOOKS Book<StdIndex, MapLevels>, Book<FlatIndex, VecLevels>, Book<PagedIndex<>, VecLevels>, Book<PagedIndex<>, MapLevels>

TEST_CASE_TEMPLATE("price-time order, partial fills, cancels, deletes", B, BOOKS) {
    Feed<B> f;
    CHECK(f.book.best(kLoc, Side::Buy) == nullptr);
    f.add(1, 'B', 100, 5000);
    f.add(2, 'B', 200, 5000);
    f.add(3, 'B', 300, 5100);
    f.add(4, 'S', 400, 5300);
    f.add(5, 'S', 500, 5200);
    CHECK(f.book.best_price(kLoc, Side::Buy) == 5100);
    CHECK(f.book.best_price(kLoc, Side::Sell) == 5200);

    Change c = f.exec(3, 300);
    CHECK(c.kind == Kind::Execute);
    CHECK(c.at_best);
    CHECK(c.at_front);
    CHECK(f.book.best_price(kLoc, Side::Buy) == 5000);  // the emptied level is gone

    c = f.exec(2, 50);  // second in the queue: allowed, but reported
    CHECK(c.at_best);
    CHECK_FALSE(c.at_front);
    CHECK(f.queue(Side::Buy, 5000) == Queue{100, 150});  // a partial fill keeps its place
    f.cancel(1, 40);
    CHECK(f.queue(Side::Buy, 5000) == Queue{60, 150});  // so does a partial cancel
    CHECK(f.book.best(kLoc, Side::Buy)->shares == 210);

    c = f.exec_at(4, 100, 5250);  // away from the best price
    CHECK_FALSE(c.at_best);
    CHECK(c.price == 5300);  // the order's own price, not the execution price
    CHECK(f.queue(Side::Sell, 5300) == Queue{300});

    f.del(5);
    CHECK(f.book.best_price(kLoc, Side::Sell) == 5300);
    CHECK(f.book.live_orders() == 3);
    CHECK(f.book.errors().total() == 0);
}

TEST_CASE_TEMPLATE("replace loses priority, keeps side and symbol, and can move price", B, BOOKS) {
    Feed<B> f;
    f.add(1, 'S', 10, 5000);
    f.add(2, 'S', 20, 5000);
    Change c = f.replace(1, 3, 10, 5000);
    CHECK(c.kind == Kind::Replace);
    CHECK(c.side == Side::Sell);
    CHECK(f.queue(Side::Sell, 5000) == Queue{20, 10});
    CHECK(f.book.order(1) == nullptr);
    c = f.replace(2, 4, 5, 4900);
    CHECK(c.price == 5000);
    CHECK(c.shares == 20);
    CHECK(c.new_price == 4900);
    CHECK(f.book.best_price(kLoc, Side::Sell) == 4900);
    CHECK(f.book.errors().total() == 0);
}

TEST_CASE_TEMPLATE("messages that a correct feed never sends are counted and change nothing", B, BOOKS) {
    Feed<B> f;
    f.add(1, 'B', 100, 5000);
    CHECK(f.exec(2, 1).kind == Kind::None);
    CHECK(f.del(2).kind == Kind::None);
    CHECK(f.replace(2, 3, 1, 1).kind == Kind::None);
    CHECK(f.book.errors().unknown_ref == 3);
    CHECK(f.add(1, 'S', 5, 6000).kind == Kind::None);
    CHECK(f.replace(1, 1, 5, 6000).kind == Kind::None);
    CHECK(f.book.errors().duplicate_ref == 2);
    CHECK(f.add(5, 'X', 5, 6000).kind == Kind::None);
    CHECK(f.add(5, 'B', 0, 6000).kind == Kind::None);
    CHECK(f.book.errors().bad_field == 2);
    CHECK(f.exec(1, 1, kLoc + 1).kind == Kind::None);
    CHECK(f.book.errors().wrong_locate == 1);
    CHECK(f.queue(Side::Buy, 5000) == Queue{100});
    CHECK(f.cancel(1, 101).shares == 100);  // clamped: sizes never go negative
    CHECK(f.book.errors().oversize == 1);
    CHECK(f.book.live_orders() == 0);
}

TEST_CASE("extreme prices and symbols stay apart") {
    Feed<Book<>> f;
    f.add(1, 'B', 1, 0);
    f.add(2, 'B', 1, 0xFFFFFFFF, 0);
    f.add(3, 'S', 1, 0xFFFFFFFF, 65535);
    f.add(4, 'S', 1, 0, 65535);
    CHECK(f.book.best(kLoc, Side::Buy) != nullptr);
    CHECK(f.book.best_price(0, Side::Buy) == 0xFFFFFFFF);
    CHECK(f.book.best_price(65535, Side::Sell) == 0);
    CHECK(f.book.levels(65535, Side::Sell).size() == 2);
    CHECK(f.add(Ref{1} << 60, 'B', 1, 1).kind == Kind::None);  // would need a page table of terabytes
    CHECK(f.book.errors().bad_field == 1);
}

// The obvious slow book: every level is a queue of (ref, shares), found by scanning.
struct SlowBook {
    std::map<std::pair<int, Price>, std::deque<std::pair<Ref, std::uint32_t>>> levels;  // (side, price) -> queue

    std::pair<decltype(levels)::iterator, std::size_t> find(Ref ref) {
        for (auto it = levels.begin(); it != levels.end(); ++it)
            for (std::size_t i = 0; i < it->second.size(); ++i)
                if (it->second[i].first == ref) return {it, i};
        return {levels.end(), 0};
    }
    void add(Ref ref, int side, std::uint32_t shares, Price price) { levels[{side, price}].push_back({ref, shares}); }
    int take(Ref ref, std::uint32_t shares) {
        const auto [it, i] = find(ref);
        const int side = it->first.first;
        it->second[i].second -= shares;
        if (it->second[i].second == 0) it->second.erase(it->second.begin() + static_cast<std::ptrdiff_t>(i));
        if (it->second.empty()) levels.erase(it);
        return side;
    }
};

TEST_CASE_TEMPLATE("random operations agree with a slow book after every step", B, BOOKS) {
    std::mt19937_64 rng(11);
    Feed<B> f;
    SlowBook slow;
    std::map<Ref, std::uint32_t> live;
    Ref next = 1;
    const auto pick = [&](std::uint64_t n) { return rng() % n; };
    for (int step = 0; step < 6000; ++step) {
        const std::uint64_t op = live.empty() ? 0 : pick(10);
        auto it = live.begin();
        if (!live.empty()) std::advance(it, static_cast<std::ptrdiff_t>(pick(live.size())));
        if (op <= 3) {
            // Jumps make some pages of the index sparse. 40 prices a side is more than the vector's linear walk.
            next += pick(20) == 0 ? 5000 : 1 + pick(3);
            const int side = static_cast<int>(pick(2));
            const auto shares = static_cast<std::uint32_t>(1 + pick(500));
            const auto price = static_cast<Price>(1000 + pick(40));
            f.add(next, side == 0 ? 'B' : 'S', shares, price);
            slow.add(next, side, shares, price);
            live[next] = shares;
        } else if (op <= 6) {
            const auto shares = static_cast<std::uint32_t>(1 + pick(it->second));
            op == 4 ? f.cancel(it->first, shares) : f.exec(it->first, shares);
            slow.take(it->first, shares);
            if ((it->second -= shares) == 0) live.erase(it);
        } else if (op == 7) {
            const auto shares = static_cast<std::uint32_t>(1 + pick(500));
            const auto price = static_cast<Price>(1000 + pick(40));
            ++next;
            f.replace(it->first, next, shares, price);
            slow.add(next, slow.take(it->first, it->second), shares, price);
            live.erase(it);
            live[next] = shares;
        } else {
            f.del(it->first);
            slow.take(it->first, it->second);
            live.erase(it);
        }
        // Compare every level, its totals and its queue, best first.
        std::size_t seen = 0;
        bool same = true;
        for (const Side side : {Side::Buy, Side::Sell}) {
            std::uint64_t last_key = std::uint64_t{1} << 40;
            f.book.levels(kLoc, side).for_each([&](const Level& l) {
                same &= l.key < last_key;
                last_key = l.key;
                const auto want = slow.levels.find({static_cast<int>(side), to_price(side, l.key)});
                if (want == slow.levels.end() || want->second.size() != l.orders) return same = false;
                std::uint64_t total = 0;
                Slot s = l.head;
                for (const auto& [ref, shares] : want->second) {
                    same &= f.book.order(ref) == &f.book.at(s) && f.book.at(s).shares == shares;
                    total += shares;
                    s = f.book.at(s).next;
                }
                same &= s == kNone && total == l.shares;
                ++seen;
                return true;
            });
        }
        REQUIRE(same);
        REQUIRE(seen == slow.levels.size());
        REQUIRE(f.book.live_orders() == live.size());
    }
    CHECK(f.book.errors().total() == 0);
}

TEST_CASE_TEMPLATE("an index survives heavy churn", I, StdIndex, FlatIndex, PagedIndex<>) {
    std::mt19937_64 rng(3);
    I index;
    std::unordered_map<Ref, Slot> want;
    std::vector<Ref> live;
    for (int step = 0; step < 400'000; ++step) {
        const bool grow = live.size() < 1000 || (live.size() < 60'000 && rng() % 100 < 52);
        if (grow) {
            const Ref r = static_cast<Ref>(step) * (rng() % 50 == 0 ? 4096 : 1) + 1;  // clustered with outliers
            if (want.contains(r)) continue;
            index.insert(r, static_cast<Slot>(step));
            want[r] = static_cast<Slot>(step);
            live.push_back(r);
        } else {
            const std::size_t i = rng() % live.size();
            index.erase(live[i]);
            want.erase(live[i]);
            CHECK(index.find(live[i]) == kNone);
            live[i] = live.back();
            live.pop_back();
        }
        if (step % 1000 == 0) CHECK(index.find(static_cast<Ref>(step) + 3'000'000'000) == kNone);
    }
    bool same = true;
    for (const auto& [r, s] : want) same &= index.find(r) == s;
    CHECK(same);
}

TEST_CASE("the benchmark's textbook book reports the same changes as ours") {
    std::mt19937_64 rng(5);
    Encoder e;
    Ref next = 1;
    for (int i = 0; i < 40'000; ++i) {  // about one message in five names an order that is gone, or takes too much
        const auto ref = next - 1 - rng() % std::min<Ref>(next, 40);
        const auto shares = static_cast<std::uint32_t>(rng() % 300);
        const auto price = static_cast<Price>(1000 + rng() % 30);
        const auto loc = static_cast<std::uint16_t>(1 + rng() % 50 / 49);
        const auto t = static_cast<std::uint64_t>(i);
        switch (rng() % 7) {
            case 0: case 1: case 2: e.begin('A', loc, t).num(next++).chr(rng() % 2 ? 'B' : 'S').num(shares).text("T", 8).num(price).end(); break;
            case 3: e.begin('E', loc, t).num(ref).num(shares).num(Ref{1}).end(); break;
            case 4: e.begin('X', loc, t).num(ref).num(shares).end(); break;
            case 5: e.begin('D', loc, t).num(ref).end(); break;
            default: e.begin('U', loc, t).num(ref).num(next++).num(shares).num(price).end();
        }
    }
    Book<> ours;
    Textbook theirs;
    bool same = true;
    std::size_t changes = 0;
    static_cast<void>(itch::parse_frames(std::span<const std::byte>(e.out), [&](const auto& m) {
        const Change a = apply(ours, m), b = apply(theirs, m);
        changes += a.kind != Change::Kind::None;
        same &= a.kind == b.kind && a.side == b.side && a.at_best == b.at_best && a.at_front == b.at_front && a.locate == b.locate &&
                a.price == b.price && a.shares == b.shares && a.new_price == b.new_price && a.new_shares == b.new_shares;
        same &= ours.live_orders() == theirs.live_orders() && ours.errors().total() == theirs.errors().total();
    }));
    CHECK(same);
    CHECK(changes > 20'000);
    CHECK(ours.errors().total() > 1000);
}
