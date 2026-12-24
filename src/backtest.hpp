#pragma once
// Replays one symbol's real order flow and asks what a small passive market maker would have earned in it.
//
// The simulated maker is never in the real book. Its orders are tracked beside it: where they would stand in the queue,
// and whether real trades would have reached them. Nobody reacts to them, which is a fair approximation only for orders
// that are small compared with the market. Rules are in DESIGN.md, "Fill models".
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "book.hpp"
#include "session.hpp"

namespace daybook::backtest {

inline constexpr std::int64_t kTick = 100;  // $0.01

enum class Fill : std::uint8_t {
    Optimistic,   // always first in the queue
    Queue,        // real queue position: every displayed order ahead is known from the feed
    Pessimistic,  // only when the market trades strictly through our price
};

struct Settings {
    Fill fill = Fill::Queue;
    std::uint64_t latency = 0;   // from a market event to our reaction taking effect at the exchange, ns
    std::int64_t size = 100;     // shares per quote
    std::int64_t max_position = 500;
    double rebate = 0.0018;      // dollars per share, for adding liquidity
    double take_fee = 0.0030;    // dollars per share, for the closing trade
    std::uint64_t from = 0, to = 0;  // quoting period; the position is closed at the end
};

struct Market {  // what a strategy may look at: the state just after the latest message
    std::uint64_t time;
    std::int64_t bid, ask;  // best displayed prices, 1/10,000 dollars
    std::int64_t position;
};
struct Quotes {
    std::int64_t bid = 0, ask = 0;  // 0: no quote on that side
    bool operator==(const Quotes&) const = default;
};

// ---- Strategies ------------------------------------------------------------------------------------------------------

// Baseline: always join the best bid and the best ask.
struct Join {
    Quotes operator()(const Market& m) { return {m.bid, m.ask}; }
};

// Avellaneda and Stoikov (2008), with a rolling horizon in place of a terminal time:
//   reservation price  r = mid - q * gamma * sigma^2 * tau
//   half spread        d = gamma * sigma^2 * tau / 2 + ln(1 + gamma / k) / gamma
// q is the position in lots, prices are in ticks, sigma^2 is ticks^2 per second.
struct AvellanedaStoikov {
    double gamma, k, tau = 60;
    double variance;                 // starting value, from the calibration period
    std::int64_t lot = 100;
    std::uint64_t half_life = 60 * kSecond;

    std::uint64_t next_sample = 0;
    double last_mid = 0;

    Quotes operator()(const Market& m) {
        const double mid = static_cast<double>(m.bid + m.ask) / 2 / kTick;
        if (next_sample == 0) next_sample = m.time + kSecond, last_mid = mid;
        while (m.time >= next_sample) {  // one-second mid changes, exponentially weighted
            const double w = std::exp2(-static_cast<double>(kSecond) / static_cast<double>(half_life));
            variance = w * variance + (1 - w) * (mid - last_mid) * (mid - last_mid);
            last_mid = mid;
            next_sample += kSecond;
        }
        const double risk = gamma * variance * tau;
        const double r = mid - static_cast<double>(m.position) / static_cast<double>(lot) * risk;
        const double d = risk / 2 + std::log1p(gamma / k) / gamma;
        const auto bid = static_cast<std::int64_t>(std::floor(r - d + 1e-9)) * kTick;
        const auto ask = static_cast<std::int64_t>(std::ceil(r + d - 1e-9)) * kTick;
        return {std::clamp<std::int64_t>(bid, kTick, m.ask - kTick), std::max(ask, m.bid + kTick)};  // stay passive
    }
};

// ---- Results ---------------------------------------------------------------------------------------------------------

struct Trade {
    std::uint64_t time;
    int side;  // +1 we bought, -1 we sold
    std::int64_t price, shares;
    double mid;  // just before the fill, dollars
};

struct Result {
    std::vector<Trade> trades;
    std::vector<double> equity;  // marked to the mid at the end of every five minutes, after fees; then the final value
    double edge = 0;       // dollars: distance from the mid at each fill, in our favour
    double rebates = 0;
    double closing_cost = 0;  // spread and fee paid to close the position
    double final = 0;
    std::int64_t max_abs_position = 0;
    std::uint64_t messages_sent = 0, rejected = 0;
};

// ---- The simulated maker ---------------------------------------------------------------------------------------------

template <class Strategy>
class Maker {
public:
    Maker(Settings s, Strategy strategy) : s_(s), strategy_(std::move(strategy)), next_mark_(s.from + 5 * kMinute) {}

