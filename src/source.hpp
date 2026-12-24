#pragma once
// Read an ITCH file, gzipped or not, as a stream. Memory use is one fixed buffer however large the file is.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "itch.hpp"

namespace daybook {

class ByteSource {
public:
    explicit ByteSource(const std::string& path);  // throws std::runtime_error if it cannot be opened
    ~ByteSource();
    ByteSource(const ByteSource&) = delete;
    ByteSource& operator=(const ByteSource&) = delete;

    // Fill as much of `out` as possible. Returns the number of bytes written; 0 means the end.
    // Throws std::runtime_error on corrupt gzip data.
    std::size_t read(std::span<std::byte> out);

    // True once the input ended in the middle of a gzip stream, as a partly downloaded file does.
    [[nodiscard]] bool truncated() const { return truncated_; }

private:
    struct Inflater;
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> file_;
    std::unique_ptr<Inflater> inflater_;  // null for a plain file
    std::vector<std::byte> in_;
    bool truncated_ = false;
};

struct StreamResult {
    std::uint64_t bytes = 0;
    std::uint64_t messages = 0;
    std::uint64_t unknown = 0;
    std::uint64_t bad_length = 0;
    bool end_of_session = false;
    bool truncated = false;  // gzip stream or last message incomplete
};

// Feed every message in the file to `handler`. `keep_going()` is asked between buffers, so callers can stop early.
template <class H, class KeepGoing>
StreamResult stream_messages(ByteSource& src, H&& handler, KeepGoing&& keep_going) {
    // Larger than the largest possible frame (2 + 65535), so a full buffer always holds at least one.
    std::vector<std::byte> buf(std::size_t{1} << 20);
    StreamResult total;
    std::size_t held = 0;
    while (keep_going()) {
        const std::size_t got = src.read(std::span(buf).subspan(held));
        if (got == 0) break;
        held += got;
        total.bytes += got;
        const itch::FrameResult r = itch::parse_frames(std::span<const std::byte>(buf.data(), held), handler);
        total.messages += r.messages;
        total.unknown += r.unknown;
        total.bad_length += r.bad_length;
        held -= r.consumed;
        std::memmove(buf.data(), buf.data() + r.consumed, held);
        if (r.end_of_session) {
            total.end_of_session = true;
            return total;
        }
    }
    total.truncated = src.truncated() || (held != 0 && keep_going());
    return total;
}

template <class H>
StreamResult stream_messages(ByteSource& src, H&& handler) {
    return stream_messages(src, handler, [] { return true; });
}

}  // namespace daybook
