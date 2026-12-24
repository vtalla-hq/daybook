// backtest DIR OUT.csv EQUITY.csv FROM_MIN TO_MIN THREADS SYMBOL...
// Two strategies x three fill models x four latencies on each symbol. Parameters come from 09:45-10:00 of the same symbol.
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "backtest.hpp"
#include "calibrate.hpp"
#include "jumps.hpp"
#include "source.hpp"

using namespace daybook;
using namespace daybook::backtest;

namespace {

constexpr std::array<std::uint64_t, 4> kLatencies = {10'000, 100'000, 1'000'000, 10'000'000};
constexpr std::array<const char*, 3> kFills = {"optimistic", "queue", "pessimistic"};

std::string run_symbol(const std::string& dir, const std::string& symbol, std::uint64_t from, std::uint64_t to, std::string& equity) {
    std::vector<std::byte> data(std::filesystem::file_size(dir + "/" + symbol + ".itch"));
    ByteSource src(dir + "/" + symbol + ".itch");
    if (src.read(data) != data.size()) throw std::runtime_error("short read");
    const auto q = jumps::quotes(data);
    const Calibration cal = calibrate(data, q);
    if (cal.spread == 0 || cal.variance == 0 || cal.distance == 0) return "";

    std::vector<Maker<Join>> join;
    std::vector<Maker<AvellanedaStoikov>> as;
    Settings s;
    s.from = from;
    s.to = to;
    s.rebate = cal.rebate();
    // gamma makes a full position shift the quotes by one average spread; k is one over the usual distance of a trade from the mid.
    const double tau = 60, lots = static_cast<double>(s.max_position) / static_cast<double>(s.size);
    const double gamma = cal.spread / (cal.variance * tau * lots), k = 1 / cal.distance;
    for (std::size_t f = 0; f < kFills.size(); ++f)
        for (const std::uint64_t latency : kLatencies) {
            s.fill = static_cast<Fill>(f);
            s.latency = latency;
            join.emplace_back(s, Join{});
            as.emplace_back(s, AvellanedaStoikov{.gamma = gamma, .k = k, .tau = tau, .variance = cal.variance, .lot = s.size});
        }
    replay(data, join, as);

    std::string rows;
    char buf[512];
    const auto write = [&](const char* strategy, const auto& makers) {
        std::size_t i = 0;
        for (const char* fill : kFills)
            for (const std::uint64_t latency : kLatencies) {
                const Result& r = makers[i++].result();
                double shares = 0, after = 0, measured = 0;  // price moves in our favour during the second after each fill
                for (const Trade& t : r.trades) {
                    shares += static_cast<double>(t.shares);
                    if (const jumps::Quote* x = jumps::quote_at(q, t.time + kSecond)) {
                        after += t.side * static_cast<double>(t.shares) * (static_cast<double>(x->mid2()) / 2e4 - t.mid);
                        measured += static_cast<double>(t.shares);
                    }
                }
                std::snprintf(buf, sizeof buf, "%s,%s,%s,%" PRIu64 ",%.4f,%zu,%.0f,%.4f,%.4f,%.4f,%.4f,%.4f,%.0f,%lld,%" PRIu64 ",%" PRIu64 ",%.3f,%.4f,%.4f\n",
                              symbol.c_str(), strategy, fill, latency / 1000, s.rebate, r.trades.size(), shares, r.final, r.edge,
                              r.rebates, r.closing_cost, after, measured, static_cast<long long>(r.max_abs_position), r.messages_sent,
                              r.rejected, cal.spread, cal.variance, gamma);
                rows += buf;
                for (std::size_t j = 0; j < r.equity.size(); ++j) {
                    std::snprintf(buf, sizeof buf, "%s,%s,%s,%" PRIu64 ",%zu,%.4f\n", symbol.c_str(), strategy, fill, latency / 1000, j, r.equity[j]);
                    equity += buf;
                }
            }
    };
    write("join", join);
    write("avellaneda-stoikov", as);
    return rows;
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc < 8) {
        std::fprintf(stderr, "usage: %s DIR OUT.csv EQUITY.csv FROM_MIN TO_MIN THREADS SYMBOL...\n", argv[0]);
        return 2;
    }
    const std::uint64_t from = std::strtoull(argv[4], nullptr, 10) * kMinute, to = std::strtoull(argv[5], nullptr, 10) * kMinute;
    std::vector<std::string> rows(static_cast<std::size_t>(argc - 7)), equity(rows.size());
    std::atomic<std::size_t> next{0};
    std::exception_ptr failure;
    std::mutex mutex;
    {
        std::vector<std::jthread> pool;
        for (int t = 0; t < std::atoi(argv[6]); ++t)
            pool.emplace_back([&] {
                for (std::size_t i; (i = next++) < rows.size();) try {
                        rows[i] = run_symbol(argv[1], argv[7 + i], from, to, equity[i]);
                    } catch (...) {
                        const std::scoped_lock lock(mutex);
                        failure = std::current_exception();
                    }
            });
    }
    if (failure) std::rethrow_exception(failure);
    const auto save = [](const char* path, const char* head, const std::vector<std::string>& parts) {
        const std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(path, "w"), std::fclose);
        if (!f) throw std::runtime_error(std::string("cannot write ") + path);
        std::fputs(head, f.get());
        for (const std::string& p : parts) std::fputs(p.c_str(), f.get());
    };
    save(argv[2],
         "symbol,strategy,fill,latency_us,rebate,trades,shares,pnl,edge,rebates,closing_cost,after_1s,after_shares,max_position,messages,"
         "rejected,spread_ticks,variance,gamma\n",
         rows);
    save(argv[3], "symbol,strategy,fill,latency_us,mark,equity\n", equity);
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
