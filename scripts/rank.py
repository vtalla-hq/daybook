#!/usr/bin/env python3
"""rank.py SYMBOLS.csv OUT_DIR DAY: choose the symbols for the study and the pilot (rule in HYPOTHESES.md, "Symbols").

Uses only what happened before 10:00, so the choice cannot depend on the period being studied.
"""
import csv
import sys

path, out, day = sys.argv[1:]
rows = [r for r in csv.DictReader(open(path)) if r["classification"] == "C" and r["authenticity"] == "P" and float(r["early_last"]) >= 5]
rows.sort(key=lambda r: -float(r["early_dollars"]))
names = [r["symbol"] for r in rows[:120]]
if len(names) < 120:
    sys.exit(f"only {len(names)} eligible symbols")
for group, chosen in (("study", names[:100]), ("pilot", names[100:])):
    with open(f"{out}/{group}_{day}.txt", "w", newline="\n") as f:
        f.write("\n".join(chosen) + "\n")
