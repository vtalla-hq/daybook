#pragma once
// Strategy settings for one symbol, measured from 09:45 to 10:00 only, before any simulated trading starts.
#include <cmath>
#include <cstdint>
#include <span>

#include "backtest.hpp"
#include "jumps.hpp"

namespace daybook::backtest {

struct Calibration {
    double spread = 0;    // average, ticks
    double variance = 0;  // of one-second mid changes, ticks^2
    double distance = 0;  // average distance of executions from the mid, ticks
    bool nasdaq_listed = false;

    // Nasdaq's base rebate for adding displayed shares is lower for stocks listed on Nasdaq itself.
    [[nodiscard]] double rebate() const { return nasdaq_listed ? 0.0013 : 0.0018; }
};

inline Calibration calibrate(std::span<const std::byte> data, std::span<const jumps::Quote> q) {
    const std::uint64_t from = clock_time(9, 45), to = clock_time(10, 0);
    Calibration c;
    c.spread = jumps::mean_spread(q, from, to).value_or(0) / kTick;
    double last = 0;
    int n = 0;
    for (std::uint64_t t = from; t <= to; t += kSecond) {
        const jumps::Quote* x = jumps::quote_at(q, t);
        if (x == nullptr) continue;
        const double mid = static_cast<double>(x->mid2()) / 2 / kTick;
        if (last != 0) c.variance += (mid - last) * (mid - last), ++n;
        last = mid;
    }
    if (n > 0) c.variance /= n;
    double shares = 0;
    Book<> book;
    static_cast<void>(itch::parse_frames(data, [&]<class M>(const M& m) {
        if constexpr (std::same_as<M, itch::StockDirectory>)
            c.nasdaq_listed = m.market_category() == 'Q' || m.market_category() == 'G' || m.market_category() == 'S';
        if (m.timestamp() >= to) return;
        const Change change = apply(book, m);
        if (change.kind != Change::Kind::Execute || m.timestamp() < from) return;
        const jumps::Quote* x = jumps::quote_at(q, m.timestamp() - 1);
        if (x == nullptr) return;
        c.distance += std::abs(static_cast<double>(change.price) - static_cast<double>(x->mid2()) / 2) / kTick * change.shares;
        shares += change.shares;
    }));
    if (shares > 0) c.distance /= shares;
    return c;
}

}  // namespace daybook::backtest
