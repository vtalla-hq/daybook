#pragma once
// Rebuilds the displayed limit order book of every symbol, order by order, from ITCH messages.
//
// Two choices are template parameters, so the benchmark can compare them on real data: how an order is found from its
// reference number (Index), and how one side's price levels are kept sorted (Levels). DESIGN.md has the measurements.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "itch.hpp"

namespace daybook {

using itch::Price;
using Ref = std::uint64_t;
using Slot = std::uint32_t;  // position in the order pool
inline constexpr Slot kNone = std::numeric_limits<Slot>::max();

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };
[[nodiscard]] constexpr Side opposite(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }

struct Order {
    Price price;
    std::uint32_t shares;
    Slot prev, next;  // neighbours in the queue at this price; prev is older
    std::uint16_t locate;
    Side side;
};

// A price level. `key` grows as the price gets better: the price itself for bids, its complement for asks.
// Both sides can then share one ordering in which the best level has the largest key.
struct Level {
    std::uint32_t key;
    std::uint32_t orders = 0;
    std::uint64_t shares = 0;
    Slot head = kNone, tail = kNone;  // head is the oldest order, first to trade
};
[[nodiscard]] constexpr std::uint32_t to_key(Side s, Price p) { return s == Side::Buy ? p : ~p; }
[[nodiscard]] constexpr Price to_price(Side s, std::uint32_t key) { return s == Side::Buy ? key : ~key; }

// ---- Index: order reference number -> pool slot ----------------------------------------------------------------------

class StdIndex {  // baseline
public:
    [[nodiscard]] Slot find(Ref r) const {
        const auto it = map_.find(r);
        return it == map_.end() ? kNone : it->second;
    }
    void insert(Ref r, Slot s) { map_.emplace(r, s); }
    void erase(Ref r) { map_.erase(r); }

private:
    std::unordered_map<Ref, Slot> map_;
};

// Open addressing with linear probing. Deleting shifts later entries back, so there are no tombstones to clean up.
class FlatIndex {
public:
    FlatIndex() : table_(std::size_t{1} << 16) {}
    [[nodiscard]] Slot find(Ref r) const {
        for (std::size_t i = home(r);; i = (i + 1) & mask()) {
            if (table_[i].slot == kNone) return kNone;
            if (table_[i].ref == r) return table_[i].slot;
        }
    }
    void insert(Ref r, Slot s) {
        if (2 * (size_ + 1) > table_.size()) grow();
        place(r, s);
        ++size_;
    }
    void erase(Ref r) {
        std::size_t i = home(r);
        while (table_[i].ref != r || table_[i].slot == kNone) {
            if (table_[i].slot == kNone) return;
            i = (i + 1) & mask();
        }
        for (std::size_t j = (i + 1) & mask(); table_[j].slot != kNone; j = (j + 1) & mask()) {
            // Move entry j into the hole at i unless its home lies after the hole (cyclically).
            if (((j - home(table_[j].ref)) & mask()) >= ((j - i) & mask())) {
                table_[i] = table_[j];
                i = j;
            }
        }
        table_[i].slot = kNone;
        --size_;
    }

private:
    struct Entry {
        Ref ref = 0;
        Slot slot = kNone;
    };
    [[nodiscard]] std::size_t mask() const { return table_.size() - 1; }
    // Fibonacci hashing: reference numbers are nearly sequential, and the multiply spreads them out.
    [[nodiscard]] std::size_t home(Ref r) const { return static_cast<std::size_t>((r * 0x9E3779B97F4A7C15u) >> 20) & mask(); }
    void place(Ref r, Slot s) {
        std::size_t i = home(r);
        while (table_[i].slot != kNone) i = (i + 1) & mask();
        table_[i] = {r, s};
    }
    void grow() {
        std::vector<Entry> old(table_.size() * 2);
        old.swap(table_);
        for (const Entry& e : old)
            if (e.slot != kNone) place(e.ref, e.slot);
    }
    std::vector<Entry> table_;
    std::size_t size_ = 0;
};

