#pragma once
// Writes ITCH frames field by field, in the order the specification lists them. Used by tests and the synthetic feed.
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace daybook {

class Encoder {
public:
    // Start a frame. The length prefix is filled in by end().
    Encoder& begin(char type, std::uint16_t locate, std::uint64_t timestamp, std::uint16_t tracking = 0) {
        start_ = out.size();
        num<std::uint16_t>(0).chr(type).num(locate).num(tracking);
        for (int shift = 40; shift >= 0; shift -= 8) out.push_back(static_cast<std::byte>((timestamp >> shift) & 0xFF));
        return *this;
    }
    template <std::unsigned_integral T>
    Encoder& num(T v) {
        for (std::size_t i = sizeof(T); i-- > 0;) out.push_back(static_cast<std::byte>((std::uint64_t{v} >> (8 * i)) & 0xFF));
        return *this;
    }
    Encoder& chr(char c) {
        out.push_back(static_cast<std::byte>(c));
        return *this;
    }
    Encoder& text(std::string_view s, std::size_t width) {
        for (std::size_t i = 0; i < width; ++i) chr(i < s.size() ? s[i] : ' ');
        return *this;
    }
    void end() {
        const std::size_t len = out.size() - start_ - 2;
        out[start_] = static_cast<std::byte>(len >> 8);
        out[start_ + 1] = static_cast<std::byte>(len & 0xFF);
    }

    std::vector<std::byte> out;

private:
    std::size_t start_ = 0;
};

}  // namespace daybook
