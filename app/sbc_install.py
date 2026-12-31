#!/usr/bin/env python3
"""Helper for scripts/install_sbc.sh (runs on the Creator 5).

  detect   print the SBC address if a Moonraker answers there, else exit 1
  payload  print the script to run on the SBC (macro installer inline)
"""
import base64
import json
import os
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import oc_net  # noqa: E402
from netutil import resolve_host  # noqa: E402

API_CONFIG = "/usr/data/opencreator/api-server.json"
DEFAULT_HOST = "opencreatorsbc.local"
SOC_URL = "http://opencreatorsoc.local:8790"     # apply_macros.py puts the address there, the one that the Mode Monitor keeps


def sbc_host():
    try:
        with open(API_CONFIG, encoding="utf-8") as f:
            host = str(json.load(f).get("remote_host", "")).strip()
    except (OSError, ValueError, AttributeError):
        host = ""
    return oc_net.linked() or host or DEFAULT_HOST


def detect():
    address = resolve_host(sbc_host())
    if address is None or address.is_loopback:
        return None
    host = "[%s]" % address.compressed if address.version == 6 else address.compressed
    try:
        with urllib.request.urlopen("http://%s:7125/server/info" % host, timeout=5) as r:
            if r.status != 200:
                return None
    except Exception:
        return None
    return address.compressed


def payload():
    with open(os.path.join(HERE, "..", "scripts", "apply_macros.py"), "rb") as f:
        script = base64.b64encode(f.read()).decode("ascii")
    sys.stdout.write(
        "set -e\n"
        "command -v python3 >/dev/null || { echo '[SBC] ERROR: python3 not found' >&2; exit 1; }\n"
        "D=\"$HOME/printer_data/config\"\n"
        "[ -d \"$D\" ] || { echo \"[SBC] ERROR: $D not found\" >&2; exit 1; }\n"
        "T=\"$(mktemp)\"; trap 'rm -f \"$T\"' EXIT\n"
        "printf '%%s' '%s' | base64 -d > \"$T\"\n"
        "python3 \"$T\" install \"$D\" '%s'\n" % (script, SOC_URL))


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "detect":
        ip = detect()
        if not ip:
            raise SystemExit(1)
        print(ip)
    elif cmd == "payload":
        payload()
    else:
        raise SystemExit("usage: sbc_install.py detect|payload")
