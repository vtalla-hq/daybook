#!/usr/bin/env python3
"""analyze_jumps.py OUT.json DAY=DIR...

Each DIR holds main.csv and, for the robustness checks, 1.5_spreads.csv, 2_spreads.csv and 50ms_window.csv.

Tests the hypotheses in HYPOTHESES.md on the rows written by tools/jumps. Every estimate is a ratio or mean over events;
uncertainty comes from resampling whole five-minute blocks of the day, all symbols together, because jumps in different
stocks at the same moment are not independent.
"""
import functools
import json
import os
import sys

import numpy as np
import pandas as pd

LATENCY_US = [0, 10, 20, 50, 100, 200, 500, 1e3, 2e3, 5e3, 1e4, 2e4, 5e4, 1e5, 2e5, 5e5, 1e6]
K = len(LATENCY_US)
AT = {f"{us:g}us": LATENCY_US.index(us) for us in (0, 10, 50, 100, 500, 1e3, 1e4, 1e6)}
REBATE = 0.0029  # credit for very high-volume members on 2019-12-30, dollars per share (see DESIGN.md, Fees)
BOOT = 10_000
BLOCK_NS = 5 * 60 * 10**9


class Sample:
    """Events of one kind on one day, as arrays of shape (events, latencies)."""

    def __init__(self, rows, horizon, block_ns, cluster, all_labels, equal_symbols):
        rows = rows[np.isfinite(rows[horizon]) & np.isfinite(rows["v1s"])].reset_index(drop=True)
        self.rows = rows
        get = lambda p: rows[[f"{p}{k}" for k in range(K)]].to_numpy(float)
        self.shares, notional = get("sh"), get("no")
        self.loss = rows["dir"].to_numpy(float)[:, None] * (rows[horizon].to_numpy(float)[:, None] * self.shares - notional)
        self.early = rows["dir"].to_numpy(float) * (rows[horizon].to_numpy(float) * rows["early_sh"].to_numpy(float) - rows["early_no"].to_numpy(float))
        self.executed, self.cancelled = get("ex"), get("ca")
        self.exposed = rows["exposed"].to_numpy(float)
        self.n = len(rows)
        if equal_symbols:  # every symbol gets the same total weight
            w = 1.0 / rows.groupby("symbol")["symbol"].transform("size").to_numpy(float)
            w *= self.n / w.sum()
            self.shares, self.loss = self.shares * w[:, None], self.loss * w[:, None]
        blocks = rows["clock"].to_numpy(np.int64) // block_ns
        if cluster == "symbol":
            blocks = np.searchsorted(all_labels, rows["symbol"].to_numpy(str))
            all_labels = np.arange(len(all_labels))
        self.all_labels = all_labels
        self.labels, self.block = np.unique(blocks, return_inverse=True)

    def by_block(self, x):
        """Sum the columns of x within each block."""
        x = x if x.ndim == 2 else x[:, None]
        out = np.zeros((len(self.labels), x.shape[1]))
        np.add.at(out, self.block, x)
        return out


@functools.lru_cache(maxsize=8)
def block_weights(n, seed, draws):
    """How often each of n blocks appears in each bootstrap draw. Floats, so the products below use BLAS."""
    return np.random.default_rng(seed).multinomial(n, np.full(n, 1 / n), size=draws).astype(float)


def resample(blocks, all_labels, labels, rng_seed, draws=BOOT):
    """Bootstrap sums. `all_labels` is every block of the day, so blocks without events are resampled too, and two samples
    drawn with the same seed use the same blocks (needed for differences between them)."""
    full = np.zeros((len(all_labels), blocks.shape[1]))
    full[np.searchsorted(all_labels, labels)] = blocks
    return block_weights(len(all_labels), rng_seed, draws) @ full


def summary(point, draws):
    draws = draws[np.isfinite(draws)]
    lo, hi = np.percentile(draws, [2.5, 97.5])
    # One-sided p for "greater than zero": how often the recentred bootstrap reaches the estimate.
    p = (1 + np.sum(draws - point >= point)) / (1 + len(draws))
    return {"estimate": float(point), "low": float(lo), "high": float(hi), "p": float(p)}


