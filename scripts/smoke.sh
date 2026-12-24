#!/usr/bin/env bash
# smoke.sh BUILD_DIR: run every tool end to end on an invented exchange feed and compare the book with the Python reference.
# No Nasdaq data. This is what CI runs after the unit tests; it takes a few seconds.
set -euo pipefail
build=$(cd "$1" && pwd)
here=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
fail() { echo "FAILED: $*" >&2; exit 1; }

symbols=(DEMO ALFA BETA SPY)
for seed in 1 2; do
  mkdir -p "$seed/sym"
  "$build/synth" "$seed/all.itch" 60 "$seed" "${symbols[@]}"
  "$build/check" "$seed/all.itch" "$seed/symbols.csv" > "$seed/check.json"
  "$build/split" "$seed/all.itch" "$seed/sym" "${symbols[@]}" 2> /dev/null
done
gzip -k 1/all.itch

# A file that was cut short must stop every tool, whether it is cut inside the gzip stream or cleanly between two messages.
head -c 1000000 1/all.itch.gz > cut.gz
python3 - 1/all.itch cut.itch <<'P'
import sys
d, at, last = open(sys.argv[1], "rb").read(), 0, 0
while at < len(d) // 2: at += 2 + int.from_bytes(d[at:at + 2], "big")
open(sys.argv[2], "wb").write(d[:at])
P
mkdir cut
for f in cut.gz cut.itch; do
  ! "$build/check" $f cut/s.csv > /dev/null 2>&1 || fail "check accepted $f"
  ! "$build/count" $f > /dev/null 2>&1 || fail "count accepted $f"
  ! "$build/split" $f cut DEMO > /dev/null 2>&1 || fail "split accepted $f"
  ! "$build/snapshot" $f 60 DEMO > /dev/null 2>&1 || fail "snapshot accepted $f"
done
code=0
timeout 20 "$build/bench" cut.gz 420 1 > /dev/null 2>&1 || code=$?
[[ $code == 1 ]] || fail "bench on a file that is too small: exit $code, expected an error"  # 124 would mean it hung
echo "cut files are refused: ok"

python3 - 1/check.json 2/check.json <<'P' || fail "integrity checks"
import json, sys
for path in sys.argv[1:]:
    r = json.load(open(path))
    bad = {k: v for k, v in r.items() if (k.startswith("error_") or k in ("unknown_type", "bad_length", "truncated", "orders_left_at_end", "crossed_or_locked_spells")) and v != 0}
    assert not bad and not r["unexplained_spells"] and r["messages"] > 100_000, (bad, r["messages"])
P
echo "integrity: ok"

# The reference book was written separately in Python. Every level, queue and best-price change must match, for each
# symbol, read from the per-symbol file by one side and from the whole gzipped feed by the other.
compare() {
  "$build/snapshot" "1/sym/$1.itch" 60 "$1" > "cpp_$1.txt" 2> /dev/null
  python3 "$here/scripts/reference.py" 1/all.itch.gz 60 "$1" > "python_$1.txt"
  [[ $(wc -l < "cpp_$1.txt") -gt 500 ]] || { echo "$1: almost no output to compare"; return 1; }
  cmp "cpp_$1.txt" "python_$1.txt" && echo "$1: $(wc -l < "cpp_$1.txt") lines equal to the reference"
}
jobs=()
for s in "${symbols[@]}"; do compare "$s" & jobs+=($!); done
for j in "${jobs[@]}"; do wait "$j" || fail "a book differs from the reference"; done

for seed in 1 2; do
  "$build/jumps" "$seed/sym" "$seed/main.csv" 600 625 1 10 2 DEMO ALFA BETA > /dev/null
  "$build/backtest" "$seed/sym" "$seed/bt.csv" "$seed/bt_equity.csv" 600 625 2 DEMO ALFA BETA > /dev/null
done
python3 "$here/scripts/expected_backtest.py" "$here/tests/expected_backtest.json" 1/bt.csv 2/bt.csv || fail "the backtest differs from the saved results"
cd "$here/scripts"
python3 analyze_jumps.py "$work/jumps.json" a="$work/1" b="$work/2"
python3 analyze_backtest.py "$work/backtest.json" a="$work/1/bt" b="$work/2/bt"
python3 - "$work" <<'P' || fail "analysis"
import json, sys
j, b = (json.load(open(f"{sys.argv[1]}/{n}.json")) for n in ("jumps", "backtest"))
assert set(j["holm_p"]) and all(d["events"]["onset"] > 20 for d in j["days"].values())
assert all(len(d["table"]) == 24 for d in b["days"].values())
P
echo "analysis: ok"

"$build/viewer_export" "$work/1/sym/DEMO.itch" 36000 5 > "$work/replay.json"
python3 -c 'import json,sys; r = json.load(open(sys.argv[1])); assert len(r["frames"]) == 50 and r["synthetic"]' "$work/replay.json" || fail "viewer export"
echo "viewer export: ok"
