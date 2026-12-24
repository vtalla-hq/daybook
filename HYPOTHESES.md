# Hypotheses, definitions and rules, written before looking at the main results

Committed on 2026-12-24, before `tools/jumps` was run on any of the 100 study symbols of either day. The git history shows the order.

**What had been seen by then.** Whole-day message counts and integrity checks; trading activity from 09:30 to 10:00, used to
rank symbols; and the full analysis on a *pilot* of 20 other symbols (ranks 101 to 120) on both days. The pilot
set the jump definition and suggested H2, so H2 is a prediction informed by data, not a blind guess. Pilot symbols are not in the study.

## Question

Shockbook assumes public news arrives, everyone sees it at once, and a market maker who is slower than the snipers loses the jump
minus the half spread on every resting share. In real order flow: **when a price suddenly jumps, how much do the
resting orders in its way lose, and how much of that could a faster reaction have avoided?**

## Data

Nasdaq TotalView-ITCH 5.0 sample files: 2019-12-30 (full day) and 2025-11-28 (day after Thanksgiving, closes at 13:00).
Only Nasdaq's own displayed book is visible. Other exchanges, hidden orders and the owners of orders are not.

## Symbols

On each day separately: real (not test) securities classified as common stock, last trade before 10:00 at $5 or more, ranked by dollars
executed against displayed orders from 09:30 to 10:00. Ranks 1 to 100 are the study. The study window starts at 10:00, after the
ranking period: 10:00 to 15:45, or 10:00 to 12:45 on the half day.

## Definitions

- **Jump.** The mid price moves by at least `max($0.02, 1 x average spread)` within 10 ms. The average spread is time-weighted over
  09:45 to 10:00. Direction is the direction of the move. After a jump, no new one is accepted until 1 second (plus the 10 ms window) after its trigger.
- **Trigger.** The message at which that threshold is reached. It is known at that moment, with no hindsight.
- **Onset.** The first message inside the 10 ms that moved the mid away from its starting point. That this would become a jump is
  known only later, so a loss measured from the onset is *conditional on a jump having happened*, as in Shockbook.
- **Threatened orders.** Displayed orders on the side the price moves into (sells if it rises) that were already resting, and not
  replaced, at the clock (onset or trigger).
- **Settled value V.** The mid 1 second after the clock. An outcome; it never affects detection.
- **Loss.** For each threatened share executed: `(V - execution price) x direction`. Positive means its owner lost.
- **Loss by latency L.** Losses on executions up to L after the clock: what an owner who cancels L after the clock still suffers. Executions at
  or before the clock's own nanosecond timestamp (back to 10 ms before it) count as L = 0: a reaction to the
  price move cannot avoid them. The part strictly before the onset is also reported on its own, because those trades were visible too.
- **Placebo.** For each jump, a random moment in the same symbol and five-minute block, more than a second away from every jump.
- **Market clock.** The trigger times of jumps in SPY, applied to every study symbol. A public signal from outside the symbol's own book.

## Hypotheses

| | Claim | Statistic, tested against zero, one-sided |
|---|---|---|
| H1 | Threatened orders lose more than the rebate they earn | loss per executed share within 1 s of the onset, minus $0.0029 |
| H2 | Most of the loss comes too early for any reaction to the price move | share of the 1 s loss already suffered at L = 0, minus 0.5 |
| H3 | Reacting in 50 us instead of 1 ms saves money | loss per jump between 50 us and 1 ms after the onset |
| H4 | Orders still resting when the jump becomes visible keep losing | loss per jump from the trigger to 1 s after it |
| H5 | A jump in SPY warns of losses in single stocks | loss per symbol and SPY jump in the 10 ms after the SPY trigger |

H1 is partly mechanical: selecting moments when the price jumped guarantees that the orders in the way traded at bad prices. It is
here to measure the size. The placebo shows what the same calculation gives at ordinary moments.

## Inference

- **Resampling.** Jumps cluster in time and across symbols, so whole five-minute blocks of the day are resampled with replacement, all symbols
  together (69 blocks on the full day, 33 on the half day), 10,000 times. Intervals are 95% percentile intervals.
- **Two days.** A claim must hold on both, so its p-value is the larger of the two.
- **Several claims.** Holm correction over the five. "Supported" means a corrected p below 0.05. Anything else is reported as not supported.

## Robustness checks, all to be reported whatever they show

Threshold of 1.5 and 2 average spreads; 50 ms window; V at 100 ms and 10 s; 15-minute blocks; resampling symbols instead of time; each
symbol weighted equally; and the five symbols with the largest losses removed.

## Known limits

Two days, one a quiet holiday-week session and one a half day, cannot describe Nasdaq in general. Cancelling one order would change what others do; this
analysis holds everyone else's behaviour fixed. Rebates and fees differ by member.

---

# Part 2: the passive market maker

Committed before the backtest was run on any study symbol. Seen beforehand: the results of Part 1, and the same backtest on the 20 pilot
symbols, where most settings lost money. **No setting was changed after the pilot.**

**Setup.** All 100 study symbols, same windows. Quotes of 100 shares, at most 500 shares long or short. Two strategies: *join* (always quote at the best
bid and ask) and *Avellaneda-Stoikov* with a rolling 60-second horizon. Its inputs come from 09:45 to 10:00 in the same symbol: `sigma^2` from
one-second mid changes, `k` = 1 / average distance of executions from the mid, and `gamma` such that a full position moves the quotes by
one average spread. Three fill models (optimistic, queue, pessimistic) and four latencies (10 us, 100 us, 1 ms, 10 ms). Fees: the
standard rebate for a firm without volume tiers, $0.0018 per share, or $0.0013 for Nasdaq-listed stocks, and a $0.0030 fee to close the position at the end.

| | Claim (queue model) | Statistic, tested against zero, one-sided |
|---|---|---|
| B1 | Joining makes money at 100 us latency | profit per share traded, after fees |
| B2 | Avellaneda-Stoikov makes money at 100 us latency | the same |
| B3 | Speed helps the joiner | total profit at 10 us minus total profit at 10 ms |
| B4 | Speed helps Avellaneda-Stoikov | the same |

Same inference as Part 1: five-minute blocks resampled across all symbols together, the worse of the two days, Holm over the four. The other fill
models and the highest rebate tier ($0.0029) are reported beside them, not tested.
