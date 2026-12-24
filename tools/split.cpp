// split FILE OUTDIR SYMBOL...: copy each symbol's messages, plus the market-wide ones, to OUTDIR/SYMBOL.itch.
// Research replays these small files many times. They hold Nasdaq data: keep them out of git.
#include <algorithm>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "source.hpp"

using namespace daybook;

int main(int argc, char** argv) try {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s FILE OUTDIR SYMBOL...\n", argv[0]);
        return 2;
    }
    struct Out {
        std::string symbol;
        std::unique_ptr<std::FILE, int (*)(std::FILE*)> file;
        bool found = false;
    };
    std::vector<Out> outs;
    for (int i = 3; i < argc; ++i) {
        outs.push_back({argv[i], {std::fopen((std::string(argv[2]) + "/" + argv[i] + ".itch").c_str(), "wb"), std::fclose}});
        if (!outs.back().file) throw std::runtime_error(std::string("cannot write a file for ") + argv[i]);
        std::setvbuf(outs.back().file.get(), nullptr, _IOFBF, std::size_t{1} << 18);
    }
    std::vector<Out*> by_locate(65536, nullptr);
    ByteSource src(argv[1]);
    const StreamResult r = stream_messages(src, [&]<class M>(const M& m) {
        if constexpr (std::same_as<M, itch::StockDirectory>) {
            for (Out& o : outs)
                if (o.symbol == m.stock()) {
                    by_locate[m.locate()] = &o;
                    o.found = true;
                }
        }
        // The two length bytes sit just before the message in the stream buffer.
        const auto write = [&](Out& o) {
            if (std::fwrite(m.p - 2, 1, M::kSize + 2, o.file.get()) != M::kSize + 2) throw std::runtime_error("write failed");
        };
        if (m.locate() == 0)
            std::ranges::for_each(outs, write);
        else if (Out* o = by_locate[m.locate()])
            write(*o);
    });
    int missing = 0;
    for (const Out& o : outs)
        if (!o.found) {
            std::fprintf(stderr, "not in the directory: %s\n", o.symbol.c_str());
            ++missing;
        }
    std::printf("%llu messages read%s\n", static_cast<unsigned long long>(r.messages), r.truncated ? " (file is truncated)" : "");
    return missing == 0 ? 0 : 1;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
