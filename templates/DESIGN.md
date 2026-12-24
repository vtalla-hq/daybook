# Design decisions

What was chosen, what was rejected, and how each choice was checked. Definitions for the research are in [HYPOTHESES.md](HYPOTHESES.md).

## Parser

- **Views, not structs.** A message is a pointer into the input buffer. Each accessor reads its field at the offset given in the
  [specification](https://nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf) and swaps the byte order. Nothing is copied, and a field
  nobody asks for costs nothing. *Rejected:* casting to a packed struct, which is undefined behaviour in C++ and easy to get wrong with 6-byte timestamps.
- **One bounds check.** `dispatch` is the only way to get a view, and it first checks that the message has exactly the length its type requires. After that no accessor can read out of bounds.
- **Bad input is counted, not trusted.** An unknown type or a wrong length is skipped and reported. The fuzz target feeds arbitrary bytes and touches every field.
- **Tests do not use the parser's own encoder alone.** One message is written out by hand as raw bytes from the specification, so an encoder and a decoder that
  share a mistake would still be caught.

## Reading the file

The file is decompressed in 1 MiB blocks on a second thread, through a ring of eight blocks. Memory use does not depend on the file size.
Decompression alone runs at {{inflate}} MB/s, which would add about {{inflate_s_a}} seconds to the first day if it shared a thread with the book. *Rejected:* decompressing to disk first
({{gb_a}} and {{gb_b}} GB) and `mmap`, which is simpler but needs the space.

A file that is cut short gives a wrong book with no other sign, so every tool stops with an error unless it has seen the feed's own end-of-messages event.

## The book

Each order sits in a pool and is linked to its neighbours in the queue at its price. Cancelling an order in the middle of a queue is then constant time, and the
queue order is always known, which the backtester needs. Prices are integers in 1/10,000 dollar, as in the feed. Two choices are template parameters, so they could be measured on
real messages:

**Finding an order by its number.** *Hash map:* `std::unordered_map`. *Flat hash:* open addressing with linear probing; a delete shifts later entries back,
so there are no tombstones. *Paged array:* a two-level array indexed by the number itself, with empty pages recycled. This works only because Nasdaq's numbers are nearly sequential.

**Keeping prices sorted.** *Tree:* `std::map`. *Sorted array:* best price last, searched from the best end, so a typical insert moves only a few entries.

**The baseline.** The usual textbook book keeps, in every order, a pointer to its price level, so a cancel or an execution never searches the tree. That is a different layout, not a choice of
template parameters, so it is written separately in [bench/textbook.hpp](bench/textbook.hpp), with its hash map sized in advance. A test checks that it reports the same changes as the main book. The plain "hash map + tree" row
searches the tree every time and is slower than a careful textbook version, so the speedup is quoted against the linked one.

{{table_bench}}

*Method.* The feed of 2019-12-30 up to {{bench_until}} is held in memory. Messages before 09:30 fill each book untimed; the {{bench_m}} million after it are timed. The designs take
turns within each of {{reps}} repetitions, so drift in the machine affects all of them. Latency is a separate pass in each repetition, with percentiles over all of them together. It reads the CPU's time-stamp counter around each message with fences, which itself
costs about {{timer_ns}} ns and stops the CPU from overlapping work between messages. That is why p50 is longer than the throughput suggests. The process is pinned to one core, but
WSL2 is a virtual machine on a desktop that was running other programs, so read the p99.9 column as an upper bound. The repetitions vary noticeably (see the range).
The whole benchmark was run {{bench_runs}} times over one day (`results/bench*.json`; the textbook design was added for the last {{lead_runs}}). Speeds differed from the table by up to {{rerun_mps}}, p99 and p99.9 by up to {{rerun_tail}} times. The lead of the fastest design over the
textbook one was {{speedup_low}} to {{speedup_high}} times. The absolute speeds are rough, and the tails say little.

Those are the first minutes of trading. Over the whole day, with decompression on its own thread:

{{table_full_day}}

Median of {{full_reps}} runs in alternating order. Here the page size makes no real difference to speed, and 64 slots needs far less memory; the flat hash needs least of all. I kept 1,024 slots a page as the default because it was
fastest in the busiest minutes. It costs memory: {{index_gb_a}} GB on the first day and {{index_gb_b}} GB on
the second, because one long-lived order keeps its whole page. A machine with less memory should use 64 slots or the flat hash. If Nasdaq stopped numbering orders
sequentially, the paged array would be the wrong choice, and a number too large for it is refused instead of allocating without limit.

## Is the book right?

- **Invariants.** `tools/check` counts every impossible event (unknown order, more shares removed than the order has, wrong symbol) instead of assuming none happen. Both days have none.
- **Crossed books.** A bid at or above the ask in continuous trading should not happen. The first version of this check reported zero, for a bad reason: it took the wrong system events
  as the open and close, so it never looked during market hours. Fixed, it finds {{spells_a}} and {{spells_b}} spells. {{spells_test_a}} and {{spells_test_b}} are in Nasdaq's test symbols. The rest fall between
  the message that ends a halt and the reopening auction, when orders of both sides are already queued. None last longer than {{longest_ms_b}} ms.
- **A second implementation.** `scripts/reference.py` was written from the specification, in another language, with no shared code and the simplest possible structures. At each sampled time it prints
  every price level and a hash of the reference number and size of each order in its queue, oldest first, plus a running hash of every change of the best price so far. That last one covers what happened between the samples, ten minutes
  apart on real data. Deeper levels are not compared between samples. For the real days it read files cut out by `tools/split`, so finding a symbol in the whole feed is compared only on the invented feed (`scripts/smoke.sh`).
- **Halts on Nasdaq alone** (message `h`) are parsed but do not stop trading in a book here. Neither day has a single one.
- **Trades as a test.** A trade should hit the best price and the front of its queue. At the best price: {{at_best_a}} on the first day, {{at_best_b}} on the second. {{front_a}} and {{front_b}} hit the front of the queue. In a
  sample of {{queue_stocks}} stocks a day (`scripts/queue_order.py`), the skipped order traded in the same nanosecond in {{same_ns_a}} and {{same_ns_b}} of cases, which looks like one large trade reported out of queue order. The rest is
  unexplained. For the backtest, this means the queue model is wrong about roughly one trade in 500.

## Jumps

- **Two clocks.** The *onset* is the first change of the mid after it was last at its starting extreme inside the 10 ms window. In 9.8% and 21.9% of jumps the mid had already moved earlier in the 10 ms before it. It is known to start a jump only in hindsight. The *trigger* is the moment the move reaches the threshold, which a trader could know. Results from the onset
  answer "how much was avoidable by reacting to this price, at best"; results from the trigger answer "what could someone watching this price have saved".
- **No look-ahead.** Detection at time *t* reads only messages up to *t*. A test cuts the feed at many points and checks that earlier triggers never change.
- **Blocks, not events.** Many stocks jump together, so 3,758 jumps are not 3,758 independent facts. Whole five-minute blocks are resampled, all stocks together.
  *Rejected:* a t-test over jumps, which would give intervals that are far too narrow.
- **What the pilot did.** 20 other stocks on the same two days. Eight combinations of threshold and window were tried before one was chosen, and the full analysis was run on it, so it informed every claim, not only H2.
  H5 uses the same SPY jumps in the pilot and the study. A few pilot stocks of one day are study stocks on the other day.
- **Stocks are not resampled in the main intervals.** Resampling stocks and blocks together widens the loss per share to 0.79¢–1.53¢ (2019) and 0.71¢–2.34¢ (2025).
- **Two days, one claim.** The p-value of a claim is the worse of the two days, then corrected for testing five claims (Holm).

## Fill models

The simulated maker is never in the real book. Its order is tracked beside it. When an order of ours arrives at a price, every share already there is ahead of us.

| Event | Optimistic | Queue | Pessimistic |
|---|---|---|---|
| Trade at a worse price than ours | fill | fill | fill |
| Trade at our price with an order that arrived before ours | fill | they trade, we move up | no fill |
| Trade at our price with an order that arrived after ours | fill | fill | no fill |
| Trade at our price with a hidden order | fill | no fill (*) | no fill |
| An order ahead of us is cancelled | – | we move up | – |
| A new opposite order at our price (it would have hit us) | fill | fill | no fill |
| A new opposite order priced through ours | fill | fill | fill |

(*) Displayed orders rank ahead of hidden ones, so this should be a fill. Two separate trials of a corrected rule moved the total over 100 stocks by less than $5,000 in every run, and all runs still lost. That code is not in this repository. The rule was kept as planned.

- **Latency** is the time from a market event to our change taking effect. Until then the old quote can still be hit. A quote that would trade on arrival is refused (post-only).
- **The bracket is on fills, not on profit.** When the average fill loses money, a model with fewer fills can lose less. "Pessimistic" is therefore not always the worst result.
- **What the tests catch.** A review planted 28 bugs one at a time, and the first tests missed 18 of them, including sells that paid cash. Tests were added for each rule: selling, halts, crosses, replaced orders, fees, calibration. Now all 28
  are caught, and 8 more. The invented feed's 144 backtests are also compared with saved results (`tests/expected_backtest.json`).
- **No look-ahead.** A strategy sees only the state after the latest message. A test gives it two different futures after a cut and requires that everything it was shown before the cut is identical.
- **Nobody reacts to us.** That is reasonable only for small orders, so quotes are 100 shares.
- **Settings** come from 09:45 to 10:00 of the same stock and are never tuned on results. *Rejected:* searching for the best risk aversion, which on two days would only find luck.
- **The position limit counts only shares already held.** A real risk check would also count orders that are resting or in flight. So the position can pass 500 shares; the largest was {{max_position}}. In a trial with a hard limit
  (20 stocks, 2019, queue model) no total changed by more than $146.

## Fees

Checked on 2026-12-24.

- Base rebate for adding displayed liquidity: $0.0018 a share, or $0.0013 for Nasdaq-listed stocks. Fee for taking: $0.0030. From Nasdaq's
  [price list](https://www.nasdaqtrader.com/Trader.aspx?id=PriceListTrading2) as shown on that date. I did not find the base rate in force on the two days studied.
- $0.0029 was a credit for very high-volume members in December 2019, from a
  [rule filing](https://www.govinfo.gov/content/pkg/FR-2020-01-08/html/2020-00060.htm). [HYPOTHESES.md](HYPOTHESES.md) calls it the highest tier; the filing does not say that, and that file is kept as registered.
- Clearing, regulatory fees, market data, and the cost of a fast connection are left out. All of them would make the results worse.

## Data terms

The sample files come from Nasdaq's public directory. I found no licence with them. Nasdaq's
[US Equities and Options Data Policies](https://www.nasdaqtrader.com/content/AdministrationSupport/Policy/USEquitiesandOptionsDataPolicies.pdf) (version 2.6, section 3) say derived data must not
allow the original to be reconstructed or stand in for it, and that derived data containing prices is generally fee-liable. Volume-only data is free. So: no raw messages, no per-event tables
and no price series in the repository, and the public viewer uses invented data. This is my reading, not legal advice.

## Left out on purpose

Other exchanges, a live feed, order entry, kernel bypass, a strategy search, and a GUI for real data. None was needed for the question.