    // Called before the message at `now` is applied: orders that reached the exchange earlier take their place.
    template <class B>
    void before(std::uint64_t now, std::uint16_t locate, B& book, std::uint64_t sequence) {
        while (next_mark_ <= std::min(now, s_.to) && next_mark_ <= s_.to) {
            result_.equity.push_back(equity());
            next_mark_ += 5 * kMinute;
        }
        if (!closed_ && now >= s_.to) close();
        while (!pending_.empty() && pending_.front().arrives < now) {
            const Pending p = pending_.front();
            pending_.pop_front();
            place(p, Side::Buy, p.quotes.bid, locate, book, sequence);
            place(p, Side::Sell, p.quotes.ask, locate, book, sequence);
        }
    }

    // Called after a message changed the book. `order_sequence` says when the order it touched joined its queue.
    // `trade_price` is the execution price, 0 if nothing traded; `hidden` marks trades against non-displayed orders.
    void after(std::uint64_t now, const Change& c, std::uint64_t order_sequence, std::int64_t trade_price, std::uint32_t traded,
               bool hidden, std::int64_t bid, std::int64_t ask, bool open) {
        if (closed_ || now < s_.from) return;
        for (const Side side : {Side::Buy, Side::Sell}) match(now, side, c, order_sequence, trade_price, traded, hidden);
        if (open) bid_ = bid, ask_ = ask;  // after matching: a fill's edge is measured from the mid just before it
        if (!open) {
            want({}, now);
            return;
        }
        Quotes q = strategy_(Market{now, bid, ask, position_});
        if (position_ + s_.size > s_.max_position) q.bid = 0;
        if (position_ - s_.size < -s_.max_position) q.ask = 0;
        want(q, now);
    }

    void close() {
        if (closed_) return;
        closed_ = true;
        // Cross the spread for the whole position at the last quote. Depth is ignored: the position is a few hundred shares.
        const double mid = static_cast<double>(bid_ + ask_) / 2e4;
        const double shares = static_cast<double>(std::abs(position_));
        result_.closing_cost = shares * (static_cast<double>(ask_ - bid_) / 2e4 + s_.take_fee);
        cash_ += static_cast<double>(position_) * mid - result_.closing_cost;
        position_ = 0;
        result_.final = cash_;
        result_.equity.push_back(cash_);
    }

    [[nodiscard]] const Result& result() const { return result_; }
    // For the viewer: what is resting now (0 if nothing), the position, and the profit marked to the mid.
    [[nodiscard]] Quotes live_prices() const {
        return {live_[0].shares != 0 ? live_[0].price : 0, live_[1].shares != 0 ? live_[1].price : 0};
    }
    [[nodiscard]] std::int64_t position() const { return position_; }
    [[nodiscard]] double equity() const { return cash_ + static_cast<double>(position_) * static_cast<double>(bid_ + ask_) / 2e4; }

private:
    struct Pending {
        std::uint64_t arrives;
        Quotes quotes;
    };
    struct Live {
        std::int64_t price = 0;      // 0: no order
        std::int64_t shares = 0;
        std::int64_t ahead = 0;      // displayed shares in front of us
        std::uint64_t sequence = 0;  // orders that joined at or after this are behind us
    };

    void want(const Quotes& q, std::uint64_t now) {
        // Ask again after a fill: the last request may be the same prices with an order that no longer exists.
        if (q == wanted_ && !refill_) return;
        wanted_ = q;
        refill_ = false;
        pending_.push_back({now + s_.latency, q});
        ++result_.messages_sent;
    }

    template <class B>
    void place(const Pending& p, Side side, std::int64_t price, std::uint16_t locate, B& book, std::uint64_t sequence) {
        Live& live = live_[static_cast<std::size_t>(side)];
        if (live.price == price && live.shares != 0) return;  // unchanged, so it keeps its place
        live = {};
        if (price == 0 || p.arrives >= s_.to) return;
        const std::int64_t other = book.best_price(locate, opposite(side));
        if (other != 0 && (side == Side::Buy ? price >= other : price <= other)) {
            ++result_.rejected;  // post-only: it would have traded on arrival
            refill_ = true;
            return;
        }
        live = {price, s_.size, static_cast<std::int64_t>(book.shares_at(locate, side, static_cast<Price>(price))), sequence};
    }

    void match(std::uint64_t now, Side side, const Change& c, std::uint64_t order_sequence, std::int64_t trade_price,
               std::uint32_t traded, bool hidden) {
        Live& live = live_[static_cast<std::size_t>(side)];
        if (live.shares == 0) return;
        const auto worse = [&](std::int64_t price) { return side == Side::Buy ? price < live.price : price > live.price; };
        std::int64_t fill = 0;
        const bool ours = !hidden && c.kind != Change::Kind::None && c.side == side;  // the message touched our side of the book

        // A trade against our side at a worse price than ours: we would have traded first, under any model.
        if (trade_price != 0 && (ours || hidden) && worse(trade_price)) fill = traded;

        if (ours && c.price == live.price && c.kind != Change::Kind::Add) {
            const bool in_front = order_sequence < live.sequence;
            if (in_front) live.ahead -= c.shares;
            if (c.kind == Change::Kind::Execute && trade_price == live.price) {
                if (s_.fill == Fill::Optimistic || (s_.fill == Fill::Queue && !in_front)) fill = traded;
            }
        }
        if (hidden && trade_price == live.price && s_.fill == Fill::Optimistic) fill = traded;

        // An order arriving on the other side at our price or better would have hit us instead of resting.
        const bool adds = c.kind == Change::Kind::Add || c.kind == Change::Kind::Replace;
        if (!hidden && adds && c.side == opposite(side)) {
            const std::int64_t price = c.kind == Change::Kind::Add ? c.price : c.new_price;
            const std::uint32_t shares = c.kind == Change::Kind::Add ? c.shares : c.new_shares;
            if (worse(price) || (price == live.price && s_.fill != Fill::Pessimistic)) fill = shares;
        }
        if (fill > 0) trade(now, side, live, std::min(fill, live.shares));
    }

