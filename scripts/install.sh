#!/bin/sh
set -eu

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
PYTHON="/usr/data/python-hf/bin/python3"
DATA_DIR="/usr/data/opencreator/oc_wled_data"
ICON="M12,2A7,7 0 0,0 5,9C5,11.38 6.19,13.47 8,14.74V17A1,1 0 0,0 9,18H15A1,1 0 0,0 16,17V14.74C17.81,13.47 19,11.38 19,9A7,7 0 0,0 12,2M9,21A1,1 0 0,0 10,22H14A1,1 0 0,0 15,21V20H9V21Z"

echo "[OpenCreator WLED] Checking Python..."
[ -x "$PYTHON" ] || { echo "[OpenCreator WLED] ERROR: Python not found: $PYTHON"; exit 1; }
"$PYTHON" -c "import sys; assert sys.version_info >= (3, 8)" ||
    { echo "[OpenCreator WLED] ERROR: Python 3.8+ required."; exit 1; }

# There is one for the SBC too, and only one of the two is installed
OC_PLUGIN_DIR="$PLUGIN_DIR" sh "$PLUGIN_DIR/scripts/oc-side.sh" only oc-tunneled-wled "OC WLED" 8790

OC_PEER_OUT="$(mktemp 2>/dev/null || echo "/tmp/oc-peer.$$")"; export OC_PEER_OUT    # its answers, for the SBC step below
# Other side (SoC / SBC), mDNS, API Server and Mode Monitor: asks, and installs only what is missing. Never fatal.
OC_PEER_KEEP=1 sh "$PLUGIN_DIR/scripts/oc-peer.sh" soc || true

# Here, or on the SBC? With 256 MB of memory only there
sh "$PLUGIN_DIR/scripts/oc-side.sh" choose oc-tunneled-wled "OC WLED" 8790 || { rm -f "$OC_PEER_OUT"; exit 1; }

mkdir -p "$DATA_DIR"
# The touchscreen page is in this plugin and oc-plugin links it: the copy of the API Server for oc-tunneled-wled would be in its place
HS=/usr/data/happyscreen/plugins/oc-wled
if [ ! -L "$HS" ] && [ -f "$HS/.oc-api-server" ]; then rm -rf "$HS"; fi
# The daemon is native: scripts/oc-wled (build with 'make', see README).
BIN="$PLUGIN_DIR/scripts/oc-wled"
[ -f "$BIN" ] || { echo "[OpenCreator WLED] ERROR: native binary missing: $BIN (run 'make' first)."; exit 1; }

"$PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" add "OC WLED" 8790 "/" "$ICON" 92 ||
    echo "[OpenCreator WLED] WARNING: Mainsail menu not changed."

# my-printer.cfg: Mainsail macros (WLED_ON / WLED_OFF / WLED_TOGGLE / WLED_BRIGHTNESS) and printer light off.
CFG_DIR=""
for d in /usr/data/opencreator/klipper/config; do
    [ -f "$d/printer.cfg" ] && { CFG_DIR="$d"; break; }
done
if [ -n "$CFG_DIR" ]; then
    "$PYTHON" -I "$PLUGIN_DIR/scripts/apply_macros.py" install "$CFG_DIR" "http://127.0.0.1:8790" ||
        echo "[OpenCreator WLED] WARNING: my-printer.cfg not set up."
else
    echo "[OpenCreator WLED] WARNING: Klipper config not found, macros not installed."
fi

# External Klipper host (tunneled mode): the same through its Moonraker, only if it answers.
sh "$PLUGIN_DIR/scripts/install_sbc.sh" || true
rm -f "$OC_PEER_OUT"

echo "[OpenCreator WLED] Settings: http://opencreatorsoc.local:8790/"
echo "[OpenCreator WLED] In WLED enable Config > Sync Interfaces > Receive UDP realtime."

# After an update the old daemon keeps running: stop it, the supervisor starts the new one.
pkill -f "app/wled_daemon.py" 2>/dev/null || true
pkill -f "scripts/oc-wled" 2>/dev/null || true
