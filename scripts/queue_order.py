#!/usr/bin/env python3
"""queue_order.py OUT.json DAY=SYM_DIR=SYMBOLS.txt...

About one trade in 500 hits an order that is not first in its queue. This looks at the order that was skipped: how big it
was, and whether it traded or left within a millisecond. Reads every fifth study symbol (20 a day).
"""
import collections
import json
import multiprocessing
import struct
import sys

from reference import frames

MILLISECOND = 1_000_000
OPEN, CLOSE = int(9.5 * 3600e9), int(16 * 3600e9)


def study(path):
    count = collections.Counter()
    orders, queues = {}, {}  # ref -> [side, price, shares]; (side, price) -> {ref: None}, oldest first
    waiting = {}  # skipped order -> [(time it was skipped), ...], until its fate is known

    def add(ref, side, shares, price):
        orders[ref] = [side, price, shares]
        queues.setdefault((side, price), {})[ref] = None

    def remove(ref):
        side, price, _ = orders.pop(ref)
        del queues[side, price][ref]
        return side

    def settle(ref, kind, time):
        for skipped in waiting.pop(ref, ()):
            if time - skipped > MILLISECOND:
                count["neither within 1 ms"] += 1
            elif kind in b"EC":
                count["traded in the same nanosecond" if time == skipped else "traded within 1 ms"] += 1
            else:
                count["cancelled within 1 ms"] += 1

    with open(path, "rb") as f:
        for m in frames(f):
            kind, time = m[0:1], int.from_bytes(m[5:11], "big")
            if kind in b"AF":
                ref, side, shares, _, price = struct.unpack(">QcI8sI", m[11:36])
                add(ref, side, shares, price)
                continue
            if kind not in b"ECXDU":
                continue
            ref = int.from_bytes(m[11:19], "big")
            settle(ref, kind, time)
            if kind == b"D":
                remove(ref)
            elif kind == b"U":
                new, shares, price = struct.unpack(">QII", m[19:35])
                add(new, remove(ref), shares, price)
            else:
                shares = int.from_bytes(m[19:23], "big")
                order = orders[ref]
                if kind == b"E" and OPEN <= time < CLOSE:
                    count["trades"] += 1
                    front = next(iter(queues[order[0], order[1]]))
                    if front != ref:
                        count["skipped the front"] += 1
                        count["skipped order under 100 shares"] += orders[front][2] < 100
                        waiting.setdefault(front, []).append(time)
                order[2] -= shares
                if order[2] == 0:
                    remove(ref)
    count["neither within 1 ms"] += sum(map(len, waiting.values()))
    return count


def main():
    out = {}
    with multiprocessing.Pool(5) as pool:
        for arg in sys.argv[2:]:
            day, folder, names = arg.split("=")
            symbols = open(names).read().split()[4::5]
            total = sum(pool.imap_unordered(study, [f"{folder}/{s}.itch" for s in symbols]), collections.Counter())
            fates = sum(v for k, v in total.items() if "1 ms" in k or "nanosecond" in k)
            assert fates == total["skipped the front"]
            out[day] = {"symbols": len(symbols)} | dict(sorted(total.items()))
    with open(sys.argv[1], "w") as f:
        json.dump(out, f, indent=1)


if __name__ == "__main__":
    main()
