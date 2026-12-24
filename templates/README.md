# Daybook

A C++20 engine that rebuilds every stock's order book from a full day of real Nasdaq data, then uses it to ask:
**when a price suddenly jumps, how much do the resting orders in its way lose, and would reacting faster have saved them?**

![Average loss per jump against reaction time](figures/loss_by_latency.png)

**What it found, on two trading days and 100 stocks a day:**

- Orders in the way of a jump lose about {{loss_share_a}}¢ a share (2019) and {{loss_share_b}}¢ (2025) within a second. Nasdaq's
  rebate for very high-volume members was 0.29¢.
- Watching the stock's own price is too late for much of it. {{at_onset_a}} (2019) and {{at_onset_b}} (2025) of the loss has already happened at the first move. The 2025 share is too uncertain to say it is over half.
- Speed still helps. For moves that turned out to be jumps, cancelling within 50 µs instead of 1 ms would have saved {{saved_a}} and {{saved_b}} per jump, {{saved_share_a}} and {{saved_share_b}} of the loss.
  Nobody could know that in advance: only 1 in 220 and 1 in 89 first moves became jumps, and over all of them the saving is about 5¢ a move.
- Two simple market makers, replayed at their real place in the queue, lost money in all {{runs}} runs. With the realistic queue model, being faster made them lose less, not profit.

The hypotheses were written down and committed before the results ([HYPOTHESES.md](HYPOTHESES.md)), though only this repository's history shows that, and {{word_unsupported}} of the nine were not supported. Two unusual days
are a small sample: one is in a quiet holiday week, the other a half day after Thanksgiving. None of this describes Nasdaq in general.

