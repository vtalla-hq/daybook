#!/usr/bin/env python3
"""reference.py FILE STEP_SECONDS SYMBOL...

A second order book, written from the specification without looking at the C++ one, and as plainly as possible: a dict of
orders and, for each price, a dict of the orders there in arrival order. It prints the same lines as tools/snapshot.cpp.
"""
import gzip
import struct
import sys

MASK = (1 << 64) - 1
FNV_START, FNV_PRIME = 0xCBF29CE484222325, 0x100000001B3


def fnv(h, v):
    for byte in v.to_bytes(8, "little"):
        h = ((h ^ byte) * FNV_PRIME) & MASK
    return h


class Book:
    def __init__(self, symbol):
        self.symbol = symbol
        self.orders = {}  # reference -> [side, price, shares]
        self.prices = {"B": {}, "S": {}}  # side -> price -> {reference: None}, oldest first
        self.last = (0, 0, 0, 0)
        self.changes = 0
        self.hash = FNV_START

    def add(self, ref, side, shares, price):
        assert ref not in self.orders and shares > 0
        self.orders[ref] = [side, price, shares]
        self.prices[side].setdefault(price, {})[ref] = None

    def remove(self, ref):
        side, price, _ = self.orders.pop(ref)
        queue = self.prices[side][price]
        del queue[ref]
        if not queue:
            del self.prices[side][price]
        return side

    def reduce(self, ref, shares):
        order = self.orders[ref]
        assert 0 < shares <= order[2]
        order[2] -= shares
        if order[2] == 0:
            self.remove(ref)

    def depth(self, side, price):
        return sum(self.orders[r][2] for r in self.prices[side][price])

    def note_best(self, time):
        now = []
        for side, pick in (("B", max), ("S", min)):
            if self.prices[side]:
                best = pick(self.prices[side])
                now += [best, self.depth(side, best)]
            else:
                now += [0, 0]
        if tuple(now) != self.last:
            self.last = tuple(now)
            self.changes += 1
            self.hash = fnv(self.hash, time)
            for v in now:
                self.hash = fnv(self.hash, v)

    def show(self, time):
        print(f"{self.symbol} {time} bbo {self.changes} {self.hash:016x}")
        for side in "BS":
            for price in sorted(self.prices[side], reverse=side == "B"):
                h = FNV_START
                for ref in self.prices[side][price]:
                    h = fnv(fnv(h, ref), self.orders[ref][2])
                print(f"{self.symbol} {time} {side} {price} {self.depth(side, price)} {len(self.prices[side][price])} {h:016x}")


def frames(f):
    """Yield each message, reading in chunks."""
    data, at = b"", 0
    while True:
        if len(data) - at < 70_000:
            data, at = data[at:] + f.read(1 << 22), 0
        if len(data) - at < 2:
            return
        size = data[at] << 8 | data[at + 1]
        if size == 0 or len(data) - at - 2 < size:
            return
        yield data[at + 2 : at + 2 + size]
        at += 2 + size


def main():
    path, step, wanted = sys.argv[1], int(sys.argv[2]) * 10**9, sys.argv[3:]
    opener = open
    if open(path, "rb").read(2) == b"\x1f\x8b":
        try:
            from isal import igzip  # same data, decompressed faster

            opener = igzip.open
        except ImportError:
            opener = gzip.open
    books, following = {}, step
    with opener(path, "rb") as f:
        for m in frames(f):
            time = int.from_bytes(m[5:11], "big")
            while time > following:
                for b in books.values():
                    b.show(following)
                following += step
            kind, locate = m[0:1], m[1:3]
            if kind == b"R":
                symbol = m[11:19].decode().rstrip()
                if symbol in wanted and locate not in books:
                    books[locate] = Book(symbol)
            if locate not in books or kind not in b"AFECXDU":
                continue
            b = books[locate]
            if kind in b"AF":
                ref, side, shares, _, price = struct.unpack(">QcI8sI", m[11:36])
                b.add(ref, side.decode(), shares, price)
            elif kind in b"ECX":
                b.reduce(*struct.unpack(">QI", m[11:23]))
            elif kind == b"D":
                b.remove(int.from_bytes(m[11:19], "big"))
            else:
                old, new, shares, price = struct.unpack(">QQII", m[11:35])
                b.add(new, b.remove(old), shares, price)
            b.note_best(time)
    for b in books.values():
        b.show(following)


if __name__ == "__main__":
    main()
