// libFuzzer target: any bytes at all must be parsed without reading out of bounds, looping, or tripping UBSan.
#include <cstdint>
#include <cstdlib>
#include <span>

#include "itch.hpp"

namespace {

std::uint64_t sink = 0;

// Touch every accessor of every message, so each field's offset is exercised under AddressSanitizer.
struct Touch {
    template <std::unsigned_integral T>
    void add(T v) { sink += v; }
    void add(char c) { sink += static_cast<unsigned char>(c); }
    void add(std::string_view s) {
        for (const char c : s) sink += static_cast<unsigned char>(c);
    }
    template <class M>
    void operator()(const M& m) {
        add(m.locate());
        add(m.tracking());
        add(m.timestamp());
        if (m.timestamp() >> 48) std::abort();
#define TOUCH(f) \
    if constexpr (requires { m.f(); }) add(m.f());
        TOUCH(event) TOUCH(stock) TOUCH(market_category) TOUCH(financial_status) TOUCH(round_lot) TOUCH(round_lots_only)
        TOUCH(classification) TOUCH(sub_type) TOUCH(authenticity) TOUCH(short_sale_threshold) TOUCH(ipo_flag)
        TOUCH(luld_tier) TOUCH(etp_flag) TOUCH(etp_leverage) TOUCH(inverse) TOUCH(state) TOUCH(reason) TOUCH(action)
        TOUCH(mpid) TOUCH(primary) TOUCH(mode) TOUCH(level1) TOUCH(level2) TOUCH(level3) TOUCH(level) TOUCH(release_time)
        TOUCH(qualifier) TOUCH(price) TOUCH(reference) TOUCH(upper) TOUCH(lower) TOUCH(extension) TOUCH(market) TOUCH(ref)
        TOUCH(side) TOUCH(shares) TOUCH(match) TOUCH(printable) TOUCH(old_ref) TOUCH(new_ref) TOUCH(cross_type)
        TOUCH(paired) TOUCH(imbalance) TOUCH(direction) TOUCH(far_price) TOUCH(near_price) TOUCH(variation)
        TOUCH(interest) TOUCH(eligible) TOUCH(min_price) TOUCH(max_price) TOUCH(near_time) TOUCH(lower_collar)
        TOUCH(upper_collar)
#undef TOUCH
    }
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const auto all = std::as_bytes(std::span(data, size));
    static_cast<void>(daybook::itch::dispatch(all, Touch{}));

    const auto r = daybook::itch::parse_frames(all, Touch{});
    if (r.consumed > size) std::abort();
    // Splitting the input anywhere must not change what is parsed: the same frames, the same total.
    const std::size_t cut = size == 0 ? 0 : data[0] % (size + 1);
    const auto a = daybook::itch::parse_frames(all.first(cut), Touch{});
    if (!a.end_of_session) {
        const auto b = daybook::itch::parse_frames(all.subspan(a.consumed), Touch{});
        if (a.messages + b.messages != r.messages || a.consumed + b.consumed != r.consumed) std::abort();
    }
    return 0;
}
