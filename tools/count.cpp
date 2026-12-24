// count FILE: how many messages of each type a file holds, and whether any broke the specification.
#include <array>
#include <cstdio>
#include <exception>

#include "source.hpp"

int main(int argc, char** argv) try {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s FILE.gz\n", argv[0]);
        return 2;
    }
    std::array<std::uint64_t, 256> count{};
    std::uint64_t last_time = 0;
    std::uint64_t backwards = 0;
    daybook::ByteSource src(argv[1]);
    const auto r = daybook::stream_messages(src, [&](const auto& m) {
        ++count[static_cast<unsigned char>(m.type())];
        backwards += m.timestamp() < last_time;
        last_time = m.timestamp();
    });
    for (std::size_t c = 0; c < count.size(); ++c)
        if (count[c] != 0) std::printf("%c %llu\n", static_cast<char>(c), static_cast<unsigned long long>(count[c]));
    std::printf("messages %llu\nbytes %llu\nunknown_type %llu\nbad_length %llu\ntime_went_backwards %llu\ntruncated %d\n",
                static_cast<unsigned long long>(r.messages), static_cast<unsigned long long>(r.bytes),
                static_cast<unsigned long long>(r.unknown), static_cast<unsigned long long>(r.bad_length),
                static_cast<unsigned long long>(backwards), r.truncated);
    daybook::require_whole_day(r);
    return r.unknown + r.bad_length + backwards == 0 ? 0 : 1;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
