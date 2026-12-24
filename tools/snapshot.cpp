// snapshot FILE STEP_SECONDS SYMBOL...: print whole books on a time grid, and a running hash of every change to the best
// bid and ask. scripts/reference.py prints the same lines from an independent implementation; the outputs must be equal.
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "book.hpp"
#include "source.hpp"

using namespace daybook;

namespace {

constexpr std::uint64_t kFnvStart = 0xCBF29CE484222325u;
std::uint64_t fnv(std::uint64_t h, std::uint64_t v) {  // FNV-1a over the 8 bytes of v, low byte first
    for (int i = 0; i < 8; ++i) h = (h ^ ((v >> (8 * i)) & 0xFF)) * 0x100000001B3u;
    return h;
}

struct Tracked {
    std::string symbol;
    std::uint64_t hash = kFnvStart;
    std::uint64_t changes = 0;
    std::uint64_t last[4] = {};
};

struct Snapshots {
    explicit Snapshots(std::uint64_t step_ns) : step(step_ns), next(step_ns) {}
    std::uint64_t step, next;
    std::vector<std::unique_ptr<Tracked>> tracked = std::vector<std::unique_ptr<Tracked>>(65536);
    std::vector<std::string> wanted;
    std::vector<std::uint16_t> locates;
    Book<> book;
    std::vector<Ref> refs;  // by pool slot: the reference number of the order there

    void print(std::uint64_t time) {
        for (const std::uint16_t loc : locates) {
            const Tracked& t = *tracked[loc];
            std::printf("%s %" PRIu64 " bbo %" PRIu64 " %016" PRIx64 "\n", t.symbol.c_str(), time, t.changes, t.hash);
            for (const Side side : {Side::Buy, Side::Sell})
                book.levels(loc, side).for_each([&](const Level& l) {
                    std::uint64_t h = kFnvStart;
                    for (Slot s = l.head; s != kNone; s = book.at(s).next) h = fnv(fnv(h, refs[s]), book.at(s).shares);  // oldest first
                    std::printf("%s %" PRIu64 " %c %u %" PRIu64 " %u %016" PRIx64 "\n", t.symbol.c_str(), time,
                                side == Side::Buy ? 'B' : 'S', to_price(side, l.key), l.shares, l.orders, h);
                    return true;
                });
        }
    }

    template <class M>
    void operator()(const M& m) {
        while (m.timestamp() > next) {
            print(next);
            next += step;
        }
        if constexpr (std::same_as<M, itch::StockDirectory>)
            for (const std::string& w : wanted)
                if (w == m.stock() && !tracked[m.locate()]) {
                    tracked[m.locate()] = std::make_unique<Tracked>(Tracked{w});
                    locates.push_back(m.locate());
                }
        if (!tracked[m.locate()]) return;
        const Change c = apply(book, m);
        if (c.kind == Change::Kind::None) return;
        if (c.kind == Change::Kind::Add || c.kind == Change::Kind::Replace) {
            Ref ref = 0;
            if constexpr (requires { m.new_ref(); }) ref = m.new_ref();
            else if constexpr (requires { m.side(); }) ref = m.ref();
            const Slot slot = book.slot_of(ref);
            if (slot >= refs.size()) refs.resize(slot + 1);
            refs[slot] = ref;
        }
        Tracked& t = *tracked[m.locate()];
        std::uint64_t now[4] = {};
        for (const Side side : {Side::Buy, Side::Sell})
            if (const Level* l = book.best(m.locate(), side)) {
                now[2 * static_cast<int>(side)] = to_price(side, l->key);
                now[2 * static_cast<int>(side) + 1] = l->shares;
            }
        if (!std::equal(now, now + 4, t.last)) {
            ++t.changes;
            t.hash = fnv(t.hash, m.timestamp());
            for (int i = 0; i < 4; ++i) t.hash = fnv(t.hash, t.last[i] = now[i]);
        }
    }
};

}  // namespace

int main(int argc, char** argv) try {
    if (argc < 4 || std::atoi(argv[2]) <= 0) {
        std::fprintf(stderr, "usage: %s FILE STEP_SECONDS SYMBOL...\n", argv[0]);
        return 2;
    }
    const std::uint64_t step = static_cast<std::uint64_t>(std::atoi(argv[2])) * 1'000'000'000;
    Snapshots s(step);
    for (int i = 3; i < argc; ++i) s.wanted.emplace_back(argv[i]);
    ByteSource src(argv[1]);
    const StreamResult r = stream_messages(src, s);
    s.print(s.next);
    require_whole_day(r);
    if (s.locates.size() != s.wanted.size()) throw std::runtime_error("some symbols are not in the directory");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
