#include <doctest/doctest.h>
#include <zlib-ng.h>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <random>
#include <string>

#include "encode.hpp"
#include "itch.hpp"
#include "source.hpp"

using namespace daybook;
using namespace std::string_view_literals;

namespace {

std::vector<std::byte> bytes(std::initializer_list<int> v) {
    std::vector<std::byte> out;
    for (const int x : v) out.push_back(static_cast<std::byte>(x));
    return out;
}

// Decode one frame, require it to be an M, and run the checks on it.
template <class M, class F>
void check_one(const Encoder& e, F&& checks) {
    REQUIRE(e.out.size() == M::kSize + 2);
    // An exact-size heap copy, so AddressSanitizer sees any read past the message.
    const std::vector<std::byte> exact(e.out.begin() + 2, e.out.end());
    int seen = 0;
    const auto status = itch::dispatch(exact, [&]<class T>(const T& m) {
        if constexpr (std::same_as<T, M>) {
            ++seen;
            CHECK(m.type() == M::kType);
            CHECK(m.locate() == 0x1234);
            CHECK(m.tracking() == 7);
            CHECK(m.timestamp() == 34'200'123'456'789);
            checks(m);
        }
    });
    CHECK(status == itch::Status::Ok);
    CHECK(seen == 1);
}

Encoder start(char type) {
    Encoder e;
    e.begin(type, 0x1234, 34'200'123'456'789, 7);
    return e;
}

}  // namespace

TEST_CASE("an add order written out by hand as raw bytes") {
    const auto raw = bytes({
        'A',                                             // type
        0x00, 0x0D,                                      // locate 13
        0x00, 0x02,                                      // tracking 2
        0x1F, 0x1A, 0xCE, 0xDA, 0xDB, 0x15,              // 0x1F1ACEDADB15 = 34,200,000,060,181 ns = 09:30:00.000060181
        0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,  // reference 65538
        'B',                                             // buy
        0x00, 0x00, 0x01, 0x2C,                          // 300 shares
        'A', 'A', 'P', 'L', ' ', ' ', ' ', ' ',          // stock
        0x00, 0x2C, 0x6C, 0xEC,                          // 2,911,468 = $291.1468
    });
    REQUIRE(raw.size() == 36);
    bool seen = false;
    const auto s = itch::dispatch(raw, [&](const itch::AddOrder& m) {
        seen = true;
        CHECK(m.locate() == 13);
        CHECK(m.tracking() == 2);
        CHECK(m.timestamp() == 34'200'000'060'181);
        CHECK(m.ref() == 65538);
        CHECK(m.side() == 'B');
        CHECK(m.shares() == 300);
        CHECK(m.stock() == "AAPL"sv);
        CHECK(m.price() == 2'911'468);
    });
    CHECK(s == itch::Status::Ok);
    CHECK(seen);
}

