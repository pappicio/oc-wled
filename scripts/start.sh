#!/bin/sh
set -eu

PLUGIN_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
PYTHON="/usr/data/python-hf/bin/python3"
DATA_DIR="/usr/data/opencreator/oc_wled_data"

[ -x "$PYTHON" ] || { echo "[OpenCreator WLED] Python not found: $PYTHON" >&2; exit 1; }
mkdir -p "$DATA_DIR"

exec "$PYTHON" "$PLUGIN_DIR/app/wled_daemon.py" --data-dir "$DATA_DIR" --port 8790
