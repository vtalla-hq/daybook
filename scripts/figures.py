#!/usr/bin/env python3
"""figures.py: draw every chart from results/*.json into figures/ (PNG for the README, PDF for the paper)."""
import json
import os

import matplotlib
import matplotlib.ticker

matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
INK, INK2, RULE = "#191919", "#666666", "#e4e4e4"
BLUE, ORANGE = "#257de0", "#f47230"
DAYS = {"2019-12-30": ("30 Dec 2019", BLUE), "2025-11-28": ("28 Nov 2025", ORANGE)}
plt.rcParams.update({
    "font.family": "DejaVu Sans", "font.size": 9, "text.color": INK, "axes.labelcolor": INK2, "xtick.color": INK2, "ytick.color": INK2,
    "axes.edgecolor": RULE, "axes.spines.top": False, "axes.spines.right": False, "axes.spines.left": False, "axes.grid": True,
    "axes.grid.axis": "y", "grid.color": RULE, "grid.linewidth": 0.8, "axes.axisbelow": True, "xtick.major.size": 0, "ytick.major.size": 0,
    "lines.linewidth": 2, "axes.titlesize": 10, "axes.titlelocation": "left", "legend.frameon": False, "pdf.fonttype": 42,
})


def load(name):
    with open(f"{ROOT}/results/{name}.json") as f:
        return json.load(f)


def save(fig, name):
    os.makedirs(f"{ROOT}/figures", exist_ok=True)
    # No timestamps, so rerunning on the same results gives the same files.
    fig.savefig(f"{ROOT}/figures/{name}.png", dpi=200, facecolor="white", metadata={"Software": None})
    fig.savefig(f"{ROOT}/figures/{name}.pdf", metadata={"CreationDate": None})
    plt.close(fig)


def us(v):
    return "0" if v == 0 else f"{v:g} µs" if v < 1e3 else f"{v / 1e3:g} ms" if v < 1e6 else f"{v / 1e6:g} s"


def loss_by_latency(r):
    """How much threatened orders have lost by the time their owner's cancel arrives."""
    fig, ax = plt.subplots(figsize=(6.6, 3.7), layout="constrained")
    lat = r["latency_us"]
    x = range(len(lat))
    for day, (label, colour) in DAYS.items():
        c = r["days"][day]["curves"]["onset"]
        ax.fill_between(x, c["low"], c["high"], color=colour, alpha=0.12, linewidth=0)
        ax.plot(x, c["loss_per_event"], color=colour, marker="o", markersize=5, markeredgecolor="white", label=label)
        ax.plot(x, r["days"][day]["curves"]["placebo"]["loss_per_event"], color=INK2, linewidth=1.2)
    ax.annotate("Random moments, both days", (len(lat) - 1, 0), xytext=(0, 5), textcoords="offset points", ha="right", color=INK2)
    ax.set_xticks([i for i, v in enumerate(lat) if v in (0, 10, 100, 1e3, 1e4, 1e5, 1e6)])
    ax.set_xticklabels([us(lat[i]) for i in ax.get_xticks()])
    ax.set_ylim(bottom=-0.6)
    ax.yaxis.set_major_locator(matplotlib.ticker.MultipleLocator(5))
    ax.yaxis.set_major_formatter("${x:g}")
    ax.set_xlabel("Time from the first move of the price until the cancel takes effect")
    ax.set_ylabel("Average loss per jump")
    ax.legend(loc="upper left")
    save(fig, "loss_by_latency")


def backtest(r):
    fig, axes = plt.subplots(1, 2, figsize=(6.6, 3.1), sharey=True, layout="constrained")
    names = {"join": ("Join the best price", BLUE), "avellaneda-stoikov": ("Avellaneda-Stoikov", ORANGE)}
    for ax, (day, (label, _)) in zip(axes, DAYS.items()):
        for shift, (strategy, (name, colour)) in zip((-0.05, 0.05), names.items()):
            rows = sorted((t for t in r["days"][day]["table"] if t["strategy"] == strategy and t["fill"] == "queue"), key=lambda t: t["latency_us"])
            y = [t["pnl"] / 1e3 for t in rows]
            err = [[(t["pnl"] - t["pnl_low"]) / 1e3 for t in rows], [(t["pnl_high"] - t["pnl"]) / 1e3 for t in rows]]
            ax.errorbar([i + shift for i in range(len(rows))], y, yerr=err, color=colour, marker="o", markersize=6, markeredgecolor="white", elinewidth=1.2, label=name)
            ax.set_xticks(range(len(rows)), [us(t["latency_us"]) for t in rows])
        ax.axhline(0, color=INK2, linewidth=1)
        ax.set_title(label)
        ax.set_xlabel("Latency")
        ax.yaxis.set_major_formatter(lambda v, _: f"−${-v:g}K" if v < 0 else f"${v:g}")
    axes[0].set_ylabel("Profit after fees, 100 stocks")
    axes[0].legend(loc="lower left", fontsize=8)
    save(fig, "backtest")


def bench(r):
    rows = [s for s in r["stages"] if s["name"] != "parse only"]
    fig, ax = plt.subplots(figsize=(6.6, 2.6), layout="constrained")
    ax.grid(False)
    ax.barh(range(len(rows)), [s["mps"] for s in rows], height=0.6, color=BLUE)
    for i, s in enumerate(rows):
        ax.plot([s["mps_min"], s["mps_max"]], [i, i], color=INK, linewidth=1.2)
        ax.text(s["mps_max"] + 0.12, i, f"{s['mps']:.1f}", va="center", color=INK)
    ax.set_yticks(range(len(rows)), [s["name"][0].upper() + s["name"][1:] for s in rows])
    ax.invert_yaxis()
    ax.set_xticks([])
    ax.spines["bottom"].set_visible(False)
    fig.suptitle(f"Million messages per second: median of {r['reps']} runs, thin line from slowest to fastest", x=0.01, ha="left", fontsize=9, color=INK2)
    save(fig, "bench")


if __name__ == "__main__":
    loss_by_latency(load("jumps"))
    backtest(load("backtest"))
    bench(load("bench"))
