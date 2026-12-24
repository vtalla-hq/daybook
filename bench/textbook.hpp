#pragma once
// The usual textbook order book, as a fair baseline for the benchmark: a hash map from reference number to order, a tree of
// prices for each side, and in every order a pointer to its price level. A cancel or an execution then never searches the
// tree. The hash map is sized in advance, so it never has to grow. Same results and same error checks as Book.
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

#include "book.hpp"

namespace daybook {

class Textbook {
public:
    explicit Textbook(std::size_t symbols = 65536) : sides_(2 * symbols) { orders_.reserve(std::size_t{1} << 22); }

    Change apply(const itch::AddOrder& m) { return add(m.ref(), m.locate(), m.side(), m.shares(), m.price()); }
    Change apply(const itch::AddOrderMpid& m) { return add(m.ref(), m.locate(), m.side(), m.shares(), m.price()); }
    Change apply(const itch::OrderExecuted& m) { return reduce(m.ref(), m.locate(), m.shares(), Change::Kind::Execute); }
    Change apply(const itch::OrderExecutedPrice& m) { return reduce(m.ref(), m.locate(), m.shares(), Change::Kind::Execute); }
    Change apply(const itch::OrderCancel& m) { return reduce(m.ref(), m.locate(), m.shares(), Change::Kind::Cancel); }
    Change apply(const itch::OrderDelete& m) {
        const auto it = find(m.ref(), m.locate());
        if (it == orders_.end()) return {};
        const Change c = describe(it->second, Change::Kind::Delete, it->second.shares);
        remove(it);
        return c;
    }
    Change apply(const itch::OrderReplace& m) {
        const auto it = find(m.old_ref(), m.locate());
        if (it == orders_.end() || !acceptable(m.new_ref(), m.shares())) return {};
        Change c = describe(it->second, Change::Kind::Replace, it->second.shares);
        c.new_price = m.price();
        c.new_shares = m.shares();
        remove(it);
        insert(m.new_ref(), c.locate, c.side, m.shares(), m.price());
        return c;
    }
    [[nodiscard]] const BookErrors& errors() const { return errors_; }
    [[nodiscard]] std::size_t live_orders() const { return orders_.size(); }

private:
    struct Order;
    struct Level {
        std::uint64_t shares = 0;
        std::uint32_t orders = 0;
        Order *head = nullptr, *tail = nullptr;
    };
    using Tree = std::map<std::uint32_t, Level>;  // by to_key, so the best price is always last
    struct Order {
        Price price;
        std::uint32_t shares;
        Order *prev, *next;
        Level* level;
        std::uint16_t locate;
        Side side;
    };
    using Map = std::unordered_map<Ref, Order>;  // its elements never move, so pointers to them stay good

    [[nodiscard]] Tree& tree(std::uint16_t locate, Side side) { return sides_[2 * std::size_t{locate} + static_cast<std::size_t>(side)]; }
    Map::iterator find(Ref ref, std::uint16_t locate) {
        const auto it = orders_.find(ref);
        if (it == orders_.end()) {
            ++errors_.unknown_ref;
        } else if (it->second.locate != locate) {
            ++errors_.wrong_locate;
            return orders_.end();
        }
        return it;
    }
    bool acceptable(Ref ref, std::uint32_t shares) {
        if (shares == 0) return ++errors_.bad_field, false;
        if (orders_.contains(ref)) return ++errors_.duplicate_ref, false;
        return true;
    }
    Change describe(const Order& o, Change::Kind kind, std::uint32_t shares) {
        return {.kind = kind,
                .side = o.side,
                .at_best = &tree(o.locate, o.side).rbegin()->second == o.level,
                .at_front = o.prev == nullptr,
                .locate = o.locate,
                .price = o.price,
                .shares = shares};
    }
    Change add(Ref ref, std::uint16_t locate, char side_char, std::uint32_t shares, Price price) {
        if ((side_char != 'B' && side_char != 'S') || 2 * std::size_t{locate} >= sides_.size()) return ++errors_.bad_field, Change{};
        if (!acceptable(ref, shares)) return {};
        const Side side = side_char == 'B' ? Side::Buy : Side::Sell;
        insert(ref, locate, side, shares, price);
        return {.kind = Change::Kind::Add, .side = side, .locate = locate, .price = price, .shares = shares};
    }
    Change reduce(Ref ref, std::uint16_t locate, std::uint32_t shares, Change::Kind kind) {
        const auto it = find(ref, locate);
        if (it == orders_.end()) return {};
        Order& o = it->second;
        if (shares > o.shares) ++errors_.oversize, shares = o.shares;
        const Change c = describe(o, kind, shares);
        if (shares == o.shares) {
            remove(it);
        } else {
            o.shares -= shares;
            o.level->shares -= shares;
        }
        return c;
    }
    void insert(Ref ref, std::uint16_t locate, Side side, std::uint32_t shares, Price price) {
        Level& level = tree(locate, side)[to_key(side, price)];
        Order& o = orders_.try_emplace(ref, Order{price, shares, level.tail, nullptr, &level, locate, side}).first->second;
        (level.tail == nullptr ? level.head : level.tail->next) = &o;
        level.tail = &o;
        level.shares += shares;
        ++level.orders;
    }
    void remove(Map::iterator it) {
        const Order& o = it->second;
        Level& level = *o.level;
        (o.prev == nullptr ? level.head : o.prev->next) = o.next;
        (o.next == nullptr ? level.tail : o.next->prev) = o.prev;
        level.shares -= o.shares;
        if (--level.orders == 0) tree(o.locate, o.side).erase(to_key(o.side, o.price));
        orders_.erase(it);
    }

    Map orders_;
    std::vector<Tree> sides_;
    BookErrors errors_;
};

}  // namespace daybook
