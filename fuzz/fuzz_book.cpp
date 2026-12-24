// libFuzzer target: whatever the messages say, the book must stay consistent and never touch memory it does not own.
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>

#include "book.hpp"

using namespace daybook;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // Small records instead of real frames, so that random bytes often name an existing order.
    static std::vector<std::byte> msg;
    Book<> book(3);  // locate 3 is out of range on purpose
    std::uint64_t checksum = 0;
    for (std::size_t i = 0; i + 6 <= size; i += 6) {
        constexpr char kTypes[] = {'A', 'F', 'E', 'C', 'X', 'D', 'U', 'A'};
        msg.assign(44, std::byte{0});
        const char type = kTypes[data[i] & 7];
        msg[0] = static_cast<std::byte>(type);
        msg[2] = static_cast<std::byte>(data[i] >> 3 & 3);     // locate 0..3
        msg[18] = static_cast<std::byte>(data[i + 1]);         // (old) reference number 0..255
        if (type == 'A' || type == 'F') {
            msg[19] = static_cast<std::byte>(data[i + 2] & 0x80 ? 'B' : 'S');
            msg[23] = static_cast<std::byte>(data[i + 3]);
            msg[35] = static_cast<std::byte>(data[i + 4]);
        } else if (type == 'U') {
            msg[26] = static_cast<std::byte>(data[i + 2]);
            msg[30] = static_cast<std::byte>(data[i + 3]);
            msg[34] = static_cast<std::byte>(data[i + 4]);
        } else {
            msg[22] = static_cast<std::byte>(data[i + 3]);
        }
        std::size_t len = 0;
        [&]<class... Ms>(itch::TypeList<Ms...>) { ((Ms::kType == type ? void(len = Ms::kSize) : void()), ...); }(itch::AllMessages{});
        if (itch::dispatch(std::span(msg).first(len), [&](const auto& m) { apply(book, m); }) != itch::Status::Ok) std::abort();
    }
    // Walk everything: levels strictly ordered, never empty, totals equal to the queue, links consistent.
    std::size_t orders = 0;
    for (std::uint16_t loc = 0; loc < 3; ++loc)
        for (const Side side : {Side::Buy, Side::Sell}) {
            std::uint64_t last = std::uint64_t{1} << 40;
            book.levels(loc, side).for_each([&](const Level& l) {
                if (l.key >= last || l.orders == 0) std::abort();
                last = l.key;
                std::uint64_t shares = 0;
                std::uint32_t n = 0;
                Slot prev = kNone;
                for (Slot s = l.head; s != kNone; prev = s, s = book.at(s).next) {
                    const Order& o = book.at(s);
                    if (o.shares == 0 || o.prev != prev || to_key(side, o.price) != l.key || o.locate != loc) std::abort();
                    shares += o.shares;
                    ++n;
                }
                if (shares != l.shares || n != l.orders || l.tail != prev) std::abort();
                orders += n;
                return true;
            });
        }
    if (orders != book.live_orders()) std::abort();
    checksum += orders;
    return checksum > size ? 1 : 0;
}
