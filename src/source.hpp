#pragma once
// Read an ITCH file, gzipped or not, as a stream. Memory use is one fixed buffer however large the file is.
#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <semaphore>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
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
    // Throws std::runtime_error on corrupt gzip data or a failed read.
    std::size_t read(std::span<std::byte> out);

    // True once the input ended in the middle of a gzip stream, as a partly downloaded file does.
    [[nodiscard]] bool truncated() const { return truncated_; }

private:
    struct Inflater;
    std::size_t inflate(std::span<std::byte> out);
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> file_;
    std::unique_ptr<Inflater> inflater_;  // null for a plain file
    std::vector<std::byte> in_;
    bool truncated_ = false;
};

// Runs a ByteSource on its own thread, so decompression overlaps with parsing. A small ring of blocks bounds memory.
class Prefetcher {
public:
    explicit Prefetcher(ByteSource& src) : src_(src), thread_([this](std::stop_token stop) { run(stop); }) {}
    ~Prefetcher() {
        thread_.request_stop();
        empty_.release();  // wake the thread if it is waiting for a free block
    }
    Prefetcher(const Prefetcher&) = delete;
    Prefetcher& operator=(const Prefetcher&) = delete;

    // Same contract as ByteSource::read, including its exceptions.
    std::size_t read(std::span<std::byte> out) {
        std::size_t done = 0;
        while (done < out.size() && !finished_) {
            if (at_ == 0) full_.acquire();
            const Block& b = blocks_[take_];
            const std::size_t n = std::min(out.size() - done, b.size - at_);
            std::memcpy(out.data() + done, b.data.data() + at_, n);
            done += n;
            at_ += n;
            if (at_ == b.size) {
                at_ = 0;
                if (b.last) {
                    finished_ = true;  // the thread writes nothing after its last block
                    if (error_) std::rethrow_exception(error_);
                } else {
                    take_ = (take_ + 1) % kBlocks;
                    empty_.release();
                }
            }
        }
        return done;
    }

private:
    static constexpr std::size_t kBlocks = 8, kBlockSize = std::size_t{1} << 20;
    struct Block {
        std::vector<std::byte> data = std::vector<std::byte>(kBlockSize);
        std::size_t size = 0;
        bool last = false;
    };
    void run(const std::stop_token& stop) {
        for (std::size_t i = 0;; i = (i + 1) % kBlocks) {
            empty_.acquire();
            if (stop.stop_requested()) return;
            Block& b = blocks_[i];
            b.size = 0;
            try {
                b.size = src_.read(b.data);
            } catch (...) {
                error_ = std::current_exception();
            }
            b.last = b.size == 0;
            full_.release();
            if (b.last) return;
        }
    }

    ByteSource& src_;
    std::array<Block, kBlocks> blocks_;
    std::counting_semaphore<kBlocks + 1> empty_{kBlocks}, full_{0};
    std::size_t take_ = 0, at_ = 0;
    bool finished_ = false;
    std::exception_ptr error_;
    std::jthread thread_;  // last, so everything it uses outlives it
};

struct StreamResult {
    std::uint64_t bytes = 0;
    std::uint64_t messages = 0;
    std::uint64_t unknown = 0;
    std::uint64_t bad_length = 0;
    bool end_of_session = false;
    bool truncated = false;  // gzip stream or last message incomplete
    bool complete = false;   // saw the feed's own end-of-messages event, so nothing is missing at the end
};

// A partly downloaded file gives a wrong book without any other sign, so the tools stop here instead of printing a result.
inline void require_whole_day(const StreamResult& r) {
    if (r.truncated || !r.complete) throw std::runtime_error("the file stops before the end of the day: it is cut short");
}

// Feed every message in the file to `handler`. `keep_going()` is asked between buffers, so callers can stop early.
template <class H, class KeepGoing>
StreamResult stream_messages(ByteSource& source, H&& handler, KeepGoing&& keep_going) {
    Prefetcher src(source);
    // Larger than the largest possible frame (2 + 65535), so a full buffer always holds at least one.
    std::vector<std::byte> buf(std::size_t{1} << 20);
    StreamResult total;
    std::size_t held = 0;
    while (keep_going()) {
        const std::size_t got = src.read(std::span(buf).subspan(held));
        if (got == 0) break;
        held += got;
        total.bytes += got;
        const itch::FrameResult r = itch::parse_frames(std::span<const std::byte>(buf.data(), held), [&]<class M>(const M& m) {
            if constexpr (std::same_as<M, itch::SystemEvent>) total.complete |= m.event() == 'C';
            handler(m);
        });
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
    total.truncated = source.truncated() || (held != 0 && keep_going());
    return total;
}

template <class H>
StreamResult stream_messages(ByteSource& src, H&& handler) {
    return stream_messages(src, handler, [] { return true; });
}

}  // namespace daybook
