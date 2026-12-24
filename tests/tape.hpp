#pragma once
#include "book.hpp"
#include "encode.hpp"
#include "session.hpp"

namespace daybook {

// Builds a one-symbol feed: locate 1, opened at 09:30 by a cross of the given type (0 for none), tick $0.01 = 100 units.
struct Tape {
    Encoder e;
    Ref next = 1;
    Price last = 500'000;
    static constexpr std::uint16_t kLoc = 1;
    explicit Tape(char cross_type = 'O') {
        e.begin('R', kLoc, 1).text("T", 8).chr('Q').chr('N').num(100u).chr('N').chr('C').text("Z", 2).chr('P').chr('N');
        e.chr('N').chr('1').chr('N').num(0u).chr('N').end();
        e.begin('H', kLoc, 2).text("T", 8).chr('T').chr(' ').text("", 4).end();
        e.begin('S', 0, clock_time(9, 30)).chr('Q').end();
        if (cross_type != 0) cross(clock_time(9, 30), cross_type);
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
    void exec_at(std::uint64_t t, Ref r, std::uint32_t shares, Price price, char printable = 'Y') {
        e.begin('C', kLoc, t).num(r).num(shares).num(std::uint64_t{1}).chr(printable).num(price).end();
    }
    void hidden(std::uint64_t t, std::uint32_t shares, Price price) {
        e.begin('P', kLoc, t).num(std::uint64_t{0}).chr('B').num(shares).text("T", 8).num(price).num(std::uint64_t{1}).end();
    }
    void cancel(std::uint64_t t, Ref r, std::uint32_t shares) { e.begin('X', kLoc, t).num(r).num(shares).end(); }
    void state(std::uint64_t t, char s) { e.begin('H', kLoc, t).text("T", 8).chr(s).chr(' ').text("", 4).end(); }
    void cross(std::uint64_t t, char type) {
        e.begin('Q', kLoc, t).num(std::uint64_t{0}).text("T", 8).num(0u).num(std::uint64_t{1}).chr(type).end();
    }
    void event(std::uint64_t t, char code) { e.begin('S', 0, t).chr(code).end(); }
    void del(std::uint64_t t, Ref r) { e.begin('D', kLoc, t).num(r).end(); }
};

}  // namespace daybook
