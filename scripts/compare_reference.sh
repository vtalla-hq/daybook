#!/usr/bin/env bash
# compare_reference.sh BUILD_DIR DATA_DIR OUT.json: the C++ book against scripts/reference.py on every tenth study symbol of
# each day. Every price level and queue is compared every ten minutes, and every change of the best price in between.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
build=$1 data=$2 out=$3
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
compare() {  # DAY SYMBOL
  "$build/snapshot" "$data/$1/sym/$2.itch" 600 "$2" > "$work/$1.$2.cpp" 2> /dev/null
  python3 "$here/scripts/reference.py" "$data/$1/sym/$2.itch" 600 "$2" > "$work/$1.$2.py"
  local lines changes
  lines=$(wc -l < "$work/$1.$2.cpp")
  changes=$(grep ' bbo ' "$work/$1.$2.cpp" | tail -1 | cut -d' ' -f4)
  [[ $lines -gt 100 ]] || { echo "$1 $2: almost no output" >&2; return 1; }
  cmp "$work/$1.$2.cpp" "$work/$1.$2.py" >&2
  echo "{\"day\": \"$1\", \"symbol\": \"$2\", \"lines\": $lines, \"best_price_changes\": $changes}" > "$work/$1.$2.ok"
}
export -f compare
export here build data work
for day in 2019-12-30 2025-11-28; do
  awk -v d="$day" 'NR % 10 == 0 {print d, $1}' "$here/research/study_$day.txt"
done | xargs -P "${THREADS:-5}" -L 1 bash -c 'compare "$0" "$1"'
{ echo '['; cat "$work"/*.ok | sed '$!s/$/,/'; echo ']'; } > "$out"
echo "$(grep -c symbol "$out") stock-days identical"
