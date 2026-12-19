#!/usr/bin/env python3
"""Add / remove the OC WLED macros in my-printer.cfg (SoC or SBC). Stdlib only.

usage: apply_macros.py install CONFIG_DIR API_URL | remove CONFIG_DIR
"""
import json
import os
import re
import sys
import urllib.request

BEGIN, END = "# BEGIN oc-wled", "# END oc-wled"
BLOCK_RE = re.compile(r"\n?# BEGIN oc-wled\n.*?^# END oc-wled\n?", re.S | re.M)
INC_RE = re.compile(r"^\s*\[include\s+my-printer\.cfg\]\s*(?:[#;].*)?$")

TEMPLATE = """[gcode_shell_command oc_wled_power]
command: sh -c 'curl -fsS --max-time 5 -X POST -d "{\\"on\\": \\"$0\\"}" @URL@/api/power >/dev/null'
timeout: 8.
verbose: False

[gcode_shell_command oc_wled_brightness]
command: sh -c 'curl -fsS --max-time 5 -X POST -d "{\\"value\\": $0}" @URL@/api/brightness >/dev/null'
timeout: 8.
verbose: False

[gcode_macro WLED_ON]
description: Turn the WLED strip on
gcode:
    RUN_SHELL_COMMAND CMD=oc_wled_power PARAMS="on"

[gcode_macro WLED_OFF]
description: Turn the WLED strip off
gcode:
    RUN_SHELL_COMMAND CMD=oc_wled_power PARAMS="off"

[gcode_macro WLED_TOGGLE]
description: Toggle the WLED strip on/off
gcode:
    RUN_SHELL_COMMAND CMD=oc_wled_power PARAMS="toggle"

[gcode_macro WLED_BRIGHTNESS]
description: Set WLED strip brightness, BRIGHTNESS=1..100 (percent)
gcode:
    {% set b = params.BRIGHTNESS|default(50)|int %}
    RUN_SHELL_COMMAND CMD=oc_wled_brightness PARAMS="{[1, [100, b]|min]|max}"
"""


def read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return ""


def write(path, text):
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def restart_klipper():
    base = "http://127.0.0.1:7125"
    try:
        with urllib.request.urlopen(base + "/printer/objects/query?print_stats", timeout=4) as r:
            state = json.load(r)["result"]["status"]["print_stats"]["state"]
    except Exception:
        print("Restart Klipper to load the WLED macros.")
        return
    if state in ("printing", "paused"):
        print("Print in progress: restart Klipper after it ends to load the WLED macros.")
        return
    try:
        req = urllib.request.Request(base + "/printer/gcode/script?script=RESTART", method="POST")
        urllib.request.urlopen(req, timeout=10).read()
        print("Klipper restarted.")
    except Exception:
        print("Restart Klipper to load the WLED macros.")


def install(cfg_dir, url):
    if not re.match(r"^https?://[A-Za-z0-9._:\[\]-]+$", url):
        raise SystemExit("invalid URL")
    my = os.path.join(cfg_dir, "my-printer.cfg")
    printer = os.path.join(cfg_dir, "printer.cfg")
    if not os.path.isfile(printer):
        raise SystemExit("printer.cfg not found in " + cfg_dir)
    old_my = read(my)
    text = BLOCK_RE.sub("\n", old_my).rstrip("\n")
    block = "%s\n%s%s\n" % (BEGIN, TEMPLATE.replace("@URL@", url), END)
    new_my = (text + "\n\n" if text else "") + block
    changed = new_my != old_my
    if changed:
        write(my, new_my)
    lines = read(printer).splitlines(True)
    if not any(INC_RE.match(l.rstrip("\r\n")) for l in lines):
        idx = next((i for i, l in enumerate(lines) if "SAVE_CONFIG" in l), None)
        if idx is None:
            if lines and lines[-1].strip():
                lines.append("\n")
            lines.append("[include my-printer.cfg]\n")
        else:
            lines.insert(idx, "[include my-printer.cfg]\n\n")
        write(printer, "".join(lines))
        changed = True
        print("Added [include my-printer.cfg] to printer.cfg.")
    if not changed:
        print("WLED macros already up to date in my-printer.cfg: Klipper not restarted.")
        return
    print("WLED macros installed in my-printer.cfg (%s)." % url)
    restart_klipper()


def remove(cfg_dir):
    my = os.path.join(cfg_dir, "my-printer.cfg")
    text = read(my)
    if BEGIN in text:
        write(my, BLOCK_RE.sub("\n", text).strip("\n") + "\n")
        print("WLED macros removed from my-printer.cfg.")


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == "install":
        install(a[1], a[2])
    elif len(a) == 2 and a[0] == "remove":
        remove(a[1])
    else:
        raise SystemExit(__doc__)
