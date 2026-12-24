// bench FILE MEGABYTES REPS: how fast is each stage, and which book design is fastest on real messages?
//
// The first MEGABYTES of the decompressed feed go into memory. Messages before 09:30 warm each book up, untimed; the rest
// are timed. Stages are measured separately: decompression, parsing alone, then parsing plus each book design. Latency
// is a separate pass in each repetition that reads the CPU's time-stamp counter around every message, so it includes the
// cost of reading it. Its percentiles are over the messages of all repetitions together.
#include <sched.h>
#include <x86intrin.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <string>
#include <vector>

#include "book.hpp"
#include "session.hpp"
#include "source.hpp"
#include "textbook.hpp"

using namespace daybook;
using Clock = std::chrono::steady_clock;

namespace {

double seconds(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }

double median(std::vector<double> v) {
    std::ranges::sort(v);
    return v[v.size() / 2];
}

// Keep the compiler from removing work whose result is unused.
template <class T>
void keep(const T& v) {
    asm volatile("" : : "g"(&v) : "memory");
}

// Exact below 2^12 ticks, then 2^6 steps per power of two (under 1.6% error).
class Histogram {
public:
    void add(std::uint64_t t) { ++count_[t < 4096 ? t : bucket(t)], ++n_, max_ = std::max(max_, t); }
    [[nodiscard]] double quantile(double q) const {
        auto left = static_cast<std::uint64_t>(q * static_cast<double>(n_));
        for (std::size_t i = 0; i < count_.size(); ++i) {
            if (count_[i] > left) return i < 4096 ? static_cast<double>(i) : lower_edge(i);
            left -= count_[i];
        }
        return static_cast<double>(max_);
    }
    [[nodiscard]] std::uint64_t max() const { return max_; }
    [[nodiscard]] std::uint64_t size() const { return n_; }

private:
    static std::size_t bucket(std::uint64_t t) {
        const auto top = static_cast<unsigned>(std::bit_width(t)) - 1;  // >= 12
        return 4096 + (top - 12) * 64 + ((t >> (top - 6)) & 63);
    }
    static double lower_edge(std::size_t i) {
        const std::size_t k = i - 4096;
        return static_cast<double>((64 + k % 64) << (k / 64 + 6));
    }
    std::vector<std::uint64_t> count_ = std::vector<std::uint64_t>(4096 + 52 * 64);
    std::uint64_t n_ = 0, max_ = 0;
};

struct Input {
    std::vector<std::byte> bytes;
    std::size_t warm = 0;  // offset of the first message at or after 09:30
    std::uint64_t timed_messages = 0;
    std::uint64_t last_time = 0;
};

Input load(const std::string& path, std::size_t size) {
    Input in;
    in.bytes.resize(size);
    ByteSource src(path);
    in.bytes.resize(src.read(in.bytes));
    std::size_t at = 0;
    const auto r = itch::parse_frames(in.bytes, [&]<class M>(const M& m) {
        if (m.timestamp() < clock_time(9, 30))
            in.warm = at + M::kSize + 2;
        else
            ++in.timed_messages;
        in.last_time = m.timestamp();
        at += M::kSize + 2;
    });
    in.bytes.resize(r.consumed);
    if (at != r.consumed || in.timed_messages == 0) throw std::runtime_error("not enough data after 09:30");
    return in;
}

struct Result {
    std::string name;
    std::vector<double> mps;  // million messages per second, one per repetition
    std::array<double, 5> ns{};  // p50, p90, p99, p99.9, max
};

template <class B>
double run_book(const Input& in, Histogram* hist) {
    const auto book = std::make_unique<B>();
    const auto handler = [&](const auto& m) { keep(apply(*book, m)); };
    const std::span<const std::byte> all(in.bytes);
    static_cast<void>(itch::parse_frames(all.first(in.warm), handler));
    const auto timed = all.subspan(in.warm);
    if (hist == nullptr) {
        const auto a = Clock::now();
        static_cast<void>(itch::parse_frames(timed, handler));
        const double s = seconds(a, Clock::now());
        if (book->errors().total() != 0) throw std::runtime_error("book errors");
        return static_cast<double>(in.timed_messages) / s / 1e6;
    }
    unsigned aux = 0;
    for (std::size_t at = 0; at < timed.size();) {
        const std::size_t len = itch::load_be<std::uint16_t>(timed.data() + at);
        _mm_lfence();
        const std::uint64_t a = __rdtsc();
        static_cast<void>(itch::dispatch(timed.subspan(at + 2, len), handler));
        const std::uint64_t b = __rdtscp(&aux);
        _mm_lfence();
        hist->add(b - a);
        at += 2 + len;
    }
    return 0;
}

double tsc_per_ns() {
    const auto a = Clock::now();
    const std::uint64_t t = __rdtsc();
    while (seconds(a, Clock::now()) < 0.2) {}
    return static_cast<double>(__rdtsc() - t) / (seconds(a, Clock::now()) * 1e9);
}

std::array<double, 5> summary(const Histogram& h, double per_ns) {
    return {h.quantile(0.5) / per_ns, h.quantile(0.9) / per_ns, h.quantile(0.99) / per_ns, h.quantile(0.999) / per_ns,
            static_cast<double>(h.max()) / per_ns};
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s FILE MEGABYTES REPS\n", argv[0]);
        return 2;
    }
    cpu_set_t cpus;
    CPU_ZERO(&cpus);
    CPU_SET(4, &cpus);
    const bool pinned = sched_setaffinity(0, sizeof cpus, &cpus) == 0;
    const std::size_t size = std::strtoull(argv[2], nullptr, 10) << 20;
    const int reps = std::atoi(argv[3]);

