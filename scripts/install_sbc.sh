#!/bin/sh
# Tunneled integration: if an SBC (external Klipper host) answers, configure it through its Moonraker, which
# runs in SoC mode too. No password. Only if Moonraker does not let us in: over SSH, asking user / port / password.
# usage: install_sbc.sh [remove]     Never fatal for the plugin.
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
BASE_PYTHON="/usr/data/python-hf/bin/python3"
H="$PLUGIN_DIR/app/sbc_install.py"
M="$PLUGIN_DIR/scripts/apply_macros.py"
SOC_URL="http://opencreatorsoc.local:8790"

known() { sed -n "s/^$1=//p" "${OC_PEER_OUT:-/nonexistent}" 2>/dev/null || true; }    # answers given to oc-peer.sh
[ "$(known PEER)" != no ] || { echo "No SBC: only the Creator."; exit 0; }
[ "$(known KLIPPER)" != no ] || { echo "No Klipper on the SBC: there is nothing to set there."; exit 0; }
SBC_IP="$(known HOST)"
[ -n "$SBC_IP" ] || SBC_IP="$("$BASE_PYTHON" -I "$H" detect 2>/dev/null)" || {
    echo "No SBC found: only the Creator."
    exit 0
}

if [ "${1:-}" = "remove" ]; then
    echo "SBC found: $SBC_IP - removing the WLED settings."
    "$BASE_PYTHON" -I "$M" remove-remote "$SBC_IP" ||
        { echo "WARNING: SBC not changed: delete config/mode-monitor/oc-wled.cfg there by hand."; exit 1; }
    exit 0
fi

echo "SBC found: $SBC_IP - setting up its Klipper config through Moonraker."
RC=0
"$BASE_PYTHON" -I "$M" install-remote "$SBC_IP" "$SOC_URL" || RC=$?
[ "$RC" -ne 0 ] || { echo "SBC configured."; exit 0; }
[ "$RC" -eq 3 ] || { echo "WARNING: SBC configuration failed."; exit 1; }

echo "Trying over SSH."
command -v ssh >/dev/null 2>&1 || { echo "WARNING: ssh client missing, SBC not configured."; exit 1; }
{ : </dev/tty >/dev/tty; } 2>/dev/null || { echo "WARNING: no terminal for SSH password, SBC not configured. Run: sh $0"; exit 1; }

U="$(known USER)"; P="$(known PORT)"
[ -n "$U" ] || { printf "SBC SSH user [pi]: " >/dev/tty; read -r U </dev/tty; U="${U:-pi}"; }
[ -n "$P" ] || { printf "SBC SSH port [22]: " >/dev/tty; read -r P </dev/tty; P="${P:-22}"; }
case "$P" in ''|*[!0-9]*) echo "WARNING: invalid port."; exit 1;; esac
case "$U" in ''|-*|*[!A-Za-z0-9._-]*) echo "WARNING: invalid user."; exit 1;; esac

"$BASE_PYTHON" -I "$H" payload | ssh -p "$P" "$U@$SBC_IP" bash -s || { echo "WARNING: SBC configuration failed."; exit 1; }
echo "SBC configured."
