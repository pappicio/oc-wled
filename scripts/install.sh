
#!/bin/sh
set -eu

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
PYTHON="/usr/data/python-hf/bin/python3"
DATA_DIR="/usr/data/opencreator/oc_wled_data"
BIN="$PLUGIN_DIR/bin/oc-wled-native"
ICON="M12,2A7,7 0 0,0 5,9C5,11.38 6.19,13.47 8,14.74V17A1,1 0 0,0 9,18H15A1,1 0 0,0 16,17V14.74C17.81,13.47 19,11.38 19,9A7,7 0 0,0 12,2M9,21A1,1 0 0,0 10,22H14A1,1 0 0,0 15,21V20H9V21Z"

[ -f "$BIN" ] || {
    echo "[OpenCreator WLED] ERROR: native binary missing: $BIN"
    exit 1
}

chmod 755 "$BIN"

[ -f "$PLUGIN_DIR/web/default_config.json" ] || {
    echo "[OpenCreator WLED] ERROR: default config missing."
    exit 1
}

mkdir -p "$DATA_DIR"

chmod 755 "$PLUGIN_DIR" "$PLUGIN_DIR/web" 2>/dev/null || true
chmod 644 "$PLUGIN_DIR"/web/* 2>/dev/null || true

if [ -x "$PYTHON" ]; then
    "$PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" add "OC WLED" 8790 "/" "$ICON" 92 ||
        echo "[OpenCreator WLED] WARNING: Mainsail menu not changed."

    CFG_DIR=""
    for d in /usr/data/opencreator/klipper/config; do
        [ -f "$d/printer.cfg" ] && {
            CFG_DIR="$d"
            break
        }
    done

    if [ -n "$CFG_DIR" ]; then
        "$PYTHON" -I "$PLUGIN_DIR/scripts/apply_macros.py" install "$CFG_DIR" "http://127.0.0.1:8790" ||
            echo "[OpenCreator WLED] WARNING: macros not installed."
    else
        echo "[OpenCreator WLED] WARNING: Klipper config not found, macros not installed."
    fi

    sh "$PLUGIN_DIR/scripts/install_sbc.sh" || true
else
    echo "[OpenCreator WLED] WARNING: Python unavailable; skipped Mainsail menu and Klipper macro helpers."
fi

pkill -f "app/wled_daemon.py" 2>/dev/null || true
pkill -f "$BIN" 2>/dev/null || true

echo "[OpenCreator WLED] Native service ready. Settings: http://opencreatorsoc.local:8790/"
echo "[OpenCreator WLED] In WLED enable Config > Sync Interfaces > Receive UDP realtime."
