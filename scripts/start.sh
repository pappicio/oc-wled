#!/bin/sh
# OpenCreator WLED - loader for the native daemon (scripts/oc-wled).
set -eu

PLUGIN_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
BIN="$PLUGIN_DIR/scripts/oc-wled"
DATA_DIR="/usr/data/opencreator/oc_wled_data"

if [ ! -f "$BIN" ]; then
    echo "[OpenCreator WLED] Native binary missing: $BIN (build it with 'make')." >&2
    exit 1
fi
[ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null || true
mkdir -p "$DATA_DIR"

exec "$BIN" --data-dir "$DATA_DIR" --port 8790
