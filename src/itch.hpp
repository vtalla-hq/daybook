#pragma once
// Zero-copy views over Nasdaq TotalView-ITCH 5.0 messages.
//
// A view is one pointer into the caller's buffer. Every accessor decodes its big-endian field on demand, at the offset
// given in the specification, so nothing is copied. `dispatch` is the only way to make a view, and it checks the length first.
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>

namespace daybook::itch {

using Price = std::uint32_t;  // dollars * 10,000, as on the wire

template <std::unsigned_integral T>
[[nodiscard]] inline T load_be(const std::byte* p) noexcept {
    T v;
    std::memcpy(&v, p, sizeof v);
    if constexpr (std::endian::native == std::endian::big || sizeof(T) == 1) return v;
    if constexpr (sizeof(T) == 2) return __builtin_bswap16(v);
    if constexpr (sizeof(T) == 4) return __builtin_bswap32(v);
    if constexpr (sizeof(T) == 8) return __builtin_bswap64(v);
}

[[nodiscard]] inline std::uint64_t load_be48(const std::byte* p) noexcept {
    return (std::uint64_t{load_be<std::uint16_t>(p)} << 32) | load_be<std::uint32_t>(p + 2);
}

// Every message starts with: type(1) locate(2) tracking(2) timestamp(6).
struct View {
    const std::byte* p;