// A two-level array indexed directly by reference number. Works because Nasdaq hands numbers out almost in sequence, so
// live orders are clustered. Pages with no live orders are recycled. A number too large for the page table is refused
// (`can_hold`), which keeps a corrupt message from asking for terabytes.
template <unsigned kPageBits = 10>
class PagedIndex {
public:
    [[nodiscard]] static bool can_hold(Ref r) { return (r >> kPageBits) < kMaxPages; }
    [[nodiscard]] Slot find(Ref r) const {
        const std::size_t p = page_of(r);
        return p < pages_.size() && pages_[p].slots ? pages_[p].slots[r & kPageMask] : kNone;
    }
    void insert(Ref r, Slot s) {
        const std::size_t p = page_of(r);
        if (p >= pages_.size()) pages_.resize(std::max(p + 1, pages_.size() * 2));
        Page& page = pages_[p];
        if (!page.slots) {
            if (spare_.empty()) {
                page.slots = std::make_unique_for_overwrite<Slot[]>(kPageSize);
                std::fill_n(page.slots.get(), kPageSize, kNone);
                ++allocated_;
            } else {
                page.slots = std::move(spare_.back());  // recycled pages are already all kNone
                spare_.pop_back();
            }
        }
        page.slots[r & kPageMask] = s;
        ++page.live;
    }
    void erase(Ref r) {
        const std::size_t p = page_of(r);
        if (find(r) == kNone) return;
        pages_[p].slots[r & kPageMask] = kNone;
        if (--pages_[p].live == 0) spare_.push_back(std::move(pages_[p].slots));
    }
    [[nodiscard]] std::size_t bytes() const { return allocated_ * kPageSize * sizeof(Slot) + pages_.capacity() * sizeof(Page); }

private:
    static constexpr std::size_t kPageSize = std::size_t{1} << kPageBits;
    static constexpr Ref kPageMask = kPageSize - 1;
    static constexpr Ref kMaxPages = Ref{1} << 26;  // reference numbers up to 6.9e10
    struct Page {
        std::unique_ptr<Slot[]> slots;
        std::uint32_t live = 0;
    };
    [[nodiscard]] static std::size_t page_of(Ref r) { return static_cast<std::size_t>(r >> kPageBits); }
    std::vector<Page> pages_;
    std::vector<std::unique_ptr<Slot[]>> spare_;
    std::size_t allocated_ = 0;
};

// ---- Levels: one side of one symbol, sorted --------------------------------------------------------------------------

class MapLevels {  // baseline
public:
    [[nodiscard]] Level* find(std::uint32_t key) {
        const auto it = map_.find(key);
        return it == map_.end() ? nullptr : &it->second;
    }
    Level& get(std::uint32_t key) { return map_.try_emplace(key, Level{key}).first->second; }
    void erase(std::uint32_t key) { map_.erase(key); }
    [[nodiscard]] const Level* best() const { return map_.empty() ? nullptr : &map_.rbegin()->second; }
    [[nodiscard]] std::size_t size() const { return map_.size(); }
    template <class F>  // best first; stops when f returns false
    void for_each(F&& f) const {
        for (auto it = map_.rbegin(); it != map_.rend(); ++it)
            if (!f(it->second)) return;
    }

private:
    std::map<std::uint32_t, Level> map_;
};

