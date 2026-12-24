// jumps DIR OUT.csv FROM TO SPREADS WINDOW_MS THREADS SYMBOL...
// For each DIR/SYMBOL.itch, find jumps between FROM and TO (minutes since midnight) and write one row per clock:
//   onset    clock at the first sign of the jump            trigger  clock when the jump became visible in this book
//   placebo  a random quiet moment                          market   clock when SPY's book showed a jump (needs SPY.itch)
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "jumps.hpp"
#include "source.hpp"

using namespace daybook;
using namespace daybook::jumps;

namespace {

std::vector<std::byte> read_all(const std::string& path) {
    std::vector<std::byte> data(std::filesystem::file_size(path));
    ByteSource src(path);
    if (src.read(data) != data.size()) throw std::runtime_error("short read: " + path);
    return data;
}

void row(std::string& out, const std::string& symbol, const char* kind, const Outcome& o, const Jump& j, double spread, std::int64_t move) {
    char buf[256];
    const auto put = [&](double v) {
        std::snprintf(buf, sizeof buf, ",%.10g", v);
        out += buf;
    };
    std::snprintf(buf, sizeof buf, "%s,%s,%" PRIu64 ",%d,%" PRIu64, symbol.c_str(), kind, o.clock.time, o.clock.dir, j.trigger - j.onset);
    out += buf;
    put(static_cast<double>(std::abs(j.at_mid2 - j.from_mid2)) / 2e4);
    put(spread / 1e4);
    put(static_cast<double>(move) / 1e4);
    put(o.half_spread);
    put(o.mid);
    for (const double v : o.value) put(v);
    put(o.exposed);
    put(o.early_shares);
    put(o.early_notional);
    for (const auto* a : {&o.shares, &o.notional, &o.executed, &o.cancelled})
        for (const double v : *a) put(v);
    out += '\n';
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc < 9) {
        std::fprintf(stderr, "usage: %s DIR OUT.csv FROM_MIN TO_MIN SPREADS WINDOW_MS THREADS SYMBOL...\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    Params p;
    p.from = std::strtoull(argv[3], nullptr, 10) * kMinute;
    p.to = std::strtoull(argv[4], nullptr, 10) * kMinute;
    p.spreads = std::strtod(argv[5], nullptr);
    p.window = static_cast<std::uint64_t>(std::strtod(argv[6], nullptr) * static_cast<double>(kMilli));
    const int threads = std::atoi(argv[7]);

    const auto detect = [&](std::span<const Quote> q, double& spread, std::int64_t& move) {
        const auto s = mean_spread(q, p.calibrate_from, p.calibrate_to);
        if (!s) return std::vector<Jump>{};
        spread = *s;
        move = threshold(*s, p);
        return find_jumps(q, move, p);
    };
    std::vector<Jump> market;
    if (std::filesystem::exists(dir + "/SPY.itch")) {
        double spread = 0;
        std::int64_t move = 0;
        market = detect(quotes(read_all(dir + "/SPY.itch")), spread, move);
        std::fprintf(stderr, "SPY: %zu jumps\n", market.size());
    }

    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> csv(std::fopen(argv[2], "w"), std::fclose);
    if (!csv) throw std::runtime_error("cannot write the CSV");
    std::string head = "symbol,kind,clock,dir,onset_to_trigger,jump,spread,threshold,half_spread,mid,v100ms,v1s,v10s,exposed,early_sh,early_no";
    for (const char* name : {"sh", "no", "ex", "ca"})
        for (int k = 0; k < 17; ++k) head += "," + std::string(name) + std::to_string(k);
    std::fprintf(csv.get(), "%s\n", head.c_str());

    std::vector<std::string> rows(static_cast<std::size_t>(argc - 8));
    std::atomic<std::size_t> next{0};
    std::exception_ptr failure;
    std::mutex mutex;
    const auto work = [&] {
        for (std::size_t i; (i = next++) < rows.size();) try {
                const std::string symbol = argv[8 + i];
                const std::vector<std::byte> data = read_all(dir + "/" + symbol + ".itch");
                const std::vector<Quote> q = quotes(data);
                double spread = 0;
                std::int64_t move = 0;
                const std::vector<Jump> found = detect(q, spread, move);
                std::vector<Clock> onset, trigger, spy;
                for (std::size_t j = 0; j < found.size(); ++j) {
                    onset.push_back({found[j].onset, found[j].dir, j});
                    trigger.push_back({found[j].trigger, found[j].dir, j});
                }
                for (std::size_t j = 0; j < market.size(); ++j) spy.push_back({market[j].trigger, market[j].dir, j});
                const std::vector<Clock> quiet = placebo(onset, found, p, std::hash<std::string>{}(symbol));
                const auto emit = [&](const char* kind, std::span<const Clock> clocks, std::span<const Jump> of) {
                    for (const Outcome& o : measure(data, q, clocks, p)) row(rows[i], symbol, kind, o, of[o.clock.jump], spread, move);
                };
                emit("onset", onset, found);
                emit("trigger", trigger, found);
                emit("placebo", quiet, found);
                if (symbol != "SPY") emit("market", spy, market);
            } catch (...) {
                const std::scoped_lock lock(mutex);
                failure = std::current_exception();
            }
    };
    {
        std::vector<std::jthread> pool;
        for (int t = 0; t < threads; ++t) pool.emplace_back(work);
    }
    if (failure) std::rethrow_exception(failure);
    for (const std::string& r : rows) std::fputs(r.c_str(), csv.get());
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
