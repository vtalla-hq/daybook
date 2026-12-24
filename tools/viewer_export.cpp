// viewer_export FILE START_SECONDS LENGTH_SECONDS > replay.json
// Derives the small file behind the web viewer: every 100 ms, the eight best price levels a side, the trades since the last
// frame, and what a simulated Avellaneda-Stoikov maker was quoting. Meant for synthetic feeds only (see README, Data).
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>

#include "backtest.hpp"
#include "source.hpp"

using namespace daybook;
using namespace daybook::backtest;

int main(int argc, char** argv) try {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s FILE START_SECONDS LENGTH_SECONDS\n", argv[0]);
        return 2;
    }
    std::vector<std::byte> data(std::filesystem::file_size(argv[1]));
    ByteSource src(argv[1]);
    if (src.read(data) != data.size()) throw std::runtime_error("short read");
    const std::uint64_t start = std::strtoull(argv[2], nullptr, 10) * kSecond, end = start + std::strtoull(argv[3], nullptr, 10) * kSecond;

    Settings s;
    s.latency = 1'000'000;
    s.from = start - 60 * kSecond;
    s.to = end;
    std::vector<Maker<AvellanedaStoikov>> maker;
    maker.emplace_back(s, AvellanedaStoikov{.gamma = 0.02, .k = 0.6, .variance = 0.3});

    constexpr std::uint64_t kStep = 100'000'000;
    std::uint64_t next = start;
    std::string trades;
    std::size_t fills = 0;
    bool first = true;
    std::printf("{\"synthetic\":true,\"start\":%" PRIu64 ",\"step_ms\":100,\"tick\":0.01,\"frames\":[", start / kSecond);
    const auto frame = [&](std::uint16_t loc, const Book<>& book) {
        std::printf("%s\n{", first ? "" : ",");
        if (first) fills = maker[0].result().trades.size();  // the minute before the window only warms the strategy up
        first = false;
        for (const Side side : {Side::Buy, Side::Sell}) {
            std::printf("\"%s\":[", side == Side::Buy ? "b" : "a");
            int n = 0;
            book.levels(loc, side).for_each([&](const Level& l) {
                std::printf("%s[%u,%" PRIu64 "]", n ? "," : "", to_price(side, l.key) / 100, l.shares);
                return ++n < 8;
            });
            std::printf("],");
        }
        const auto [bid, ask] = maker[0].live_prices();
        const Result& r = maker[0].result();
        std::printf("\"q\":[%lld,%lld],\"p\":%lld,\"e\":%.2f,\"t\":[%s],\"f\":[", static_cast<long long>(bid / 100),
                    static_cast<long long>(ask / 100), static_cast<long long>(maker[0].position()), maker[0].equity(), trades.c_str());
        for (bool comma = false; fills < r.trades.size(); ++fills, comma = true) {
            const Trade& t = r.trades[fills];
            std::printf("%s[%d,%lld,%lld]", comma ? "," : "", t.side, static_cast<long long>(t.price / 100), static_cast<long long>(t.shares));
        }
        std::printf("]}");
        trades.clear();
    };
    replay_with(
        data,
        [&](std::uint64_t now, std::uint16_t loc, const Book<>& book) {
            for (; next <= now && next < end; next += kStep) frame(loc, book);
        },
        [&](std::uint64_t now, const Change& c, std::int64_t price, std::uint32_t shares, bool hidden) {
            if (now < start || now >= end || price == 0 || hidden) return;
            trades += (trades.empty() ? "[" : ",[") + std::to_string(c.side == Side::Buy ? -1 : 1) + "," + std::to_string(price / 100) + "," +
                      std::to_string(shares) + "]";
        },
        maker);
    std::printf("\n]}\n");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
