#!/bin/sh
# Tunneled integration: if an SBC (external Klipper host) answers, configure it
# over SSH. Asks user / port / password every time. Never fatal for the plugin.
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
BASE_PYTHON="/usr/data/python-hf/bin/python3"
H="$PLUGIN_DIR/app/sbc_install.py"

SBC_IP="$("$BASE_PYTHON" -I "$H" detect 2>/dev/null)" || {
    echo "No SBC found: SoC-only installation."
    exit 0
}
echo "SBC found: $SBC_IP - adding the WLED macros."

command -v ssh >/dev/null 2>&1 || { echo "WARNING: ssh client missing, SBC not configured."; exit 1; }
[ -r /dev/tty ] || { echo "WARNING: no terminal for SSH password, SBC not configured. Run: sh $0"; exit 1; }

printf "SBC SSH user [pi]: " >/dev/tty; read -r U </dev/tty; U="${U:-pi}"
printf "SBC SSH port [22]: " >/dev/tty; read -r P </dev/tty; P="${P:-22}"
case "$P" in ''|*[!0-9]*) echo "WARNING: invalid port."; exit 1;; esac
case "$U" in ''|*[!A-Za-z0-9._-]*) echo "WARNING: invalid user."; exit 1;; esac

"$BASE_PYTHON" -I "$H" payload | ssh -p "$P" "$U@$SBC_IP" bash -s || { echo "WARNING: SBC configuration failed."; exit 1; }
echo "SBC configured."