    [[nodiscard]] char type() const noexcept { return chr(0); }
    [[nodiscard]] std::uint16_t locate() const noexcept { return u16(1); }
    [[nodiscard]] std::uint16_t tracking() const noexcept { return u16(3); }
    [[nodiscard]] std::uint64_t timestamp() const noexcept { return load_be48(p + 5); }  // ns since midnight

protected:
    [[nodiscard]] char chr(std::size_t o) const noexcept { return static_cast<char>(p[o]); }
    [[nodiscard]] std::uint16_t u16(std::size_t o) const noexcept { return load_be<std::uint16_t>(p + o); }
    [[nodiscard]] std::uint32_t u32(std::size_t o) const noexcept { return load_be<std::uint32_t>(p + o); }
    [[nodiscard]] std::uint64_t u64(std::size_t o) const noexcept { return load_be<std::uint64_t>(p + o); }
    // Fixed-width text, right-padded with spaces. The result points into the message.
    [[nodiscard]] std::string_view text(std::size_t o, std::size_t n) const noexcept {
        std::string_view s(reinterpret_cast<const char*>(p + o), n);
        while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
        return s;
    }
};

struct SystemEvent : View {  // 1.1
    static constexpr char kType = 'S';
    static constexpr std::size_t kSize = 12;
    [[nodiscard]] char event() const noexcept { return chr(11); }
};

struct StockDirectory : View {  // 1.2.1
    static constexpr char kType = 'R';
    static constexpr std::size_t kSize = 39;
    [[nodiscard]] std::string_view stock() const noexcept { return text(11, 8); }
    [[nodiscard]] char market_category() const noexcept { return chr(19); }
    [[nodiscard]] char financial_status() const noexcept { return chr(20); }
    [[nodiscard]] std::uint32_t round_lot() const noexcept { return u32(21); }
    [[nodiscard]] char round_lots_only() const noexcept { return chr(25); }
    [[nodiscard]] char classification() const noexcept { return chr(26); }
    [[nodiscard]] std::string_view sub_type() const noexcept { return text(27, 2); }
    [[nodiscard]] char authenticity() const noexcept { return chr(29); }
    [[nodiscard]] char short_sale_threshold() const noexcept { return chr(30); }
    [[nodiscard]] char ipo_flag() const noexcept { return chr(31); }
    [[nodiscard]] char luld_tier() const noexcept { return chr(32); }
    [[nodiscard]] char etp_flag() const noexcept { return chr(33); }
    [[nodiscard]] std::uint32_t etp_leverage() const noexcept { return u32(34); }
    [[nodiscard]] char inverse() const noexcept { return chr(38); }
};

struct TradingAction : View {  // 1.2.2
    static constexpr char kType = 'H';
    static constexpr std::size_t kSize = 25;
    [[nodiscard]] std::string_view stock() const noexcept { return text(11, 8); }
    [[nodiscard]] char state() const noexcept { return chr(19); }
    [[nodiscard]] std::string_view reason() const noexcept { return text(21, 4); }
};

struct RegSho : View {  // 1.2.3
    static constexpr char kType = 'Y';
    static constexpr std::size_t kSize = 20;
    [[nodiscard]] std::string_view stock() const noexcept { return text(11, 8); }
    [[nodiscard]] char action() const noexcept { return chr(19); }
};

struct MarketParticipant : View {  // 1.2.4
    static constexpr char kType = 'L';
    static constexpr std::size_t kSize = 26;
    [[nodiscard]] std::string_view mpid() const noexcept { return text(11, 4); }
    [[nodiscard]] std::string_view stock() const noexcept { return text(15, 8); }
    [[nodiscard]] char primary() const noexcept { return chr(23); }
    [[nodiscard]] char mode() const noexcept { return chr(24); }
    [[nodiscard]] char state() const noexcept { return chr(25); }
};

struct BreakerLevels : View {  // 1.2.5.1, prices with 8 decimals
    static constexpr char kType = 'V';
    static constexpr std::size_t kSize = 35;
    [[nodiscard]] std::uint64_t level1() const noexcept { return u64(11); }
    [[nodiscard]] std::uint64_t level2() const noexcept { return u64(19); }
    [[nodiscard]] std::uint64_t level3() const noexcept { return u64(27); }
};

struct BreakerStatus : View {  // 1.2.5.2
    static constexpr char kType = 'W';
    static constexpr std::size_t kSize = 12;
    [[nodiscard]] char level() const noexcept { return chr(11); }
};

struct IpoQuoting : View {  // 1.2.6
    static constexpr char kType = 'K';
    static constexpr std::size_t kSize = 28;
    [[nodiscard]] std::string_view stock() const noexcept { return text(11, 8); }
    [[nodiscard]] std::uint32_t release_time() const noexcept { return u32(19); }  // seconds since midnight
    [[nodiscard]] char qualifier() const noexcept { return chr(23); }
    [[nodiscard]] Price price() const noexcept { return u32(24); }
};

struct AuctionCollar : View {  // 1.2.7
    static constexpr char kType = 'J';
    static constexpr std::size_t kSize = 35;
    [[nodiscard]] std::string_view stock() const noexcept { return text(11, 8); }
    [[nodiscard]] Price reference() const noexcept { return u32(19); }
    [[nodiscard]] Price upper() const noexcept { return u32(23); }
    [[nodiscard]] Price lower() const noexcept { return u32(27); }
    [[nodiscard]] std::uint32_t extension() const noexcept { return u32(31); }
};

struct OperationalHalt : View {  // 1.2.8
    static constexpr char kType = 'h';
    static constexpr std::size_t kSize = 21;
    [[nodiscard]] std::string_view stock() const noexcept { return text(11, 8); }
    [[nodiscard]] char market() const noexcept { return chr(19); }
    [[nodiscard]] char action() const noexcept { return chr(20); }
};

struct AddOrder : View {  // 1.3.1
    static constexpr char kType = 'A';
    static constexpr std::size_t kSize = 36;
    [[nodiscard]] std::uint64_t ref() const noexcept { return u64(11); }
    [[nodiscard]] char side() const noexcept { return chr(19); }
    [[nodiscard]] std::uint32_t shares() const noexcept { return u32(20); }
    [[nodiscard]] std::string_view stock() const noexcept { return text(24, 8); }
    [[nodiscard]] Price price() const noexcept { return u32(32); }
};

struct AddOrderMpid : View {  // 1.3.2: AddOrder plus attribution
    static constexpr char kType = 'F';
    static constexpr std::size_t kSize = 40;
    [[nodiscard]] std::uint64_t ref() const noexcept { return u64(11); }
    [[nodiscard]] char side() const noexcept { return chr(19); }
    [[nodiscard]] std::uint32_t shares() const noexcept { return u32(20); }
    [[nodiscard]] std::string_view stock() const noexcept { return text(24, 8); }
    [[nodiscard]] Price price() const noexcept { return u32(32); }
    [[nodiscard]] std::string_view mpid() const noexcept { return text(36, 4); }
};

struct OrderExecuted : View {  // 1.4.1
    static constexpr char kType = 'E';
    static constexpr std::size_t kSize = 31;
    [[nodiscard]] std::uint64_t ref() const noexcept { return u64(11); }
    [[nodiscard]] std::uint32_t shares() const noexcept { return u32(19); }
    [[nodiscard]] std::uint64_t match() const noexcept { return u64(23); }
};

struct OrderExecutedPrice : View {  // 1.4.2
    static constexpr char kType = 'C';
    static constexpr std::size_t kSize = 36;
    [[nodiscard]] std::uint64_t ref() const noexcept { return u64(11); }
    [[nodiscard]] std::uint32_t shares() const noexcept { return u32(19); }
    [[nodiscard]] std::uint64_t match() const noexcept { return u64(23); }
    [[nodiscard]] char printable() const noexcept { return chr(31); }
    [[nodiscard]] Price price() const noexcept { return u32(32); }
};

struct OrderCancel : View {  // 1.4.3: partial cancel
    static constexpr char kType = 'X';
    static constexpr std::size_t kSize = 23;
    [[nodiscard]] std::uint64_t ref() const noexcept { return u64(11); }
    [[nodiscard]] std::uint32_t shares() const noexcept { return u32(19); }
};

struct OrderDelete : View {  // 1.4.4
    static constexpr char kType = 'D';
    static constexpr std::size_t kSize = 19;
    [[nodiscard]] std::uint64_t ref() const noexcept { return u64(11); }
};

struct OrderReplace : View {  // 1.4.5
    static constexpr char kType = 'U';
    static constexpr std::size_t kSize = 35;
    [[nodiscard]] std::uint64_t old_ref() const noexcept { return u64(11); }
    [[nodiscard]] std::uint64_t new_ref() const noexcept { return u64(19); }
    [[nodiscard]] std::uint32_t shares() const noexcept { return u32(27); }
    [[nodiscard]] Price price() const noexcept { return u32(31); }
};

struct Trade : View {  // 1.5.1: execution of a non-displayed order. side() is always 'B' since 2014.
    static constexpr char kType = 'P';
    static constexpr std::size_t kSize = 44;
    [[nodiscard]] std::uint64_t ref() const noexcept { return u64(11); }
    [[nodiscard]] char side() const noexcept { return chr(19); }
    [[nodiscard]] std::uint32_t shares() const noexcept { return u32(20); }
    [[nodiscard]] std::string_view stock() const noexcept { return text(24, 8); }
    [[nodiscard]] Price price() const noexcept { return u32(32); }
    [[nodiscard]] std::uint64_t match() const noexcept { return u64(36); }
};

struct CrossTrade : View {  // 1.5.2
    static constexpr char kType = 'Q';
    static constexpr std::size_t kSize = 40;
    [[nodiscard]] std::uint64_t shares() const noexcept { return u64(11); }
    [[nodiscard]] std::string_view stock() const noexcept { return text(19, 8); }
    [[nodiscard]] Price price() const noexcept { return u32(27); }
    [[nodiscard]] std::uint64_t match() const noexcept { return u64(31); }
    [[nodiscard]] char cross_type() const noexcept { return chr(39); }
};

struct BrokenTrade : View {  // 1.5.3
    static constexpr char kType = 'B';
    static constexpr std::size_t kSize = 19;
    [[nodiscard]] std::uint64_t match() const noexcept { return u64(11); }
};

struct Imbalance : View {  // 1.6 (NOII)
    static constexpr char kType = 'I';
    static constexpr std::size_t kSize = 50;
    [[nodiscard]] std::uint64_t paired() const noexcept { return u64(11); }
    [[nodiscard]] std::uint64_t imbalance() const noexcept { return u64(19); }
    [[nodiscard]] char direction() const noexcept { return chr(27); }
    [[nodiscard]] std::string_view stock() const noexcept { return text(28, 8); }
    [[nodiscard]] Price far_price() const noexcept { return u32(36); }
    [[nodiscard]] Price near_price() const noexcept { return u32(40); }
    [[nodiscard]] Price reference() const noexcept { return u32(44); }
    [[nodiscard]] char cross_type() const noexcept { return chr(48); }
    [[nodiscard]] char variation() const noexcept { return chr(49); }
};

struct RetailInterest : View {  // 1.7 (RPII)
    static constexpr char kType = 'N';
    static constexpr std::size_t kSize = 20;
    [[nodiscard]] std::string_view stock() const noexcept { return text(11, 8); }
    [[nodiscard]] char interest() const noexcept { return chr(19); }
};

struct DirectListing : View {  // 1.8
    static constexpr char kType = 'O';
    static constexpr std::size_t kSize = 48;
    [[nodiscard]] std::string_view stock() const noexcept { return text(11, 8); }
    [[nodiscard]] char eligible() const noexcept { return chr(19); }
    [[nodiscard]] Price min_price() const noexcept { return u32(20); }
    [[nodiscard]] Price max_price() const noexcept { return u32(24); }
    [[nodiscard]] Price near_price() const noexcept { return u32(28); }
    [[nodiscard]] std::uint64_t near_time() const noexcept { return u64(32); }
    [[nodiscard]] Price lower_collar() const noexcept { return u32(40); }
    [[nodiscard]] Price upper_collar() const noexcept { return u32(44); }
};

template <class... Ts>
struct TypeList {};

using AllMessages =
    TypeList<AddOrder, AddOrderMpid, OrderExecuted, OrderExecutedPrice, OrderCancel, OrderDelete, OrderReplace, Trade,
             CrossTrade, BrokenTrade, Imbalance, SystemEvent, StockDirectory, TradingAction, RegSho, MarketParticipant,
             BreakerLevels, BreakerStatus, IpoQuoting, AuctionCollar, OperationalHalt, RetailInterest, DirectListing>;

enum class Status : std::uint8_t {
    Ok,
    UnknownType,  // type byte not in the specification
    BadLength,    // known type, but not the length the specification gives
};

namespace detail {
template <class M, class H>
inline Status deliver(std::span<const std::byte> msg, H&& handler) {
    if (msg.size() != M::kSize) [[unlikely]]
        return Status::BadLength;
    // A handler only needs overloads for the messages it wants.
    if constexpr (std::invocable<H&, const M&>) handler(M{{msg.data()}});
    return Status::Ok;
}
}  // namespace detail

// Check one message and pass it, typed, to `handler`. Nothing past `msg` is ever read.
template <class H>
[[nodiscard]] inline Status dispatch(std::span<const std::byte> msg, H&& handler) {
    if (msg.empty()) return Status::BadLength;
    const char type = static_cast<char>(msg[0]);
    Status status = Status::UnknownType;
    [&]<class... Ms>(TypeList<Ms...>) {
        // Compiles to one comparison chain or jump table; the first match wins.
        (void)((type == Ms::kType && ((status = detail::deliver<Ms>(msg, handler)), true)) || ...);
    }(AllMessages{});
    return status;
}

struct FrameResult {
    std::size_t consumed = 0;       // bytes of whole frames processed
    std::uint64_t messages = 0;
    std::uint64_t unknown = 0;      // skipped: the length prefix still tells us where the next one starts
    std::uint64_t bad_length = 0;   // skipped likewise
    bool end_of_session = false;    // a zero-length frame was seen; nothing after it was read
};

// Nasdaq's files hold frames of: length(2, big-endian) message(length). Process every whole frame in `buf`.
// A partial frame at the end is left for the caller, who can supply more bytes and call again.
template <class H>
[[nodiscard]] inline FrameResult parse_frames(std::span<const std::byte> buf, H&& handler) {
    FrameResult r;
    while (buf.size() - r.consumed >= 2) {
        const std::size_t len = load_be<std::uint16_t>(buf.data() + r.consumed);
        if (len == 0) {
            r.consumed += 2;
            r.end_of_session = true;
            break;
        }
        if (buf.size() - r.consumed - 2 < len) break;
        const Status s = dispatch(buf.subspan(r.consumed + 2, len), handler);
        r.consumed += 2 + len;
        ++r.messages;
        r.unknown += s == Status::UnknownType;
        r.bad_length += s == Status::BadLength;
    }
    return r;
}

}  // namespace daybook::itch
