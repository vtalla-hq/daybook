#pragma once
// Which symbol is which, and when each one is in continuous trading.
#include <cstdint>
#include <string>
#include <vector>

#include "itch.hpp"

namespace daybook {

inline constexpr std::uint64_t kSecond = 1'000'000'000;
inline constexpr std::uint64_t kMinute = 60 * kSecond;
[[nodiscard]] constexpr std::uint64_t clock_time(std::uint64_t h, std::uint64_t m, std::uint64_t s = 0) {
    return ((h * 60 + m) * 60 + s) * kSecond;
}

struct SymbolInfo {
    std::string name;
    char classification = ' ';  // 'C' is common stock
    char etp = ' ';
    char authenticity = ' ';  // 'P' is a real security, 'T' a test one
    char market = ' ';
    std::uint32_t round_lot = 0;
    char state = 'H';  // 'T' trading; a symbol missing from the opening spin counts as halted (spec 1.2.2)
    bool opened = false;  // the opening cross message has been sent
    bool reopening = false;  // resumed after a halt or pause, but the reopening cross has not printed yet
};

struct Session {
    std::vector<SymbolInfo> symbols = std::vector<SymbolInfo>(65536);
    bool market_hours = false;  // between the feed's own 'Q' (open) and 'M' (close) events, so half days need no special case

    template <class M>
    void operator()(const M& m) {
        if constexpr (std::same_as<M, itch::StockDirectory>) {
            SymbolInfo& s = symbols[m.locate()];
            s.name = m.stock();
            s.classification = m.classification();
            s.etp = m.etp_flag();
            s.authenticity = m.authenticity();
            s.market = m.market_category();
            s.round_lot = m.round_lot();
        } else if constexpr (std::same_as<M, itch::TradingAction>) {
            SymbolInfo& s = symbols[m.locate()];
            if (s.opened && s.state != 'T' && m.state() == 'T') s.reopening = true;
            s.state = m.state();
        } else if constexpr (std::same_as<M, itch::CrossTrade>) {
            SymbolInfo& s = symbols[m.locate()];
            if (m.cross_type() == 'O' || m.cross_type() == 'H') s.opened = true;
            s.reopening = false;
        } else if constexpr (std::same_as<M, itch::SystemEvent>) {
            if (m.event() == 'Q') market_hours = true;
            if (m.event() == 'M') market_hours = false;
        }
    }
    [[nodiscard]] bool continuous(std::uint16_t locate) const {
        const SymbolInfo& s = symbols[locate];
        return market_hours && s.opened && s.state == 'T';
    }
};

}  // namespace daybook