TEST_CASE("every message type decodes to the fields that were written") {
    using u32 = std::uint32_t;
    using u64 = std::uint64_t;
    constexpr u64 kRef = 0x0102030405060708;
    constexpr u64 kMatch = 0xF1F2F3F4F5F6F7F8;
    Encoder e;

    (e = start('S')).chr('Q').end();
    check_one<itch::SystemEvent>(e, [](auto m) { CHECK(m.event() == 'Q'); });

    (e = start('R')).text("BRK.A", 8).chr('N').chr('D').num(u32{100}).chr('Y').chr('C').text("CB", 2).chr('P').chr('Y');
    e.chr('N').chr('1').chr('Y').num(u32{3}).chr('N').end();
    check_one<itch::StockDirectory>(e, [](auto m) {
        CHECK(m.stock() == "BRK.A"sv);
        CHECK(m.market_category() == 'N');
        CHECK(m.financial_status() == 'D');
        CHECK(m.round_lot() == 100);
        CHECK(m.round_lots_only() == 'Y');
        CHECK(m.classification() == 'C');
        CHECK(m.sub_type() == "CB"sv);
        CHECK(m.authenticity() == 'P');
        CHECK(m.short_sale_threshold() == 'Y');
        CHECK(m.ipo_flag() == 'N');
        CHECK(m.luld_tier() == '1');
        CHECK(m.etp_flag() == 'Y');
        CHECK(m.etp_leverage() == 3);
        CHECK(m.inverse() == 'N');
    });

    (e = start('H')).text("ABCDEFGH", 8).chr('P').chr(' ').text("LUDP", 4).end();
    check_one<itch::TradingAction>(e, [](auto m) {
        CHECK(m.stock() == "ABCDEFGH"sv);  // full width: nothing to trim
        CHECK(m.state() == 'P');
        CHECK(m.reason() == "LUDP"sv);
    });

    (e = start('Y')).text("X", 8).chr('1').end();
    check_one<itch::RegSho>(e, [](auto m) {
        CHECK(m.stock() == "X"sv);
        CHECK(m.action() == '1');
    });

    (e = start('L')).text("GSCO", 4).text("MSFT", 8).chr('Y').chr('N').chr('A').end();
    check_one<itch::MarketParticipant>(e, [](auto m) {
        CHECK(m.mpid() == "GSCO"sv);
        CHECK(m.stock() == "MSFT"sv);
        CHECK(m.primary() == 'Y');
        CHECK(m.mode() == 'N');
        CHECK(m.state() == 'A');
    });

    (e = start('V')).num(u64{1}).num(u64{2}).num(kRef).end();
    check_one<itch::BreakerLevels>(e, [&](auto m) {
        CHECK(m.level1() == 1);
        CHECK(m.level2() == 2);
        CHECK(m.level3() == kRef);
    });

    (e = start('W')).chr('2').end();
    check_one<itch::BreakerStatus>(e, [](auto m) { CHECK(m.level() == '2'); });

    (e = start('K')).text("NEWCO", 8).num(u32{36'000}).chr('A').num(u32{170'000}).end();
    check_one<itch::IpoQuoting>(e, [](auto m) {
        CHECK(m.stock() == "NEWCO"sv);
        CHECK(m.release_time() == 36'000);
        CHECK(m.qualifier() == 'A');
        CHECK(m.price() == 170'000);
    });

    (e = start('J')).text("X", 8).num(u32{10}).num(u32{12}).num(u32{8}).num(u32{1}).end();
    check_one<itch::AuctionCollar>(e, [](auto m) {
        CHECK(m.stock() == "X"sv);
        CHECK(m.reference() == 10);
        CHECK(m.upper() == 12);
        CHECK(m.lower() == 8);
        CHECK(m.extension() == 1);
    });

    (e = start('h')).text("X", 8).chr('Q').chr('H').end();
    check_one<itch::OperationalHalt>(e, [](auto m) {
        CHECK(m.stock() == "X"sv);
        CHECK(m.market() == 'Q');
        CHECK(m.action() == 'H');
    });

    (e = start('A')).num(kRef).chr('S').num(u32{500}).text("MSFT", 8).num(u32{2'000'000'000}).end();
    check_one<itch::AddOrder>(e, [&](auto m) {
        CHECK(m.ref() == kRef);
        CHECK(m.side() == 'S');
        CHECK(m.shares() == 500);
        CHECK(m.stock() == "MSFT"sv);
        CHECK(m.price() == 2'000'000'000);  // the largest price the specification allows
    });

    (e = start('F')).num(kRef).chr('B').num(u32{1}).text("MSFT", 8).num(u32{1}).text("NSDQ", 4).end();
    check_one<itch::AddOrderMpid>(e, [&](auto m) {
        CHECK(m.ref() == kRef);
        CHECK(m.side() == 'B');
        CHECK(m.shares() == 1);
        CHECK(m.stock() == "MSFT"sv);
        CHECK(m.price() == 1);
        CHECK(m.mpid() == "NSDQ"sv);
    });

    (e = start('E')).num(kRef).num(u32{77}).num(kMatch).end();
    check_one<itch::OrderExecuted>(e, [&](auto m) {
        CHECK(m.ref() == kRef);
        CHECK(m.shares() == 77);
        CHECK(m.match() == kMatch);
    });

    (e = start('C')).num(kRef).num(u32{77}).num(kMatch).chr('N').num(u32{12'345}).end();
    check_one<itch::OrderExecutedPrice>(e, [&](auto m) {
        CHECK(m.ref() == kRef);
        CHECK(m.shares() == 77);
        CHECK(m.match() == kMatch);
        CHECK(m.printable() == 'N');
        CHECK(m.price() == 12'345);
    });

    (e = start('X')).num(kRef).num(u32{5}).end();
    check_one<itch::OrderCancel>(e, [&](auto m) {
        CHECK(m.ref() == kRef);
        CHECK(m.shares() == 5);
    });

    (e = start('D')).num(kRef).end();
    check_one<itch::OrderDelete>(e, [&](auto m) { CHECK(m.ref() == kRef); });

    (e = start('U')).num(kRef).num(kMatch).num(u32{9}).num(u32{10}).end();
    check_one<itch::OrderReplace>(e, [&](auto m) {
        CHECK(m.old_ref() == kRef);
        CHECK(m.new_ref() == kMatch);
        CHECK(m.shares() == 9);
        CHECK(m.price() == 10);
    });

    (e = start('P')).num(u64{0}).chr('B').num(u32{40}).text("SPY", 8).num(u32{3'200'050}).num(kMatch).end();
    check_one<itch::Trade>(e, [&](auto m) {
        CHECK(m.ref() == 0);
        CHECK(m.side() == 'B');
        CHECK(m.shares() == 40);
        CHECK(m.stock() == "SPY"sv);
        CHECK(m.price() == 3'200'050);
        CHECK(m.match() == kMatch);
    });

    (e = start('Q')).num(u64{1'000'000}).text("SPY", 8).num(u32{5}).num(kMatch).chr('C').end();
    check_one<itch::CrossTrade>(e, [&](auto m) {
        CHECK(m.shares() == 1'000'000);
        CHECK(m.stock() == "SPY"sv);
        CHECK(m.price() == 5);
        CHECK(m.match() == kMatch);
        CHECK(m.cross_type() == 'C');
    });

    (e = start('B')).num(kMatch).end();
    check_one<itch::BrokenTrade>(e, [&](auto m) { CHECK(m.match() == kMatch); });

    (e = start('I')).num(u64{3}).num(u64{4}).chr('S').text("SPY", 8).num(u32{5}).num(u32{6}).num(u32{7}).chr('O').chr('L').end();
    check_one<itch::Imbalance>(e, [](auto m) {
        CHECK(m.paired() == 3);
        CHECK(m.imbalance() == 4);
        CHECK(m.direction() == 'S');
        CHECK(m.stock() == "SPY"sv);
        CHECK(m.far_price() == 5);
        CHECK(m.near_price() == 6);
        CHECK(m.reference() == 7);
        CHECK(m.cross_type() == 'O');
        CHECK(m.variation() == 'L');
    });

    (e = start('N')).text("SPY", 8).chr('A').end();
    check_one<itch::RetailInterest>(e, [](auto m) {
        CHECK(m.stock() == "SPY"sv);
        CHECK(m.interest() == 'A');
    });

    (e = start('O')).text("NEWCO", 8).chr('Y').num(u32{1}).num(u32{2}).num(u32{3}).num(u64{4}).num(u32{5}).num(u32{6}).end();
    check_one<itch::DirectListing>(e, [](auto m) {
        CHECK(m.stock() == "NEWCO"sv);
        CHECK(m.eligible() == 'Y');
        CHECK(m.min_price() == 1);
        CHECK(m.max_price() == 2);
        CHECK(m.near_price() == 3);
        CHECK(m.near_time() == 4);
        CHECK(m.lower_collar() == 5);
        CHECK(m.upper_collar() == 6);
    });
}

TEST_CASE("wrong lengths and unknown types are refused before any field is read") {
    int calls = 0;
    const auto count = [&](const auto&) { ++calls; };
    CHECK(itch::dispatch({}, count) == itch::Status::BadLength);
    CHECK(itch::dispatch(bytes({'z'}), count) == itch::Status::UnknownType);
    // Every length from 1 to 60 for every type byte: Ok exactly when the length is the specified one.
    for (int type = 0; type < 256; ++type) {
        std::size_t want = 0;
        [&]<class... Ms>(itch::TypeList<Ms...>) {
            ((static_cast<char>(type) == Ms::kType ? void(want = Ms::kSize) : void()), ...);
        }(itch::AllMessages{});
        for (std::size_t n = 1; n <= 60; ++n) {
            const std::vector<std::byte> m(n, static_cast<std::byte>(type));
            const auto expected = want == 0   ? itch::Status::UnknownType
                                  : want == n ? itch::Status::Ok
                                              : itch::Status::BadLength;
            CHECK(itch::dispatch(m, count) == expected);
        }
    }
    CHECK(calls == 23);  // one good length for each of the 23 message types
}

TEST_CASE("frames: partial tails wait, bad frames are skipped, a zero length ends the session") {
    Encoder e;
    e.begin('D', 1, 10).num(std::uint64_t{1}).end();
    e.begin('z', 1, 11).end();                         // unknown type
    e.begin('D', 1, 12).num(std::uint32_t{1}).end();   // too short for its type
    e.begin('D', 1, 13).num(std::uint64_t{2}).end();
    const std::size_t whole = e.out.size();

    std::vector<std::uint64_t> refs;
    const auto take = [&](const itch::OrderDelete& m) { refs.push_back(m.ref()); };
    auto r = itch::parse_frames(e.out, take);
    CHECK(r.consumed == whole);
    CHECK(r.messages == 4);
    CHECK(r.unknown == 1);
    CHECK(r.bad_length == 1);
    CHECK_FALSE(r.end_of_session);
    CHECK(refs == std::vector<std::uint64_t>{1, 2});

    for (std::size_t cut = 0; cut < whole; ++cut) {
        const std::vector<std::byte> part(e.out.begin(), e.out.begin() + static_cast<std::ptrdiff_t>(cut));
        const auto p = itch::parse_frames(part, [](const auto&) {});
        CHECK(p.consumed <= cut);
        CHECK(p.messages < 4);
    }

    e.out.insert(e.out.end(), 2, std::byte{0});
    e.begin('D', 1, 14).num(std::uint64_t{3}).end();
    refs.clear();
    r = itch::parse_frames(e.out, take);
    CHECK(r.end_of_session);
    CHECK(refs.size() == 2);
}

TEST_CASE("a gzipped, a multi-member gzipped and a plain file give the same stream; a cut file is reported") {
    // Big enough to cross the 1 MiB buffer several times, with frame sizes that never line up with it.
    Encoder e;
    std::mt19937 rng(5);
    std::uint64_t want_sum = 0;
    std::uint64_t want_n = 0;
    while (e.out.size() < 3'500'000) {
        const std::uint64_t ref = rng();
        if (rng() % 2 == 0)
            e.begin('D', 1, want_n).num(ref).end();
        else
            e.begin('X', 1, want_n).num(ref).num(std::uint32_t{1}).end();
        want_sum += ref;
        ++want_n;
    }
    const auto dir = std::filesystem::temp_directory_path() / ("daybook_test_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directory(dir);
    const auto write = [&](const char* name, std::span<const std::byte> data) {
        const std::string path = (dir / name).string();
        const std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(path.c_str(), "wb"), std::fclose);
        REQUIRE(f);
        REQUIRE(std::fwrite(data.data(), 1, data.size(), f.get()) == data.size());
        return path;
    };
    const auto gzip = [](std::span<const std::byte> data) {
        zng_stream z{};
        REQUIRE(zng_deflateInit2(&z, 1, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
        std::vector<std::byte> out(zng_deflateBound(&z, data.size()));
        z.next_in = reinterpret_cast<const std::uint8_t*>(data.data());
        z.avail_in = static_cast<std::uint32_t>(data.size());
        z.next_out = reinterpret_cast<std::uint8_t*>(out.data());
        z.avail_out = static_cast<std::uint32_t>(out.size());
        REQUIRE(zng_deflate(&z, Z_FINISH) == Z_STREAM_END);
        out.resize(z.total_out);
        zng_deflateEnd(&z);
        return out;
    };
    const auto run = [&](const std::string& path) {
        std::uint64_t sum = 0;
        ByteSource src(path);
        const auto r = stream_messages(src, [&](const auto& m) {
            if constexpr (requires { m.ref(); }) sum += m.ref();
        });
        return std::pair(sum, r);
    };

    const std::span<const std::byte> all(e.out);
    auto [plain_sum, plain] = run(write("plain", all));
    CHECK(plain_sum == want_sum);
    CHECK(plain.messages == want_n);
    CHECK(plain.bytes == e.out.size());
    CHECK_FALSE(plain.truncated);

    const auto gz = gzip(all);
    auto [gz_sum, gzr] = run(write("one.gz", gz));
    CHECK(gz_sum == want_sum);
    CHECK_FALSE(gzr.truncated);

    auto two = gzip(all.first(1'000'001));
    const auto second = gzip(all.subspan(1'000'001));
    two.insert(two.end(), second.begin(), second.end());
    auto [two_sum, two_r] = run(write("two.gz", two));
    CHECK(two_sum == want_sum);
    CHECK_FALSE(two_r.truncated);

    CHECK(run(write("cut.gz", std::span(gz).first(gz.size() / 2))).second.truncated);
    CHECK(run(write("cut", all.first(all.size() - 1))).second.truncated);
    CHECK(run(write("empty", all.first(0))).second.messages == 0);
    CHECK_THROWS_AS(require_whole_day(plain), std::runtime_error);  // whole messages, but the feed never said it was finished
    Encoder ended;
    ended.begin('S', 0, 1).chr('C').end();
    CHECK_NOTHROW(require_whole_day(run(write("ended", ended.out)).second));

    auto corrupt = gz;
    for (std::size_t i = corrupt.size() / 2; i < corrupt.size() / 2 + 64; ++i) corrupt[i] = std::byte{0xAA};
    CHECK_THROWS_AS(run(write("corrupt.gz", corrupt)), std::runtime_error);
    {   // stopping early must not hang on the reading thread
        ByteSource src(write("early.gz", gz));
        int rounds = 0;
        const auto r = stream_messages(src, [](const auto&) {}, [&] { return rounds++ < 1; });
        CHECK(r.messages > 0);
        CHECK(r.messages < want_n);
        CHECK_FALSE(r.truncated);
    }
    CHECK_THROWS_AS(ByteSource((dir / "missing").string()), std::runtime_error);
    std::filesystem::remove_all(dir);
}