    // Decompression alone, into a buffer that is thrown away. A first pass puts the file in the page cache.
    std::vector<double> inflate;
    {
        std::vector<std::byte> buf(std::size_t{1} << 20);
        for (int i = -1; i < reps; ++i) {
            ByteSource src(argv[1]);
            const auto a = Clock::now();
            std::size_t done = 0;
            while (done < size / 4) {
                const std::size_t n = src.read(buf);
                if (n == 0) throw std::runtime_error("the file is smaller than MEGABYTES / 4");
                done += n;
            }
            if (i >= 0) inflate.push_back(static_cast<double>(done) / seconds(a, Clock::now()) / 1e6);
        }
    }

    const Input in = load(argv[1], size);
    const double per_ns = tsc_per_ns();
    Histogram empty;
    unsigned aux = 0;
    for (int i = 0; i < 1'000'000; ++i) {
        _mm_lfence();
        const std::uint64_t a = __rdtsc();
        const std::uint64_t b = __rdtscp(&aux);
        _mm_lfence();
        empty.add(b - a);
    }

    std::vector<Result> results;
    Result parse{.name = "parse only", .mps = {}, .ns = {}};
    for (int i = 0; i < reps; ++i) {
        std::uint64_t sum = 0;  // read the fields a book would read
        const auto a = Clock::now();
        static_cast<void>(itch::parse_frames(std::span<const std::byte>(in.bytes).subspan(in.warm), [&](const auto& m) {
            sum += m.timestamp() + m.locate();
            if constexpr (requires { m.ref(); }) sum += m.ref();
            if constexpr (requires { m.new_ref(); }) sum += m.old_ref() + m.new_ref();
            if constexpr (requires { m.shares(); }) sum += m.shares();
            if constexpr (requires { m.price(); }) sum += m.price();
        }));
        keep(sum);
        parse.mps.push_back(static_cast<double>(in.timed_messages) / seconds(a, Clock::now()) / 1e6);
    }
    results.push_back(parse);

    struct Design {
        const char* name;
        std::function<double(const Input&, Histogram*)> run;
    };
    const Design designs[] = {
        {"hash map + tree", run_book<Book<StdIndex, MapLevels>>},
        {"hash map + tree, orders linked to levels", run_book<Textbook>},
        {"flat hash + tree", run_book<Book<FlatIndex, MapLevels>>},
        {"flat hash + sorted array", run_book<Book<FlatIndex, VecLevels>>},
        {"paged array + tree", run_book<Book<PagedIndex<>, MapLevels>>},
        {"paged array + sorted array", run_book<Book<PagedIndex<>, VecLevels>>},
        {"paged array (64 slots) + sorted array", run_book<Book<PagedIndex<6>, VecLevels>>},
    };
    std::vector<Result> books;
    std::vector<Histogram> latency(std::size(designs));
    for (const Design& d : designs) books.push_back({.name = d.name, .mps = {}, .ns = {}});
    // Interleave repetitions, so slow drift in the machine hits every design equally.
    for (int i = 0; i < reps; ++i)
        for (std::size_t d = 0; d < books.size(); ++d) {
            books[d].mps.push_back(designs[d].run(in, nullptr));
            designs[d].run(in, &latency[d]);
            std::fprintf(stderr, "%s: %.2f M messages/s\n", designs[d].name, books[d].mps.back());
        }
    for (std::size_t d = 0; d < books.size(); ++d) books[d].ns = summary(latency[d], per_ns);
    results.insert(results.end(), books.begin(), books.end());

    std::printf("{\n  \"compiler\": \"%s\",\n  \"native\": %d,\n  \"pinned\": %d,\n  \"reps\": %d,\n", COMPILER, NATIVE_BUILD, pinned, reps);
    std::printf("  \"timed_messages\": %" PRIu64 ",\n  \"warm_bytes\": %zu,\n  \"timed_bytes\": %zu,\n  \"last_time_ns\": %" PRIu64 ",\n",
                in.timed_messages, in.warm, in.bytes.size() - in.warm, in.last_time);
    std::printf("  \"inflate_mb_per_s\": %.1f,\n  \"tsc_per_ns\": %.4f,\n  \"timer_overhead_ns_p50\": %.1f,\n  \"stages\": [\n",
                median(inflate), per_ns, empty.quantile(0.5) / per_ns);
    for (std::size_t i = 0; i < results.size(); ++i) {
        const Result& r = results[i];
        std::printf("    {\"name\": \"%s\", \"mps\": %.2f, \"mps_min\": %.2f, \"mps_max\": %.2f, \"p50\": %.0f, \"p90\": %.0f, "
                    "\"p99\": %.0f, \"p999\": %.0f, \"max\": %.0f}%s\n",
                    r.name.c_str(), median(r.mps), std::ranges::min(r.mps), std::ranges::max(r.mps), r.ns[0], r.ns[1], r.ns[2],
                    r.ns[3], r.ns[4], i + 1 < results.size() ? "," : "");
    }
    std::printf("  ]\n}\n");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
