#!/usr/bin/env python3
"""analyze_backtest.py OUT.json DAY=PREFIX...   (reads PREFIX.csv and PREFIX_equity.csv from tools/backtest)

Profit is resampled in five-minute blocks: each block's profit is the change in marked-to-mid equity, summed over symbols.
"""
import json
import sys

import numpy as np
import pandas as pd

from analyze_jumps import REBATE, block_weights, holm, summary

DRAWS = 10_000
KEY = ["strategy", "fill", "latency_us"]


def day_result(prefix):
    rows = pd.read_csv(f"{prefix}.csv")
    equity = pd.read_csv(f"{prefix}_equity.csv")
    n_marks = equity.groupby(["symbol"] + KEY)["mark"].max().unique()
    assert len(n_marks) == 1, "every run must have the same five-minute marks"
    totals = equity.groupby(KEY + ["mark"])["equity"].sum().unstack("mark").sort_index(axis=1)
    # The final value differs from the last mark only by the cost of closing: count it in the last block.
    marks = totals.to_numpy()
    marks = np.delete(marks, -2, axis=1)
    profit = pd.DataFrame(np.diff(marks, prepend=0.0, axis=1), index=totals.index)
    w = block_weights(profit.shape[1], 1, DRAWS)

    table = []
    for key, g in rows.groupby(KEY):
        shares, pnl = g["shares"].sum(), g["pnl"].sum()
        assert abs(pnl - profit.loc[key].sum()) < 0.01 * len(g)
        draws = w @ profit.loc[key].to_numpy()
        table.append(dict(zip(KEY, (key[0], key[1], int(key[2])))) | {
            "symbols": int(len(g)), "symbols_profitable": int((g["pnl"] > 0).sum()), "trades": int(g["trades"].sum()), "shares": float(shares),
            "pnl": float(pnl), "pnl_low": float(np.percentile(draws, 2.5)), "pnl_high": float(np.percentile(draws, 97.5)),
            "cents_per_share": float(100 * pnl / shares),
            "edge_cents": float(100 * g["edge"].sum() / shares), "rebate_cents": float(100 * g["rebates"].sum() / shares),
            "closing_cents": float(100 * g["closing_cost"].sum() / shares), "after_1s_cents": float(100 * g["after_1s"].sum() / g["after_shares"].sum()),
            "pnl_top_rebate": float(pnl + ((REBATE - g["rebate"]) * g["shares"]).sum()),
            "messages": int(g["messages"].sum()), "rejected": int(g["rejected"].sum()), "max_position": int(g["max_position"].max()),
        })
    shares = rows.groupby(KEY)["shares"].sum()
    tests = {}
    for name, strategy in (("B1", "join"), ("B2", "avellaneda-stoikov")):
        key = (strategy, "queue", 100)
        tests[f"{name}_{strategy}_dollars_per_share"] = summary(profit.loc[key].sum() / shares[key], w @ profit.loc[key].to_numpy() / shares[key])
    for name, strategy in (("B3", "join"), ("B4", "avellaneda-stoikov")):
        d = (profit.loc[(strategy, "queue", 10)] - profit.loc[(strategy, "queue", 10_000)]).to_numpy()
        tests[f"{name}_{strategy}_10us_minus_10ms"] = summary(d.sum(), w @ d)
    return {"table": table, "tests": tests, "blocks": int(profit.shape[1]), "symbols": int(rows["symbol"].nunique())}


def main():
    days = dict(a.split("=", 1) for a in sys.argv[2:])
    result = {"days": {d: day_result(p) for d, p in days.items()}}
    worst = {h: max(r["tests"][h]["p"] for r in result["days"].values()) for h in next(iter(result["days"].values()))["tests"]}
    result |= {"worst_day_p": worst, "holm_p": holm(worst)}
    json.dump(result, open(sys.argv[1], "w"), indent=1)


if __name__ == "__main__":
    main()
