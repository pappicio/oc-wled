#!/bin/sh
set -eu

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
PYTHON="/usr/data/python-hf/bin/python3"
ICON="M12,2A7,7 0 0,0 5,9C5,11.38 6.19,13.47 8,14.74V17A1,1 0 0,0 9,18H15A1,1 0 0,0 16,17V14.74C17.81,13.47 19,11.38 19,9A7,7 0 0,0 12,2M9,21A1,1 0 0,0 10,22H14A1,1 0 0,0 15,21V20H9V21Z"

pkill -f "$PLUGIN_DIR/bin/oc-wled-native" 2>/dev/null || true
pkill -f "app/wled_daemon.py" 2>/dev/null || true
if [ -x "$PYTHON" ]; then
    "$PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" remove "OC WLED" 8790 "/" "$ICON" 92 || true
    for d in /usr/data/opencreator/klipper/config; do
        [ -f "$d/printer.cfg" ] && "$PYTHON" -I "$PLUGIN_DIR/scripts/apply_macros.py" remove "$d" || true
    done
else
    echo "[OpenCreator WLED] Python unavailable; remove the Mainsail menu and Klipper macros manually."
fi
echo "[OpenCreator WLED] Native service removed. Settings kept in /usr/data/opencreator/oc_wled_data."
