#include "source.hpp"

#include <zlib-ng.h>

#include <algorithm>
#include <stdexcept>

namespace daybook {

struct ByteSource::Inflater {
    zng_stream z{};
    bool done = false;  // between members, or finished
    Inflater() {
        if (zng_inflateInit2(&z, 15 + 16) != Z_OK) throw std::runtime_error("inflateInit failed");
    }
    ~Inflater() { zng_inflateEnd(&z); }
    Inflater(const Inflater&) = delete;
    Inflater& operator=(const Inflater&) = delete;
};

ByteSource::ByteSource(const std::string& path)
    : file_(path == "-" ? stdin : std::fopen(path.c_str(), "rb"),
            path == "-" ? +[](std::FILE*) { return 0; } : +[](std::FILE* f) { return std::fclose(f); }),
      in_(std::size_t{1} << 18) {
    if (!file_) throw std::runtime_error("cannot open " + path);
    const int a = std::fgetc(file_.get());
    if (a == EOF) return;
    // An ITCH file starts with the length of its first message, 0x000C, so 0x1F can only be gzip.
    std::ungetc(a, file_.get());
    if (a == 0x1F) inflater_ = std::make_unique<Inflater>();
}

ByteSource::~ByteSource() = default;

std::size_t ByteSource::read(std::span<std::byte> out) {
    if (!inflater_) {
        const std::size_t n = std::fread(out.data(), 1, out.size(), file_.get());
        if (std::ferror(file_.get())) throw std::runtime_error("read failed");
        return n;
    }
    std::size_t done = 0;
    while (done < out.size()) {  // zlib counts in 32 bits
        const std::size_t want = std::min(out.size() - done, std::size_t{1} << 30), got = inflate(out.subspan(done, want));
        done += got;
        if (got < want) break;
    }
    return done;
}

std::size_t ByteSource::inflate(std::span<std::byte> out) {
    zng_stream& z = inflater_->z;
    z.next_out = reinterpret_cast<std::uint8_t*>(out.data());
    z.avail_out = static_cast<std::uint32_t>(out.size());
    while (z.avail_out != 0) {
        if (z.avail_in == 0) {
            z.next_in = reinterpret_cast<std::uint8_t*>(in_.data());
            z.avail_in = static_cast<std::uint32_t>(std::fread(in_.data(), 1, in_.size(), file_.get()));
            if (std::ferror(file_.get())) throw std::runtime_error("read failed");
            if (z.avail_in == 0) {
                truncated_ = !inflater_->done;
                break;
            }
        }
        if (inflater_->done) {  // gzip allows several members in a row
            if (zng_inflateReset(&z) != Z_OK) throw std::runtime_error("inflateReset failed");
            inflater_->done = false;
        }
        const int rc = zng_inflate(&z, Z_NO_FLUSH);
        if (rc == Z_STREAM_END) {
            inflater_->done = true;
        } else if (rc != Z_OK) {
            throw std::runtime_error(std::string("corrupt gzip data: ") + (z.msg ? z.msg : "unknown error"));
        }
    }
    return out.size() - z.avail_out;
}

}  // namespace daybook