// A sorted array with the best level last. Most activity is near the best price, so the search starts there and an
// insertion usually moves only a few levels.
class VecLevels {
public:
    [[nodiscard]] Level* find(std::uint32_t key) {
        const std::size_t i = lower_bound(key);
        return i < v_.size() && v_[i].key == key ? &v_[i] : nullptr;
    }
    Level& get(std::uint32_t key) {
        const std::size_t i = lower_bound(key);
        if (i < v_.size() && v_[i].key == key) return v_[i];
        return *v_.insert(v_.begin() + static_cast<std::ptrdiff_t>(i), Level{key});
    }
    void erase(std::uint32_t key) {
        const std::size_t i = lower_bound(key);
        if (i < v_.size() && v_[i].key == key) v_.erase(v_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    [[nodiscard]] const Level* best() const { return v_.empty() ? nullptr : &v_.back(); }
    [[nodiscard]] std::size_t size() const { return v_.size(); }
    template <class F>
    void for_each(F&& f) const {
        for (auto it = v_.rbegin(); it != v_.rend(); ++it)
            if (!f(*it)) return;
    }

private:
    // First position whose key is >= key: a short walk from the best level, then binary search over the rest.
    [[nodiscard]] std::size_t lower_bound(std::uint32_t key) const {
        std::size_t n = v_.size();
        for (int step = 0; step < 8; ++step) {
            if (n == 0 || v_[n - 1].key < key) return n;
            --n;
        }
        const auto end = v_.begin() + static_cast<std::ptrdiff_t>(n);
        return static_cast<std::size_t>(
            std::lower_bound(v_.begin(), end, key, [](const Level& l, std::uint32_t k) { return l.key < k; }) - v_.begin());
    }
    std::vector<Level> v_;
};

// ---- The book --------------------------------------------------------------------------------------------------------

// Things a correct feed never does. Each one is counted and the message is ignored (or clamped), never trusted.
struct BookErrors {
    std::uint64_t unknown_ref = 0;    // execute, cancel, delete or replace of an order we do not have
    std::uint64_t duplicate_ref = 0;  // add of a reference number that is already live
    std::uint64_t oversize = 0;       // reduction by more shares than the order has left
    std::uint64_t wrong_locate = 0;   // message and order disagree about the symbol
    std::uint64_t bad_field = 0;      // side not B or S, zero shares, or a reference number or symbol out of range
    [[nodiscard]] std::uint64_t total() const { return unknown_ref + duplicate_ref + oversize + wrong_locate + bad_field; }
};

// What one message did to the book.
struct Change {
    enum class Kind : std::uint8_t { None, Add, Execute, Cancel, Delete, Replace };
    Kind kind = Kind::None;  // None: rejected, see BookErrors
    Side side = Side::Buy;
    bool at_best = false;   // the order touched was at the best price of its side (before the change)
    bool at_front = false;  // ... and first in the queue at its price
    std::uint16_t locate = 0;
    Price price = 0;
    std::uint32_t shares = 0;  // added, executed or cancelled; for Replace, shares removed from the old order
    Price new_price = 0;       // Replace only
    std::uint32_t new_shares = 0;
};

template <class Index = PagedIndex<>, class Levels = VecLevels>
class Book {
public:
    // Symbols are locate codes below `symbols`; the default covers every possible code.
    explicit Book(std::size_t symbols = 65536) : sides_(2 * symbols) {}

    Change apply(const itch::AddOrder& m) { return add(m.ref(), m.locate(), m.side(), m.shares(), m.price()); }
    Change apply(const itch::AddOrderMpid& m) { return add(m.ref(), m.locate(), m.side(), m.shares(), m.price()); }
    Change apply(const itch::OrderExecuted& m) { return reduce(m.ref(), m.locate(), m.shares(), Change::Kind::Execute); }
    Change apply(const itch::OrderExecutedPrice& m) { return reduce(m.ref(), m.locate(), m.shares(), Change::Kind::Execute); }
    Change apply(const itch::OrderCancel& m) { return reduce(m.ref(), m.locate(), m.shares(), Change::Kind::Cancel); }
    Change apply(const itch::OrderDelete& m) {
        const Slot s = lookup(m.ref(), m.locate());
        if (s == kNone) return {};
        const Change c = describe(s, Change::Kind::Delete, pool_[s].shares);
        remove(m.ref(), s);
        return c;
    }
    Change apply(const itch::OrderReplace& m) {
        const Slot s = lookup(m.old_ref(), m.locate());
        if (s == kNone) return {};
        if (!acceptable(m.new_ref(), m.shares())) return {};
        Change c = describe(s, Change::Kind::Replace, pool_[s].shares);
        c.new_price = m.price();
        c.new_shares = m.shares();
        remove(m.old_ref(), s);
        insert(m.new_ref(), c.locate, c.side, m.shares(), m.price());  // new number, back of the queue
        return c;
    }

    // Best level of one side, or null. `to_price(side, level->key)` gives its price.
    [[nodiscard]] const Level* best(std::uint16_t locate, Side side) const { return levels(locate, side).best(); }
    [[nodiscard]] Price best_price(std::uint16_t locate, Side side) const {  // 0 if that side is empty
        const Level* l = best(locate, side);
        return l ? to_price(side, l->key) : 0;
    }
    [[nodiscard]] const Levels& levels(std::uint16_t locate, Side side) const { return sides_[index(locate, side)]; }
    // Shares displayed at one price, 0 if none.
    [[nodiscard]] std::uint64_t shares_at(std::uint16_t locate, Side side, Price price) {
        const Level* l = sides_[index(locate, side)].find(to_key(side, price));
        return l ? l->shares : 0;
    }
    [[nodiscard]] const Order* order(Ref r) const {
        const Slot s = index_.find(r);
        return s == kNone ? nullptr : &pool_[s];
    }
    [[nodiscard]] Slot slot_of(Ref r) const { return index_.find(r); }  // reused once the order is gone
    [[nodiscard]] const Order& at(Slot s) const { return pool_[s]; }  // to walk a queue from Level::head
    [[nodiscard]] std::size_t live_orders() const { return live_; }
    [[nodiscard]] std::size_t peak_orders() const { return pool_.size(); }
    [[nodiscard]] const BookErrors& errors() const { return errors_; }
    [[nodiscard]] const Index& ref_index() const { return index_; }

private:
    [[nodiscard]] static std::size_t index(std::uint16_t locate, Side side) {
        return 2 * std::size_t{locate} + static_cast<std::size_t>(side);
    }

    bool acceptable(Ref ref, std::uint32_t shares) {
        bool in_range = true;
        if constexpr (requires { Index::can_hold(ref); }) in_range = Index::can_hold(ref);
        if (shares == 0 || !in_range) {
            ++errors_.bad_field;
            return false;
        }
        if (index_.find(ref) != kNone) {
            ++errors_.duplicate_ref;
            return false;
        }
        return true;
    }

    Change add(Ref ref, std::uint16_t locate, char side_char, std::uint32_t shares, Price price) {
        if ((side_char != 'B' && side_char != 'S') || 2 * std::size_t{locate} >= sides_.size()) {
            ++errors_.bad_field;
            return {};
        }
        if (!acceptable(ref, shares)) return {};
        const Side side = side_char == 'B' ? Side::Buy : Side::Sell;
        insert(ref, locate, side, shares, price);
        return {.kind = Change::Kind::Add, .side = side, .locate = locate, .price = price, .shares = shares};
    }

    [[nodiscard]] Slot lookup(Ref ref, std::uint16_t locate) {
        const Slot s = index_.find(ref);
        if (s == kNone) {
            ++errors_.unknown_ref;
        } else if (pool_[s].locate != locate) {
            ++errors_.wrong_locate;
            return kNone;
        }
        return s;
    }

    [[nodiscard]] Change describe(Slot s, Change::Kind kind, std::uint32_t shares) const {
        const Order& o = pool_[s];
        const Level* top = best(o.locate, o.side);
        return {.kind = kind,
                .side = o.side,
                .at_best = top->key == to_key(o.side, o.price),
                .at_front = o.prev == kNone,
                .locate = o.locate,
                .price = o.price,
                .shares = shares};
    }

    Change reduce(Ref ref, std::uint16_t locate, std::uint32_t shares, Change::Kind kind) {
        const Slot s = lookup(ref, locate);
        if (s == kNone) return {};
        Order& o = pool_[s];
        if (shares > o.shares) {
            ++errors_.oversize;
            shares = o.shares;
        }
        const Change c = describe(s, kind, shares);
        if (shares == o.shares) {
            remove(ref, s);
        } else {
            o.shares -= shares;
            sides_[index(o.locate, o.side)].find(to_key(o.side, o.price))->shares -= shares;
        }
        return c;
    }

    void insert(Ref ref, std::uint16_t locate, Side side, std::uint32_t shares, Price price) {
        Slot s = free_;
        if (s == kNone) {
            s = static_cast<Slot>(pool_.size());
            pool_.emplace_back();
        } else {
            free_ = pool_[s].next;
        }
        Level& level = sides_[index(locate, side)].get(to_key(side, price));
        pool_[s] = {price, shares, level.tail, kNone, locate, side};
        (level.tail == kNone ? level.head : pool_[level.tail].next) = s;
        level.tail = s;
        level.shares += shares;
        ++level.orders;
        index_.insert(ref, s);
        ++live_;
    }

    void remove(Ref ref, Slot s) {
        const Order o = pool_[s];
        Levels& side = sides_[index(o.locate, o.side)];
        const std::uint32_t key = to_key(o.side, o.price);
        Level& level = *side.find(key);
        (o.prev == kNone ? level.head : pool_[o.prev].next) = o.next;
        (o.next == kNone ? level.tail : pool_[o.next].prev) = o.prev;
        level.shares -= o.shares;
        if (--level.orders == 0) side.erase(key);
        pool_[s].next = free_;
        free_ = s;
        index_.erase(ref);
        --live_;
    }

    Index index_;
    std::vector<Order> pool_;
    Slot free_ = kNone;
    std::vector<Levels> sides_;
    std::size_t live_ = 0;
    BookErrors errors_;
};

// Pass any ITCH message to a book; messages that do not touch it return Kind::None.
template <class B, class M>
Change apply(B& book, const M& m) {
    if constexpr (requires { book.apply(m); })
        return book.apply(m);
    else
        return {};
}

}  // namespace daybook
