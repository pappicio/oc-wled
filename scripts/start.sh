#!/bin/sh
set -eu

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
DATA_DIR="/usr/data/opencreator/oc_wled_data"
BIN="$PLUGIN_DIR/bin/oc-wled-native"

[ -x "$BIN" ] || {
    echo "[OpenCreator WLED] Native binary missing: $BIN" >&2
    exit 1
}
mkdir -p "$DATA_DIR"
exec "$BIN" --data-dir "$DATA_DIR" --web-dir "$PLUGIN_DIR/web" --port 8790
