#!/usr/bin/env bash
# reproduce.sh [DATA_DIR]: rebuild every result from the two Nasdaq sample files, then the charts and the documents.
# Without DATA_DIR it builds, tests and runs the synthetic end-to-end check, then redraws everything from the saved results.
#
# DATA_DIR must hold these files, downloaded by you from https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/ :
#   12302019.NASDAQ_ITCH50.gz (3.5 GB)   S112825-v50.txt.gz (4.7 GB)
# Needs about 5 GB of free memory and 15 GB of disk for the per-symbol files in ./work.
set -euo pipefail
cd "$(dirname "$0")/.."
data=${1:-}
build=build
cmake -S . -B $build && cmake --build $build -j "${JOBS:-4}"
ctest --test-dir $build --output-on-failure
scripts/smoke.sh $build

if [[ -n $data ]]; then
  for d in 2019-12-30:12302019.NASDAQ_ITCH50.gz 2025-11-28:S112825-v50.txt.gz; do
    day=${d%%:*} file=$data/${d#*:}
    mkdir -p "work/$day/sym"
    echo "== $day: whole-day integrity check"
    $build/check "$file" "work/$day/symbols.csv" > "results/check_$day.json"
    python3 scripts/rank.py "work/$day/symbols.csv" research "$day"
    git diff --exit-code -- "research/*_$day.txt" || echo "NOTE: the symbol lists differ from the registered ones"
    echo "== $day: one file per study symbol"
    $build/split "$file" "work/$day/sym" $(cat "research/study_$day.txt" "research/pilot_$day.txt") SPY QQQ
  done
  echo "== the book against the Python reference"
  THREADS=${JOBS:-4} scripts/compare_reference.sh $build work results/reference.json
  for group in pilot study; do
    suffix=$([[ $group == study ]] || echo _pilot)
    scripts/run_jumps.sh $build work work/jumps_$group $group
    python3 scripts/analyze_jumps.py "results/jumps$suffix.json" 2019-12-30=work/jumps_$group/2019-12-30 2025-11-28=work/jumps_$group/2025-11-28
    mkdir -p work/bt_$group
    for d in 2019-12-30:945 2025-11-28:765; do
      day=${d%:*}
      $build/backtest "work/$day/sym" "work/bt_$group/$day.csv" "work/bt_$group/${day}_equity.csv" 600 "${d#*:}" "${JOBS:-4}" $(cat "research/${group}_$day.txt")
    done
    python3 scripts/analyze_backtest.py "results/backtest$suffix.json" 2019-12-30=work/bt_$group/2019-12-30 2025-11-28=work/bt_$group/2025-11-28
  done
  python3 scripts/queue_order.py results/queue_order.json 2019-12-30=work/2019-12-30/sym=research/study_2019-12-30.txt 2025-11-28=work/2025-11-28/sym=research/study_2025-11-28.txt
  echo "== benchmark: close other programs first"
  for run in bench bench_2 bench_3; do $build/bench "$data/12302019.NASDAQ_ITCH50.gz" 420 5 > results/$run.json; done
  $build/full_day "$data/12302019.NASDAQ_ITCH50.gz" 3 > results/full_day.json
fi

python3 scripts/figures.py
python3 scripts/report.py
if command -v pdflatex > /dev/null; then
  (cd paper && pdflatex -interaction=nonstopmode -halt-on-error daybook.tex > /dev/null && pdflatex -interaction=nonstopmode -halt-on-error daybook.tex > /dev/null)
fi
