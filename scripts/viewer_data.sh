#!/usr/bin/env bash
# viewer_data.sh BUILD_DIR: rebuild viewer/replay.js from an invented feed. The window was picked because it has several jumps.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$1/synth" "$work/all.itch" 45 "${SEED:-10}" DEMO
{ printf 'const REPLAY = '; "$1/viewer_export" "$work/all.itch" "${START:-36510}" 90; echo ';'; } > "$here/viewer/replay.js"
