// full_day FILE REPS: time and memory for a whole day, end to end, with each book design.
//
// bench.cpp measures the first minutes of trading precisely; this checks that its ranking holds over the whole day, when the
// book is larger. Decompression runs on its own thread, so the time is roughly that of the slower of the two.
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <memory>
#include <vector>

#include "book.hpp"
#include "source.hpp"

using namespace daybook;

namespace {

struct Result {
    std::vector<double> seconds;
    std::uint64_t messages = 0;
    std::size_t index_bytes = 0;
};

template <class Index, class Levels>
void run(const char* path, Result& out) {
    const auto book = std::make_unique<Book<Index, Levels>>();
    ByteSource src(path);
    const auto begin = std::chrono::steady_clock::now();
    const StreamResult r = stream_messages(src, [&](const auto& m) { static_cast<void>(apply(*book, m)); });
    out.seconds.push_back(std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
    require_whole_day(r);
    if (book->errors().total() != 0) throw std::runtime_error("book errors");
    out.messages = r.messages;
    out.index_bytes = book->ref_index().bytes();
}

struct Design {
    const char* name;
    void (*run)(const char*, Result&);
};
constexpr Design kDesigns[] = {
    {"paged array + sorted array", run<PagedIndex<10>, VecLevels>},
    {"paged array (64 slots) + sorted array", run<PagedIndex<6>, VecLevels>},
    {"flat hash + sorted array", run<FlatIndex, VecLevels>},
};

}  // namespace

int main(int argc, char** argv) try {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s FILE REPS\n", argv[0]);
        return 2;
    }
    {  // read the file once, so that the first design does not pay for the disk
        const std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(argv[1], "rb"), std::fclose);
        std::vector<char> buf(std::size_t{1} << 22);
        while (f && std::fread(buf.data(), 1, buf.size(), f.get()) == buf.size()) {}
    }
    Result results[std::size(kDesigns)];
    for (int i = 0; i < std::atoi(argv[2]); ++i)
        for (std::size_t d = 0; d < std::size(kDesigns); ++d) {
            // Alternate the order, so no design always runs first.
            const std::size_t k = i % 2 == 0 ? d : std::size(kDesigns) - 1 - d;
            kDesigns[k].run(argv[1], results[k]);
            std::fprintf(stderr, "%s: %.1f s\n", kDesigns[k].name, results[k].seconds.back());
        }
    std::printf("[\n");
    for (std::size_t d = 0; d < std::size(kDesigns); ++d) {
        const Result& r = results[d];
        std::printf("  {\"name\": \"%s\", \"messages\": %" PRIu64 ", \"index_bytes\": %zu, \"seconds\": [", kDesigns[d].name, r.messages, r.index_bytes);
        for (std::size_t i = 0; i < r.seconds.size(); ++i) std::printf("%s%.1f", i ? ", " : "", r.seconds[i]);
        std::printf("]}%s\n", d + 1 < std::size(kDesigns) ? "," : "");
    }
    std::printf("]\n");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
