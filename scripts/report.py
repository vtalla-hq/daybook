#!/usr/bin/env python3
"""report.py: put the saved results into the documents.

templates/*.md become the documents in the root folder: {{name}} is replaced by a number or a table from results/*.json.
The paper reads the same numbers from paper/numbers.tex and its tables from paper/table_*.tex. An unknown name is an error.
Needs only the standard library.
"""
import json
import os
import re
import sys
from statistics import median

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
DAYS = {"a": "2019-12-30", "b": "2025-11-28"}


def load(name):
    with open(f"{ROOT}/results/{name}.json") as f:
        return json.load(f)


def money(v, digits=2):
    return ("−" if v < 0 else "") + f"${abs(v):,.{digits}f}"


def signed(v, digits=2):
    return ("−" if v < 0 else "") + f"{abs(v):,.{digits}f}"


def p_text(p):
    return "< 0.001" if p < 0.001 else f"{p:.3f}" if p < 0.1 else f"{p:.2f}"


HYPOTHESES = [  # key, claim, how to show the estimate
    ("H1_net_loss_per_share", "Orders in the way lose more than the 0.29¢ rebate", lambda t: [signed(100 * t[k]) + "¢" for k in ("estimate", "low", "high")]),
    ("H2_share_at_onset_minus_half", "Over half of the loss comes before a reaction to the price is possible", lambda t: [f"{100 * t[k] + 50:.0f}%" for k in ("estimate", "low", "high")]),
    ("H3_50us_vs_1ms_per_jump", "Reacting in 50 µs instead of 1 ms saves money", lambda t: [money(t[k]) for k in ("estimate", "low", "high")]),
    ("H4_after_trigger_per_jump", "Orders still there once the jump is visible keep losing", lambda t: [money(t[k]) for k in ("estimate", "low", "high")]),
    ("H5_after_spy_10ms", "A jump in SPY warns of losses in single stocks", lambda t: [money(t[k], 3) for k in ("estimate", "low", "high")]),
]
STRATEGIES = {"join": "Join the best price", "avellaneda-stoikov": "Avellaneda-Stoikov"}
FILLS = ("optimistic", "queue", "pessimistic")


def markdown(header, rows):
    lines = ["| " + " | ".join(r) + " |" for r in [header, ["---"] * len(header), *rows]]
    return "\n".join(lines)


def latex(header, rows, columns):
    esc = lambda s: (s.replace("&", r"\&").replace("%", r"\%").replace("$", r"\$").replace("−", "$-$").replace("¢", r"\textcent{}")
                     .replace("µ", r"\textmu{}").replace("< 0", "$<$ 0").replace("**", ""))
    body = [" & ".join(map(esc, r)) + r" \\" for r in rows]
    return "\n".join([rf"\begin{{tabular}}{{{columns}}}", r"\toprule", " & ".join(map(esc, header)) + r" \\", r"\midrule", *body, r"\bottomrule", r"\end{tabular}", ""])