It follows [Shockbook](https://shockbook-taupe.vercel.app), a simulator of the same race between fast traders and slow quotes. Shockbook describes a model.
This project measures real order flow. The [paper](paper/daybook.pdf) has the full method and results.

## Is the book right?

The feed is a list of {{messages_m}} million messages over the two days. One lost or misread message leaves the book wrong for the rest of the day.

| Check | 30 Dec 2019 | 28 Nov 2025 |
|---|---|---|
| Messages, uncompressed size | {{messages_a}}, {{gb_a}} GB | {{messages_b}}, {{gb_b}} GB |
| Unknown types, bad lengths, unknown orders, negative sizes, wrong symbols | {{errors_a}} | {{errors_b}} |
| Orders left when the day ends | {{left_a}} | {{left_b}} |
| Times a book was crossed or locked in continuous trading | {{spells_a}} | {{spells_b}} |
| ... in Nasdaq's own test symbols | {{spells_test_a}} | {{spells_test_b}} |
| ... between a halt ending and its reopening auction (longest {{longest_ms_a}} ms, {{longest_ms_b}} ms) | {{spells_halt_a}} | {{spells_halt_b}} |
| ... unexplained | {{spells_unexplained_a}} | {{spells_unexplained_b}} |
| Trades at an order's own price in continuous trading that hit the best price | {{at_best_a}} | {{at_best_b}} |

A second, deliberately plain book in Python ([scripts/reference.py](scripts/reference.py)), written from Nasdaq's specification, gives identical output for the
{{reference_days}} stock-days compared. Every ten minutes that means every price level and every order in its place in the queue; in between, all {{reference_changes}} changes of the best price or its size, with their times.
A separate AI review wrote a third book and compared it after every message, including the order of each queue: no difference in 56.6 million messages. The parser and book also pass their tests under
AddressSanitizer and UBSan, and are fuzzed (the book only with small order numbers).

About 0.2% of trades hit an order that was not first in its queue. In a sample of {{queue_stocks}} stocks a day, the order that was skipped usually traded in the very same nanosecond ({{same_ns_a}} and {{same_ns_b}} of
cases), so most of this looks like one large trade reported out of queue order. I have not explained the rest.

## How fast is it?

![Speed of seven book designs](figures/bench.png)

The usual textbook design, a hash map of orders linked to a tree of prices, handles {{link_mps}} million messages a second. An array indexed by order number plus a sorted
array of prices handles {{best_mps}} million, {{speedup}} times as many, because Nasdaq's order numbers are nearly sequential and most activity is near the best price. A whole day, decompressed, rebuilt and
checked, takes {{check_s_a}} seconds.

{{table_bench}}

Measured on a Ryzen 7 5800X desktop under WSL2, not a tuned server: one pinned core, {{bench_m}} million messages from 09:30 to {{bench_until}} held in memory, {{reps}} repetitions.
Decompression ({{inflate}} MB/s) runs on its own thread and is not included. Latencies include about {{timer_ns}} ns for reading the clock, and the operating system
adds a tail this setup cannot remove. Trust the ratios more than the speeds: over {{bench_runs}} runs on one day, the speed of a design differed by up to {{rerun_mps}} and the tail latencies by up to {{rerun_tail}} times. The lead over the textbook design was {{speedup_low}} to {{speedup_high}} times in the {{lead_runs}} runs that included it. This is a research tool, not trading infrastructure. [DESIGN.md](DESIGN.md) has the method and the full-day comparison.

## What the market makers lost

![Profit of two market makers by latency](figures/backtest.png)

Total profit in thousands of dollars, over 100 stocks. "Queue" uses the real queue; the other two bracket which trades would have reached the quote.

{{table_backtest}}

At 100 µs, the simple maker earns {{join_edge_a}} a share from the spread and {{join_rebate_a}} from the rebate, then the price moves {{join_after_a}} against it within a second (2019).
Even a high-volume rebate of $0.0029 leaves every run at a loss. These are two textbook strategies with settings fixed in advance, not evidence that market making loses money.

## Run it

Needs Linux or WSL, CMake 3.24+, a C++20 compiler and Python 3.12+ with venv (`python3-venv` on Ubuntu). Developed with GCC 15.2.

```bash
python3 -m venv .venv && . .venv/bin/activate && pip install -r requirements.txt
scripts/reproduce.sh                # build, test, check on an invented feed, redraw everything from saved results
scripts/reproduce.sh /path/to/data  # the same, after recomputing every result from Nasdaq's files
```

The second form needs two free files from [Nasdaq's sample directory](https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/): `12302019.NASDAQ_ITCH50.gz` (3.5 GB) and
`S112825-v50.txt.gz` (4.7 GB). They are read compressed and never loaded whole.

The [viewer](https://daybook-theta-snowy.vercel.app) replays 90 seconds of a book with a market maker in it, on **invented data**. [viewer/index.html](viewer/index.html) also opens without a server.

| Path | What it is |
|---|---|
| [src/itch.hpp](src/itch.hpp) | All 23 ITCH 5.0 message types, read in place without copying |
| [src/book.hpp](src/book.hpp) | The order book, with its data structures as template parameters |
| [src/jumps.hpp](src/jumps.hpp) | Finds jumps without looking ahead and follows the orders in their way |
| [src/backtest.hpp](src/backtest.hpp) | Queue-position replay, fill models, latency, strategies |
| [scripts/analyze_jumps.py](scripts/analyze_jumps.py) | Block bootstrap, corrected p-values, robustness checks |
| [scripts/smoke.sh](scripts/smoke.sh) | Every tool end to end on an invented feed, as run by CI |

## Data

No Nasdaq data is in this repository. I found no licence attached to the sample files, and Nasdaq's
[data policy](https://www.nasdaqtrader.com/content/AdministrationSupport/Policy/USEquitiesandOptionsDataPolicies.pdf) (section 3) says derived data that contains prices is
generally fee-liable. So the repository holds only statistics over many stocks, plus the lists of stock symbols studied. The viewer, the tests and CI run on a feed made by
[tools/synth.cpp](tools/synth.cpp).

## Limits

- Two days. A claim counts as supported only if it holds on both, but two holiday-season days cannot represent a year.
- Only Nasdaq's displayed orders are visible. Prices also move because of trading elsewhere, and the feed does not say who owns an order.
- "Would have saved" assumes everyone else behaves the same. If all makers cancelled faster, fast traders would adapt.
- The feed does not show what fast traders reacted to. Losses before the first move may come from an ordinary race on an outside signal, such as a future or another exchange.
- A few stocks dominate: AAPL is 30% of the 2019 loss, and the largest five are 57% and 43%.
- With optimistic fills, the simple maker lost $37,051 more when faster in 2019, so "faster is better" depends on the fill model.
- Losing during a jump is partly true by definition, since a jump is a moment when resting orders were at bad prices. The size and timing are the finding.
- The simulated maker is not in the real market. Its limit of 500 shares counts only shares it already holds, so orders in flight let it reach {{max_position}}.
- The rebate is Nasdaq's current [base rate](https://www.nasdaqtrader.com/Trader.aspx?id=PriceListTrading2) ($0.0018, or $0.0013 for Nasdaq-listed stocks), applied to both days.
  I did not find the 2019 base rate. The $0.0029 credit is from a [January 2020 filing](https://www.govinfo.gov/content/pkg/FR-2020-01-08/html/2020-00060.htm); a [May 2019 filing](https://www.govinfo.gov/content/pkg/FR-2019-05-21/html/2019-10508.htm) mentions one of $0.0030.
- Nasdaq publishes no checksums I could open, so the files were checked only for a complete, valid gzip stream.

## How it was made

Built with Claude Code, an AI coding tool, which did most of the work: the code, the analysis and the paper. A separate AI review recomputed the headline
results with its own code ([research/independent_check.cpp](research/independent_check.cpp)), which is where the figures over all first moves come from. Another planted 28 bugs in the code; the tests missed 18 at first and now catch them all.
