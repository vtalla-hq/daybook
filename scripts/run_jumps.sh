#!/usr/bin/env bash
# run_jumps.sh BUILD_DIR DATA_DIR OUT_DIR GROUP [DAY]: detect and measure jumps for GROUP (study or pilot), with every robustness setting.
# DATA_DIR/<day>/sym holds the per-symbol files made by tools/split.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
build=$1 data=$2 out=$3 group=$4
for d in 2019-12-30:945 2025-11-28:765; do
  day=${d%:*} end=${d#*:}
  [[ -z ${5:-} || $5 == "$day" ]] || continue
  mapfile -t symbols < "$here/research/${group}_$day.txt"
  mkdir -p "$out/$day"
  for setting in main:1:10 1.5_spreads:1.5:10 2_spreads:2:10 50ms_window:1:50; do
    IFS=: read -r name spreads window <<< "$setting"
    "$build/jumps" "$data/$day/sym" "$out/$day/$name.csv" 600 "$end" "$spreads" "$window" "${THREADS:-5}" "${symbols[@]}"
  done
done