def collect():
    n, tables = {}, {}
    jumps, back, bench, full = load("jumps"), load("backtest"), load("bench"), load("full_day")
    queue, reference = load("queue_order"), load("reference")
    lat = [float(x) for x in jumps["latency_us"]]
    at = lambda us: lat.index(us)

    total_messages = 0
    for d, day in DAYS.items():
        c = load(f"check_{day}")
        total_messages += c["messages"]
        errors = sum(v for k, v in c.items() if k.startswith("error_")) + c["unknown_type"] + c["bad_length"] + c["truncated"]
        n |= {f"messages_{d}": f"{c['messages']:,}", f"messages_m_{d}": f"{c['messages'] / 1e6:.0f}", f"gb_{d}": f"{c['bytes'] / 1e9:.1f}",
              f"symbols_{d}": f"{c['symbols']:,}", f"errors_{d}": str(errors), f"left_{d}": str(c["orders_left_at_end"]),
              f"peak_m_{d}": f"{c['peak_live_orders'] / 1e6:.1f}", f"spells_{d}": str(c["crossed_or_locked_spells"]),
              f"spells_test_{d}": str(c["spells_in_test_symbols"]), f"spells_halt_{d}": str(c["spells_between_resume_and_reopening_cross"]),
              f"spells_unexplained_{d}": str(len(c["unexplained_spells"])), f"longest_ms_{d}": f"{c['longest_spell_ns'] / 1e6:.1f}",
              
              f"at_best_{d}": ("all" if c["executions_continuous"] == c["executions_at_best_price"] else f"all but {c['executions_continuous'] - c['executions_at_best_price']:,} of the") + f" {c['executions_continuous']:,}",
              f"front_{d}": f"{100 * c['executions_at_front_of_best_queue'] / c['executions_continuous']:.1f}%",
              f"index_gb_{d}": f"{c['index_bytes'] / 1e9:.1f}", f"check_s_{d}": f"{c['seconds']:.0f}",
              f"check_mps_{d}": f"{c['messages'] / c['seconds'] / 1e6:.1f}"}

        j = jumps["days"][day]
        on, tr, pl, sh = j["curves"]["onset"]["loss_per_event"], j["curves"]["trigger"], j["curves"]["placebo"]["loss_per_event"], j["share_of_loss_by_latency"]["estimate"]
        t = j["tests"]
        n |= {f"jumps_{d}": f"{j['events']['onset']:,}", f"jump_symbols_{d}": str(j["symbols"]), f"blocks_{d}": str(j["blocks"]),
              f"spy_{d}": f"{j['events']['market'] // 100}",
              f"loss_share_{d}": f"{100 * j['jump']['loss_per_share_1s']:.2f}", f"loss_jump_{d}": money(on[-1]), f"loss_onset_{d}": money(on[0]),
              f"traded_first_{d}": f"{100 * j['jump']['share_with_a_trade_by_onset']:.0f}%", f"at_onset_{d}": f"{100 * sh[0]:.0f}%", f"before_onset_{d}": f"{100 * j['jump']['share_of_loss_before_onset']:.0f}%",
              f"saved_{d}": money(on[at(1000)] - on[at(50)]), f"saved_share_{d}": f"{100 * (sh[at(1000)] - sh[at(50)]):.0f}%",
              f"h5_{d}": money(t["H5_after_spy_10ms"]["estimate"], 3), f"placebo_{d}": money(pl[-1]), f"to_trigger_ms_{d}": f"{j['jump']['median_onset_to_trigger_us'] / 1e3:.1f}",
              f"jump_cents_{d}": f"{100 * j['jump']['median_size']:.1f}", f"half_spread_cents_{d}": f"{100 * j['jump']['median_half_spread']:.1f}",
              f"exec_1ms_{d}": f"{100 * j['race']['onset']['executed'][at(1000)]:.0f}%", f"cancel_1ms_{d}": f"{100 * j['race']['onset']['cancelled'][at(1000)]:.0f}%",
              f"exec_0_{d}": f"{100 * j['race']['onset']['executed'][0]:.0f}%", f"cancel_50us_{d}": f"{100 * j['race']['onset']['cancelled'][at(50)]:.0f}%",
              f"h2_low_{d}": f"{100 * t['H2_share_at_onset_minus_half']['low'] + 50:.0f}%", f"h2_high_{d}": f"{100 * t['H2_share_at_onset_minus_half']['high'] + 50:.0f}%"}

        q = queue[day]
        n |= {f"same_ns_{d}": f"{100 * q['traded in the same nanosecond'] / q['skipped the front']:.0f}%", "queue_stocks": str(q["symbols"])}

        table = {(r["strategy"], r["fill"], r["latency_us"]): r for r in back["days"][day]["table"]}
        for s, key in (("join", "join"), ("as", "avellaneda-stoikov")):
            q = table[key, "queue", 100]
            n |= {f"{s}_loss_{d}": money(-q["pnl"], 0), f"{s}_cents_{d}": signed(q["cents_per_share"]) + "¢", f"{s}_edge_{d}": signed(q["edge_cents"]) + "¢",
                  f"{s}_after_{d}": signed(-q["after_1s_cents"]) + "¢", f"{s}_rebate_{d}": signed(q["rebate_cents"]) + "¢",
                  f"{s}_winners_{d}": str(q["symbols_profitable"]), f"{s}_faster_{d}": money(table[key, "queue", 10]["pnl"] - table[key, "queue", 10_000]["pnl"], 0)}
        n[f"max_position_{d}"] = f"{max(r['max_position'] for r in table.values()):,}"
    # Claims in words that must stay true if the results change.
    runs = [r for x in back["days"].values() for r in x["table"]]
    assert all(r["pnl"] < 0 and r["pnl_top_rebate"] < 0 for r in runs), "the text says every run lost money, even at the top rebate"
    assert all(len(x["table"]) == 24 for x in back["days"].values())
    n["reference_days"] = str(len(reference))
    n["reference_changes"] = f"{sum(r['best_price_changes'] for r in reference) / 1e6:.1f} million"
    n["runs"] = str(len(runs))
    n["best_top_rebate"] = money(max(r["pnl_top_rebate"] for r in runs), 0)
    n["max_position"] = f"{max(r['max_position'] for r in runs):,}"
    n["messages_m"] = f"{total_messages / 1e6:.0f}"

    supported = {h: p < 0.05 for h, p in jumps["holm_p"].items()} | {h: p < 0.05 for h, p in back["holm_p"].items()}
    expected = {"H1": True, "H2": False, "H3": True, "H4": False, "H5": True, "B1": False, "B2": False, "B3": True, "B4": True}
    assert {h[:2]: v for h, v in supported.items()} == expected, "the text describes which claims were supported"
    n["word_unsupported"] = ["none", "one", "two", "three", "four", "five", "six"][list(supported.values()).count(False)]
    n |= {f"p_{h[:2].lower()}": p_text(p) for h, p in (jumps["holm_p"] | back["holm_p"]).items()}

    def interval(show, t):
        e, lo, hi = show(t)
        return f"{e} [{lo}, {hi}]"

    rows = []
    for h, claim, show in HYPOTHESES:
        rows.append([h[:2], claim, *(interval(show, jumps["days"][d]["tests"][h]) for d in DAYS.values()), p_text(jumps["holm_p"][h]),
                     "**yes**" if supported[h] else "no"])
    tables["hypotheses"] = (["", "Claim", "30 Dec 2019", "28 Nov 2025", "p (Holm)", "Supported"], rows, r"lp{4.5cm}>{\raggedright}p{3.5cm}>{\raggedright}p{3.1cm}ll")

    rows = []
    for check in jumps["days"][DAYS["a"]]["robustness"]:
        cells = []
        for h, _, show in HYPOTHESES:
            ts = [jumps["days"][d]["robustness"][check][h] for d in DAYS.values()]
            star = "*" if max(t["p"] for t in ts) < 0.05 else ""
            cells.append(" / ".join(show(t)[0] for t in ts) + star)
        rows.append([check[0].upper() + check[1:], *cells])
    tables["robustness"] = (["Change", "H1", "H2", "H3", "H4", "H5"], rows, "llllll")

    rows = []
    for s, name in STRATEGIES.items():
        for us in (10, 100, 1000, 10_000):
            row = [name, f"{us} µs" if us < 1000 else f"{us // 1000} ms"]
            for day in DAYS.values():
                t = {r["fill"]: r for r in back["days"][day]["table"] if r["strategy"] == s and r["latency_us"] == us}
                row += [signed(t[f]["pnl"] / 1e3, 0) for f in FILLS]
            rows.append(row)
    tables["backtest"] = (["Strategy", "Latency", "2019 optimistic", "queue", "pessimistic", "2025 optimistic", "queue", "pessimistic"], rows, "llrrrrrr")

    stages = {s["name"]: s for s in bench["stages"]}
    for key, name in (("parse", "parse only"), ("std", "hash map + tree"), ("link", "hash map + tree, orders linked to levels"), ("flat", "flat hash + sorted array"), ("best", "paged array + sorted array")):
        s = stages[name]
        n |= {f"{key}_mps": f"{s['mps']:.0f}" if s["mps"] > 20 else f"{s['mps']:.1f}", f"{key}_p50": f"{s['p50']:.0f}", f"{key}_p99": f"{s['p99']:,.0f}", f"{key}_p999": f"{s['p999']:,.0f}"}
    n |= {"speedup_plain": f"{stages['paged array + sorted array']['mps'] / stages['hash map + tree']['mps']:.1f}", "inflate": f"{bench['inflate_mb_per_s']:.0f}",
          "inflate_s_a": f"{load('check_' + DAYS['a'])['bytes'] / 1e6 / bench['inflate_mb_per_s']:.0f}",
          "bench_m": f"{bench['timed_messages'] / 1e6:.1f}", "timer_ns": f"{bench['timer_overhead_ns_p50']:.0f}", "reps": str(bench["reps"]),
          "bench_until": f"{int(bench['last_time_ns'] // 3.6e12):02d}:{int(bench['last_time_ns'] // 6e10) % 60:02d}"}
    assert max(stages.values(), key=lambda s: s["mps"] if s["name"] != "parse only" else 0)["name"] == "paged array + sorted array"
    # The same benchmark at other times of the day, kept to show how repeatable it is. The two early runs came before the textbook design was added.
    runs = [bench, load("bench_2"), load("bench_3")]
    early = [load("bench_early1"), load("bench_early2")]
    leads = [mps["paged array + sorted array"] / mps["hash map + tree, orders linked to levels"] for mps in ({s["name"]: s["mps"] for s in r["stages"]} for r in runs)]
    n |= {"speedup": f"{leads[0]:.1f}", "speedup_low": f"{min(leads):.1f}", "speedup_high": f"{max(leads):.1f}", "bench_runs": {5: "five"}[len(runs + early)], "lead_runs": {3: "three"}[len(runs)]}
    pairs = [(stages[s["name"]], s) for r in runs[1:] + early for s in r["stages"] if s["name"] != "parse only"]
    n["rerun_mps"] = f"{max(abs(b['mps'] / a['mps'] - 1) for a, b in pairs) * 100:.0f}%"
    n["rerun_tail"] = f"{max(max(a[k] / b[k], b[k] / a[k]) for a, b in pairs for k in ('p99', 'p999')):.1f}"
    rows = [[s["name"][0].upper() + s["name"][1:], f"{s['mps']:.1f}" if s["mps"] < 20 else f"{s['mps']:.0f}", f"{s['mps_min']:.1f}–{s['mps_max']:.1f}" if s["mps"] < 20 else f"{s['mps_min']:.0f}–{s['mps_max']:.0f}",
             *(f"{s[k]:,.0f}" if s["p50"] else "" for k in ("p50", "p99", "p999"))] for s in bench["stages"]]
    tables["bench"] = (["Stage", "Million messages/s", "Range", "p50 ns", "p99 ns", "p99.9 ns"], rows, "lrrrrr")
    rows = [[s["name"][0].upper() + s["name"][1:], f"{median(s['seconds']):.0f}", f"{min(s['seconds']):.0f}–{max(s['seconds']):.0f}",
             f"{s['messages'] / median(s['seconds']) / 1e6:.1f}", f"{s['index_bytes'] / 1e6:,.0f}"] for s in full]
    tables["full_day"] = (["Design", "Seconds, median", "Range", "Million messages/s", "Index memory, MB"], rows, "lrrrr")
    n["full_reps"] = str(len(full[0]["seconds"]))
    return n, tables


