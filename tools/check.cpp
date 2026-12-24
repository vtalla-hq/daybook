// check FILE SYMBOLS.csv: rebuild every book over a whole day and count everything that should never happen.
// The summary is JSON on stdout. The CSV has one row per symbol, with activity from 09:30 to 10:00 for choosing symbols.
#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <memory>

#include "book.hpp"
#include "session.hpp"
#include "source.hpp"

using namespace daybook;

namespace {

struct PerSymbol {
    std::uint64_t messages = 0;
    std::uint64_t early_dollars = 0;  // displayed executions 09:30-10:00, in 1/10,000 dollars
    std::uint64_t early_trades = 0;
    Price early_last = 0;
    std::uint64_t crossed_since = 0;  // when the present crossed or locked spell began, 0 if none
};

struct Checker {
    Session session;
    Book<> book;
    std::vector<PerSymbol> sym = std::vector<PerSymbol>(65536);
    std::uint64_t book_messages = 0, in_continuous = 0;
    std::uint64_t executions = 0, exec_at_best = 0, exec_at_front = 0;
    std::uint64_t priced_executions = 0, priced_nonprintable = 0;
    std::uint64_t crossed = 0, locked = 0, spells = 0, spells_reopening = 0, spells_test_symbol = 0, longest_spell = 0;
    std::uint64_t shares_displayed = 0, shares_hidden = 0, shares_cross = 0;
    Ref max_ref = 0;
    std::uint64_t peak_live = 0;
    std::vector<std::string> examples;

    template <class M>
    void operator()(const M& m) {
        session(m);
        PerSymbol& s = sym[m.locate()];
        ++s.messages;
        if constexpr (std::same_as<M, itch::Trade>) shares_hidden += m.shares();
        if constexpr (std::same_as<M, itch::CrossTrade>) shares_cross += m.shares();
        if constexpr (requires { m.new_ref(); }) max_ref = std::max(max_ref, m.new_ref());
        else if constexpr (requires { m.side(); }) max_ref = std::max(max_ref, m.ref());

        const Change c = apply(book, m);
        if (c.kind == Change::Kind::None) return;
        ++book_messages;
        peak_live = std::max<std::uint64_t>(peak_live, book.live_orders());
        const bool live = session.continuous(m.locate());
        in_continuous += live;

        if (c.kind == Change::Kind::Execute) {
            Price price = c.price;
            if constexpr (std::same_as<M, itch::OrderExecutedPrice>) {
                price = m.price();
                ++priced_executions;
                priced_nonprintable += m.printable() == 'N';
            } else if (live) {
                ++executions;
                exec_at_best += c.at_best;
                exec_at_front += c.at_best && c.at_front;
            }
            shares_displayed += c.shares;
            const std::uint64_t t = m.timestamp();
            if (live && t >= clock_time(9, 30) && t < clock_time(10, 0)) {
                s.early_dollars += std::uint64_t{price} * c.shares;
                ++s.early_trades;
                s.early_last = price;
            }
        }

        const Level* bid = book.best(m.locate(), Side::Buy);
        const Level* ask = book.best(m.locate(), Side::Sell);
        const bool bad = live && bid && ask && to_price(Side::Buy, bid->key) >= to_price(Side::Sell, ask->key);
        if (bad) {
            (to_price(Side::Buy, bid->key) > to_price(Side::Sell, ask->key) ? crossed : locked) += 1;
            if (s.crossed_since == 0) {
                s.crossed_since = m.timestamp();
                ++spells;
                const SymbolInfo& info = session.symbols[m.locate()];
                if (info.authenticity != 'P')
                    ++spells_test_symbol;
                else if (info.reopening)
                    ++spells_reopening;
                else if (examples.size() < 20) examples.push_back(session.symbols[m.locate()].name + "@" + std::to_string(m.timestamp()));
            }
        } else if (s.crossed_since != 0) {
            const std::uint64_t length = m.timestamp() - s.crossed_since;
            longest_spell = std::max(longest_spell, length);
            s.crossed_since = 0;
        }
    }
};

}  // namespace

int main(int argc, char** argv) try {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s FILE SYMBOLS.csv\n", argv[0]);
        return 2;
    }
    const auto c = std::make_unique<Checker>();
    ByteSource src(argv[1]);
    const auto begin = std::chrono::steady_clock::now();
    const StreamResult r = stream_messages(src, *c);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();

    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> csv(std::fopen(argv[2], "w"), std::fclose);
    if (!csv) throw std::runtime_error("cannot write the CSV");
    std::fprintf(csv.get(), "symbol,locate,classification,etp,authenticity,market,round_lot,messages,early_dollars,early_trades,early_last\n");
    std::size_t symbols = 0;
    std::size_t still_crossed = 0;
    for (std::size_t i = 1; i < 65536; ++i) {
        const SymbolInfo& s = c->session.symbols[i];
        const PerSymbol& p = c->sym[i];
        if (s.name.empty()) continue;
        ++symbols;
        still_crossed += p.crossed_since != 0;
        std::fprintf(csv.get(), "%s,%zu,%c,%c,%c,%c,%u,%" PRIu64 ",%.0f,%" PRIu64 ",%.4f\n", s.name.c_str(), i, s.classification,
                     s.etp, s.authenticity, s.market, s.round_lot, p.messages, static_cast<double>(p.early_dollars) / 1e4,
                     p.early_trades, p.early_last / 1e4);
    }

    const BookErrors& e = c->book.errors();
    const auto line = [](const char* key, std::uint64_t v, const char* end = ",") { std::printf("  \"%s\": %" PRIu64 "%s\n", key, v, end); };
    std::printf("{\n");
    line("bytes", r.bytes);
    line("messages", r.messages);
    line("unknown_type", r.unknown);
    line("bad_length", r.bad_length);
    line("truncated", r.truncated);
    line("symbols", symbols);
    line("book_messages", c->book_messages);
    line("book_messages_in_continuous_trading", c->in_continuous);
    line("error_unknown_reference", e.unknown_ref);
    line("error_duplicate_reference", e.duplicate_ref);
    line("error_reduced_below_zero", e.oversize);
    line("error_wrong_symbol", e.wrong_locate);
    line("error_bad_field", e.bad_field);
    line("orders_left_at_end", c->book.live_orders());
    line("peak_live_orders", c->peak_live);
    line("largest_reference", c->max_ref);
    line("index_bytes", c->book.ref_index().bytes());
    line("crossed_after_message", c->crossed);
    line("locked_after_message", c->locked);
    line("crossed_or_locked_spells", c->spells);
    line("spells_in_test_symbols", c->spells_test_symbol);
    line("spells_between_resume_and_reopening_cross", c->spells_reopening);
    line("spells_never_resolved", still_crossed);
    line("longest_spell_ns", c->longest_spell);
    line("executions_continuous", c->executions);
    line("executions_at_best_price", c->exec_at_best);
    line("executions_at_front_of_best_queue", c->exec_at_front);
    line("executions_with_price", c->priced_executions);
    line("executions_with_price_nonprintable", c->priced_nonprintable);
    line("shares_executed_displayed", c->shares_displayed);
    line("shares_executed_hidden", c->shares_hidden);
    line("shares_executed_in_crosses", c->shares_cross);
    std::printf("  \"seconds\": %.1f,\n  \"unexplained_spells\": [", seconds);  // decompress, parse, rebuild and check
    for (std::size_t i = 0; i < c->examples.size(); ++i) std::printf("%s\"%s\"", i ? ", " : "", c->examples[i].c_str());
    std::printf("]\n}\n");
    require_whole_day(r);
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
