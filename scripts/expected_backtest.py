#!/usr/bin/env python3
"""expected_backtest.py SAVED.json RUN.csv...: compare backtests of the invented feed with saved results, to the cent.

The unit tests check each rule on a few messages. This catches a change in how the rules work together. After a change that is
meant to alter results, look at the difference first, then save the new ones with UPDATE=1.
"""
import csv
import json
import os
import sys

COLUMNS = ("rebate", "trades", "shares", "pnl", "edge", "rebates", "closing_cost", "max_position", "messages", "rejected")
saved, runs = sys.argv[1], sys.argv[2:]
found = {}
for i, path in enumerate(runs, 1):
    with open(path) as f:
        for r in csv.DictReader(f):
            found[f"{i} {r['symbol']} {r['strategy']} {r['fill']} {r['latency_us']}"] = [round(float(r[c]), 4) for c in COLUMNS]
if os.environ.get("UPDATE"):
    with open(saved, "w", newline="\n") as f:
        f.write("{\n" + ",\n".join(f"{json.dumps(k)}: {json.dumps(v)}" for k, v in found.items()) + "\n}\n")
    sys.exit()
with open(saved) as f:
    want = json.load(f)
if want.keys() != found.keys():
    sys.exit(f"different runs: {sorted(want.keys() ^ found.keys())[:5]}")
wrong = [(k, c, a, b) for k in want for c, a, b in zip(COLUMNS, want[k], found[k]) if abs(a - b) > 0.006]
for w in wrong[:10]:
    print("%s, %s: saved %s, now %s" % w, file=sys.stderr)
print(f"backtest: {len(found)} runs equal to the saved results" if not wrong else f"{len(wrong)} values differ")
sys.exit(bool(wrong))