    void trade(std::uint64_t now, Side side, Live& live, std::int64_t shares) {
        const int sign = side == Side::Buy ? 1 : -1;
        const double price = static_cast<double>(live.price) / 1e4, mid = static_cast<double>(bid_ + ask_) / 2e4;
        const auto n = static_cast<double>(shares);
        live.shares -= shares;
        position_ += sign * shares;
        cash_ += n * (s_.rebate - sign * price);
        result_.rebates += n * s_.rebate;
        result_.edge += n * sign * (mid - price);
        result_.max_abs_position = std::max(result_.max_abs_position, std::abs(position_));
        result_.trades.push_back({now, sign, live.price, shares, mid});
        refill_ = true;
    }

    Settings s_;
    Strategy strategy_;
    std::deque<Pending> pending_;
    Quotes wanted_;
    std::array<Live, 2> live_{};
    std::int64_t position_ = 0, bid_ = 0, ask_ = 0;
    double cash_ = 0;
    bool refill_ = false, closed_ = false;
    std::uint64_t next_mark_;
    Result result_;
};

// Run several makers over one symbol's messages in a single pass. They do not see each other. `before(time, locate, book)` and
// `after(time, change, trade_price, traded, hidden)` let the viewer watch the same pass.
template <class Before, class After, class... Makers>
void replay_with(std::span<const std::byte> messages, Before&& before, After&& after, Makers&... groups) {
    Session session;
    Book<> book;
    std::vector<std::uint64_t> joined;  // by pool slot: message number at which the order joined its queue
    std::uint64_t sequence = 0;
    const auto each = [&](auto&& f) { (std::ranges::for_each(groups, f), ...); };

    static_cast<void>(itch::parse_frames(messages, [&]<class M>(const M& m) {
        session(m);
        const std::uint16_t loc = m.locate();
        if (loc == 0) return;
        ++sequence;
        before(m.timestamp(), loc, std::as_const(book));
        each([&](auto& maker) { maker.before(m.timestamp(), loc, book, sequence); });

        Slot slot = kNone;
        if constexpr (requires { m.old_ref(); }) slot = book.slot_of(m.old_ref());
        else if constexpr (requires { m.ref(); }) slot = book.slot_of(m.ref());
        const std::uint64_t order_sequence = slot != kNone && slot < joined.size() ? joined[slot] : 0;
        const Change c = apply(book, m);

        std::int64_t trade_price = 0;
        std::uint32_t traded = 0;
        constexpr bool hidden = std::same_as<M, itch::Trade>;
        if constexpr (hidden) trade_price = m.price(), traded = m.shares();
        if constexpr (std::same_as<M, itch::OrderExecuted>) trade_price = c.price, traded = c.shares;
        if constexpr (std::same_as<M, itch::OrderExecutedPrice>)
            if (m.printable() == 'Y') trade_price = m.price(), traded = c.shares;

        if (c.kind == Change::Kind::Add || c.kind == Change::Kind::Replace) {
            Slot fresh = kNone;
            if constexpr (requires { m.new_ref(); }) fresh = book.slot_of(m.new_ref());
            else if constexpr (requires { m.side(); }) fresh = book.slot_of(m.ref());
            if (fresh >= joined.size()) joined.resize(fresh + 1);
            joined[fresh] = sequence;
        }
        const std::int64_t bid = book.best_price(loc, Side::Buy), ask = book.best_price(loc, Side::Sell);
        const bool open = session.continuous(loc) && bid != 0 && ask != 0 && bid < ask;
        after(m.timestamp(), c, trade_price, traded, hidden);
        each([&](auto& maker) { maker.after(m.timestamp(), c, order_sequence, trade_price, traded, hidden, bid, ask, open); });
    }));
    each([](auto& maker) { maker.close(); });
}

template <class... Makers>
void replay(std::span<const std::byte> messages, Makers&... groups) {
    replay_with(messages, [](auto&&...) {}, [](auto&&...) {}, groups...);
}

}  // namespace daybook::backtest