def main():
    n, tables = collect()
    text = n | {f"table_{k}": markdown(header, rows) for k, (header, rows, _) in tables.items()}
    missing = []

    def fill(m):
        if m[1] not in text:
            missing.append(m[1])
        return text.get(m[1], "?")

    for name in sorted(os.listdir(f"{ROOT}/templates")):
        with open(f"{ROOT}/templates/{name}", encoding="utf8") as f:
            body = re.sub(r"\{\{(\w+)\}\}", fill, f.read())
        with open(f"{ROOT}/{name}", "w", encoding="utf8", newline="\n") as f:
            f.write(f"<!-- Generated by scripts/report.py from templates/{name}. Edit that file, not this one. -->\n" + body)
    if missing:
        sys.exit(f"unknown names: {sorted(set(missing))}")

    tex = lambda s: s.replace("%", r"\%").replace("$", r"\$").replace("−", "$-$").replace("¢", r"\textcent{}").replace("< 0", "$<$ 0")
    with open(f"{ROOT}/paper/numbers.tex", "w", encoding="utf8", newline="\n") as f:
        f.write("% Generated by scripts/report.py\n")
        f.writelines(f"\\expandafter\\def\\csname num@{k}\\endcsname{{{tex(v)}}}\n" for k, v in sorted(n.items()))
    for k, (header, rows, columns) in tables.items():
        with open(f"{ROOT}/paper/table_{k}.tex", "w", encoding="utf8", newline="\n") as f:
            f.write(latex(header, rows, columns))


if __name__ == "__main__":
    main()