def analyse(rows, blocks_of_day, horizon="v1s", block_ns=BLOCK_NS, seed=1, cluster="time", equal_symbols=False):
    kinds = {k: Sample(g, horizon, block_ns, cluster, blocks_of_day, equal_symbols) for k, g in rows.groupby("kind")}
    out = {"events": {k: s.n for k, s in kinds.items()}, "symbols": int(rows.loc[rows.kind == "onset", "symbol"].nunique())}
    if not all(k in kinds and kinds[k].n > 0 for k in ("onset", "trigger", "placebo")):
        return out
    boot = lambda s, x: resample(s.by_block(x), s.all_labels, s.labels, seed)
    last, L = K - 1, AT
    est = {}
    curves = {}
    for name, s in kinds.items():
        loss, shares, count = boot(s, s.loss), boot(s, s.shares), boot(s, np.ones(s.n))[:, 0]
        mean = s.loss.mean(axis=0)
        draws = loss / count[:, None]
        band = np.nanpercentile(draws, [2.5, 97.5], axis=0)
        curves[name] = {"loss_per_event": mean.tolist(), "low": band[0].tolist(), "high": band[1].tolist(),
                        "shares_per_event": s.shares.mean(axis=0).tolist()}
        s.b_loss, s.b_shares, s.b_count = loss, shares, count
    on, tr, pl = kinds["onset"], kinds["trigger"], kinds["placebo"]
    tot = lambda s, k: s.loss[:, k].sum()

    est["H1_net_loss_per_share"] = summary(tot(on, last) / on.shares[:, last].sum() - REBATE, on.b_loss[:, last] / on.b_shares[:, last] - REBATE)
    a, b = L["50us"], L["1000us"]
    est["H2_share_at_onset_minus_half"] = summary(tot(on, 0) / tot(on, last) - 0.5, on.b_loss[:, 0] / on.b_loss[:, last] - 0.5)
    a, b = L["50us"], L["1000us"]
    est["H3_50us_vs_1ms_per_jump"] = summary((tot(on, b) - tot(on, a)) / on.n, (on.b_loss[:, b] - on.b_loss[:, a]) / on.b_count)
    est["H4_after_trigger_per_jump"] = summary((tot(tr, last) - tot(tr, 0)) / tr.n, (tr.b_loss[:, last] - tr.b_loss[:, 0]) / tr.b_count)
    if "market" in kinds:
        mk = kinds["market"]
        k = L["10000us"]
        est["H5_after_spy_10ms"] = summary((tot(mk, k) - tot(mk, 0)) / mk.n, (mk.b_loss[:, k] - mk.b_loss[:, 0]) / mk.b_count)
    out["tests"] = est

    # Descriptive: how much of the one-second loss has already happened by each latency, and who wins the race.
    share = on.b_loss / on.b_loss[:, [last]]
    band = np.nanpercentile(share, [2.5, 97.5], axis=0)
    out["share_of_loss_by_latency"] = {"estimate": (on.loss.sum(0) / tot(on, last)).tolist(), "low": band[0].tolist(), "high": band[1].tolist()}
    out["race"] = {k: {"exposed_shares_per_event": float(s.exposed.mean()), "executed": (s.executed.sum(0) / s.exposed.sum()).tolist(),
                       "cancelled": (s.cancelled.sum(0) / s.exposed.sum()).tolist()} for k, s in (("onset", on), ("trigger", tr))}
    r = on.rows
    out["jump"] = {"median_size": float(r["jump"].median()), "median_half_spread": float(r["half_spread"].median()),
                   "median_onset_to_trigger_us": float(r["onset_to_trigger"].median() / 1e3),
                   "loss_per_share_1s": float(tot(on, last) / on.shares[:, last].sum()),
                   "share_of_loss_before_onset": float(on.early.sum() / tot(on, last)),
                   "share_with_a_trade_by_onset": float((on.shares[:, 0] > 0).mean()),
                   "shares_per_event": float(on.shares[:, last].mean()),
                   "loss_bps_of_traded_notional": float(1e4 * tot(on, last) / (on.shares[:, last] * r["mid"].to_numpy()).sum())}
    out["curves"] = curves
    return out


def holm(p_values):
    order = sorted(p_values, key=p_values.get)
    out, worst = {}, 0.0
    for i, name in enumerate(order):
        worst = max(worst, min(1.0, (len(order) - i) * p_values[name]))
        out[name] = worst
    return out


def day_blocks(rows, block_ns=BLOCK_NS):
    b = rows["clock"].to_numpy(np.int64) // block_ns
    return np.arange(b.min(), b.max() + 1)


def robustness(rows, alternative_files):
    """The checks promised in HYPOTHESES.md. Returns {check: tests}."""
    out = {}
    tests = lambda r, **kw: analyse(r, day_blocks(r, kw.get("block_ns", BLOCK_NS)), **kw).get("tests")
    out["V at 100 ms"] = tests(rows, horizon="v100ms")
    out["V at 10 s"] = tests(rows, horizon="v10s")
    out["15-minute blocks"] = tests(rows, block_ns=3 * BLOCK_NS)
    out["resample symbols"] = analyse(rows, np.unique(rows["symbol"].to_numpy(str)), cluster="symbol")["tests"]
    out["equal weight per symbol"] = tests(rows, equal_symbols=True)
    onset = rows[rows.kind == "onset"]
    loss = onset["dir"] * (onset["v1s"] * onset[f"sh{K - 1}"] - onset[f"no{K - 1}"])
    top = loss.groupby(onset["symbol"]).sum().nlargest(5).index
    if rows["symbol"].nunique() > len(top):
        out["without the 5 largest symbols"] = tests(rows[~rows["symbol"].isin(top)])
    for name, path in alternative_files.items():
        out[name] = tests(pd.read_csv(path))
    return out


def main():
    np.seterr(invalid="ignore", divide="ignore")  # a resample may draw no events; summary() drops those
    days = dict(a.split("=", 1) for a in sys.argv[2:])
    result = {"latency_us": LATENCY_US, "rebate": REBATE, "bootstrap_draws": BOOT, "days": {}}
    for day, path in days.items():
        rows = pd.read_csv(f"{path}/main.csv")
        result["days"][day] = analyse(rows, day_blocks(rows))
        result["days"][day]["blocks"] = len(day_blocks(rows))
        other = {n.replace("_", " "): f"{path}/{n}.csv" for n in ("1.5_spreads", "2_spreads", "50ms_window")}
        result["days"][day]["robustness"] = robustness(rows, {n: f for n, f in other.items() if os.path.exists(f)})
    tested = [d["tests"] for d in result["days"].values() if "tests" in d]
    if len(tested) == len(days):
        # A claim must hold on every day: take its worst p-value, then correct for having several claims.
        worst = {h: max(t[h]["p"] for t in tested) for h in tested[0]}
        result["worst_day_p"] = worst
        result["holm_p"] = holm(worst)
    json.dump(result, open(sys.argv[1], "w"), indent=1)


if __name__ == "__main__":
    main()
