#!/usr/bin/env python3
"""OC WLED in the Klipper config, on the Creator (SoC) and on the SBC (tunneled). Stdlib only.

The WLED macros, and the printer's own light (chamber_led) off at start, in a file of ours in the folder that the API Server
(printer) or the Mode Monitor (SBC) loads: api-server/ or mode-monitor/. If that is an old version: in my-printer.cfg, with its
[include my-printer.cfg] in printer.cfg, after the other includes and before the #*# block.

usage: apply_macros.py install CONFIG_DIR API_URL      files on this machine
       apply_macros.py remove  CONFIG_DIR
       apply_macros.py install-remote HOST API_URL     files of another machine, through its Moonraker
       apply_macros.py remove-remote  HOST
Exit code 3: that Moonraker does not let us in.
"""
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BLOCK_RE = re.compile(r"\n?# BEGIN oc-wled\n.*?^# END oc-wled\n?", re.S | re.M)
LED_BLOCK_RE = re.compile(r"\n?# BEGIN oc-wled-light\n.*?^# END oc-wled-light\n?", re.S | re.M)
# The API Server (printer) loads the folder api-server of Klipper's config, the Mode Monitor (SBC) the folder mode-monitor. Each
# has a file by its own name there.
# Our file goes there; without them, in my-printer.cfg as before.
FILE, OTHER = "oc-wled.cfg", "oc-tunneled-wled.cfg"     # OTHER: of the plugin for the other machine, only one of the two is installed
HEAD = ("# Written by OC WLED: changes are lost at its next update, but for initial_WHITE of the light.\n"
        "# A section with the same name in my-printer.cfg comes first.\n")
PLUG_INC_RE = re.compile(r"^\s*\[include\s+(?:\./)?plugins/\*\.cfg\]")
INC_RE = re.compile(r"^\s*\[include\s+(?:\./)?my-printer\.cfg\]\s*(?:[#;].*)?$")
BASE_INC_RE = re.compile(r"^\s*\[include\s+(?:\./)?printer\.base\.cfg\]")
LED_RE = re.compile(r"^\[led\s+chamber_led\][^\n]*\n((?:(?!\[)[^\n]*\n?)*)", re.M)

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

# no "${" (Kalico expands it) and no " ;" (a comment in Klipper files)
CREATOR_IP = "H=$(cat ~/printer_data/bridge/data/creator_ip 2>/dev/null | tr -dc 0-9.); [ -n \"$H\" ] || H=%s;"

LIGHT_NOTE = ("# The printer's own light, off because the WLED strip is used. For a dim light change\n"
              "# initial_WHITE (0.0 to 1.0): updates keep your value.\n")


class Denied(Exception):
    """Moonraker answers, but does not trust this address."""


# ---------------------------------------------------------------- where the files are
class Local:
    def __init__(self, cfg_dir):
        self.dir, self.moonraker = cfg_dir, "http://127.0.0.1:7125"
        self.folder = "api-server" if os.path.normpath(cfg_dir).endswith("/klipper/config") else "mode-monitor"

    def read(self, name):
        """The text, or None if the file does not exist. Any other problem is an error: never taken for empty."""
        try:
            with open(os.path.join(self.dir, name), encoding="utf-8") as f:
                return f.read()
        except FileNotFoundError:
            return None

    def write(self, name, text):
        path = os.path.join(self.dir, name)
        try:
            st = os.stat(path)
        except FileNotFoundError:
            st = os.stat(os.path.join(self.dir, "printer.cfg"))
        tmp = path + ".oc-wled.tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp, st.st_mode & 0o777)
        if os.geteuid() == 0:
            os.chown(tmp, st.st_uid, st.st_gid)
        os.replace(tmp, os.path.realpath(path))

    def delete(self, name):
        os.unlink(os.path.join(self.dir, name))


class Remote:
    def __init__(self, host):
        self.moonraker = "http://%s:7125" % ("[%s]" % host if ":" in host else host)
        self.folder = "mode-monitor"

    def _call(self, request):
        try:
            with urllib.request.urlopen(request, timeout=10) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            if e.code in (401, 403):
                raise Denied()
            raise

    def read(self, name):
        try:
            return self._call(self.moonraker + "/server/files/config/" + urllib.parse.quote(name)).decode("utf-8").replace("\r\n", "\n")
        except urllib.error.HTTPError as e:
            if e.code == 404:
                return None
            raise

    def write(self, name, text):
        mark = "----oc-wled-%d" % time.time_ns()
        folder, _, base = name.rpartition("/")
        where = "--%s\r\nContent-Disposition: form-data; name=\"path\"\r\n\r\n%s\r\n" % (mark, folder) if folder else ""
        body = ("--%s\r\nContent-Disposition: form-data; name=\"root\"\r\n\r\nconfig\r\n"
                "%s--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
                "Content-Type: application/octet-stream\r\n\r\n%s\r\n--%s--\r\n" % (mark, where, mark, base, text, mark)).encode("utf-8")
        self._call(urllib.request.Request(self.moonraker + "/server/files/upload", data=body, method="POST",
                                          headers={"Content-Type": "multipart/form-data; boundary=" + mark}))
        if self.read(name) != text:
            raise RuntimeError("%s was not written correctly" % name)

    def delete(self, name):
        self._call(urllib.request.Request(self.moonraker + "/server/files/config/" + urllib.parse.quote(name), method="DELETE"))


# ---------------------------------------------------------------- the texts
def option(section, name, default):
    m = re.search(r"^%s\s*[:=]\s*([^#;\n]*)" % name, section, re.M)
    return m.group(1).strip() if m and m.group(1).strip() else default


def light_block(base, mine):
    """The printer's own [led chamber_led] written again with the light off, or None if it has none."""
    led = LED_RE.search(base or "")
    if not led:
        return None
    old = LED_BLOCK_RE.search(mine)
    white = option(old.group(0), "initial_WHITE", "0.0") if old else "0.0"   # changed by the user: kept
    return ("# BEGIN oc-wled-light\n"
            "%s"
            "[led chamber_led]\nwhite_pin: %s\nhardware_pwm: %s\ninitial_WHITE: %s\n"
            "# END oc-wled-light\n" % (LIGHT_NOTE,
                                       option(led.group(1), "white_pin", "PB5"),
                                       option(led.group(1), "hardware_pwm", "False"), white))


def headers(text):
    """The sections written in a file, comments excluded: {"led chamber_led", ...}"""
    return {" ".join(h.split()) for h in re.findall(r"^\[([^\]\n]+)\]", text or "", re.M)}


def repair(text):
    """Put back a "# BEGIN" line that something else deleted: without it our block looks like the user's own."""
    for tag, names in (("oc-wled", headers(TEMPLATE)), ("oc-wled-light", {"led chamber_led"})):
        begin, end = "# BEGIN %s\n" % tag, re.search(r"^# END %s$" % tag, text, re.M)
        if not end or begin in text:
            continue
        start = end.start()
        for h in reversed(list(re.finditer(r"^\[([^\]\n]+)\]", text[:start], re.M))):
            if " ".join(h.group(1).split()) not in names:
                break
            start = h.start()
        if tag == "oc-wled-light" and text[:start].endswith(LIGHT_NOTE):
            start -= len(LIGHT_NOTE)
        text = text[:start] + begin + text[start:]
    return text


def macros_block(url, present):
    """The WLED sections, without those the user already has: these are never touched."""
    template, host = TEMPLATE, re.match(r"^https?://([A-Za-z0-9-]+\.local)(?=[:/]|$)", url)
    if host:      # on the SBC: connect to the IP that the Mode Monitor keeps up to date, by name only without it
        template = template.replace("sh -c 'curl", "sh -c '%s curl" % (CREATOR_IP % host.group(1)))
        url = url.replace(host.group(1), "$H", 1)
    parts = re.split(r"\n(?=\[)", template.replace("@URL@", url).rstrip("\n"))
    parts = [x.rstrip("\n") + "\n" for x in parts if not headers(x) & present]
    return "# BEGIN oc-wled\n%s# END oc-wled\n" % "\n".join(parts) if parts else None


def with_include(text):
    """printer.cfg with [include my-printer.cfg] after printer.base.cfg and before the #*# block."""
    lines = text.splitlines(True)
    end = next((i for i, l in enumerate(lines) if l.startswith("#*#")), len(lines))
    base = max([i for i, l in enumerate(lines[:end]) if BASE_INC_RE.match(l)], default=-1)
    if any(INC_RE.match(l.rstrip("\r\n")) for l in lines[base + 1:end]):
        return text, None
    kept = [l for l in lines if not INC_RE.match(l.rstrip("\r\n"))]
    moved = len(kept) != len(lines)
    end = next((i for i, l in enumerate(kept) if l.startswith("#*#")), len(kept))
    head = "".join(kept[:end]).rstrip("\n")
    return ("%s\n\n[include my-printer.cfg]\n\n%s" % (head, "".join(kept[end:]))).rstrip("\n") + "\n", \
        "moved after printer.base.cfg" if moved else "added"


def folder_of(place, printer):
    """The folder for our file, or None. printer.cfg must load it after printer.base.cfg, or our light would not win."""
    lines = printer.splitlines()
    base = max([i for i, l in enumerate(lines) if BASE_INC_RE.match(l)], default=-1)
    if not any(PLUG_INC_RE.match(l) for l in lines[base + 1:]):
        return None
    return place.folder if place.read("%s/%s.cfg" % (place.folder, place.folder)) is not None else None


def ours(text):
    return bool(text) and text.startswith("# Written by OC WLED")


# ---------------------------------------------------------------- the work
def save(place, changes):
    stamp = time.strftime("%Y%m%d-%H%M%S")
    for name, old, new in changes:
        if old:
            place.write("%s.bak.oc-wled-%s" % (name, stamp), old)
    for name, _, new in changes:      # my-printer.cfg first: an include without its file stops Klipper
        place.write(name, new)


def restart_klipper(place):
    later = "Restart Klipper to load the changes."
    try:
        with urllib.request.urlopen(place.moonraker + "/printer/objects/query?print_stats", timeout=5) as r:
            state = json.load(r)["result"]["status"]["print_stats"]["state"]
    except Exception:
        print("Klipper is not running there now: the changes are loaded at its next start.")
        return
    if state in ("printing", "paused"):
        print("Print in progress, Klipper not restarted. After it ends: " + later)
        return
    try:
        urllib.request.urlopen(urllib.request.Request(place.moonraker + "/printer/gcode/script?script=RESTART",
                                                      method="POST"), timeout=15).read()
        print("Klipper restarted.")
    except Exception:
        print(later)


def install(place, url):
    if not re.match(r"^https?://[A-Za-z0-9._:\[\]-]+$", url):
        raise SystemExit("invalid URL")
    printer = place.read("printer.cfg")
    if not printer or not printer.strip():
        raise SystemExit("printer.cfg not found or empty")
    old = place.read("my-printer.cfg")
    mine = repair(old or "")
    rest = LED_BLOCK_RE.sub("\n", BLOCK_RE.sub("\n", mine)).strip("\n")
    present = headers(rest) | headers(printer)                    # written by the user: left alone
    own_light = "led chamber_led" in present
    folder = folder_of(place, printer)
    there = place.read("%s/%s" % (folder, FILE)) if folder else None
    before = place.read("%s/%s" % (folder, OTHER)) if folder else None
    light = None if own_light else light_block(place.read("printer.base.cfg"), "\n".join(t for t in (there, before, mine) if t))
    blocks = [b for b in (macros_block(url, present), light) if b]
    if folder:
        return install_file(place, folder, blocks, there, before, old, mine, rest, light, own_light)
    new = "\n".join(([rest + "\n"] if rest else []) + blocks)      # last in the file: it wins
    if not blocks and rest == mine.strip("\n"):
        new = mine
    new_printer, include = with_include(printer)
    changes = []
    if new != (old or ""):
        changes.append(("my-printer.cfg", old, new))
    if include:
        changes.append(("printer.cfg", printer, new_printer))
    if own_light:
        print("[led chamber_led] is already in your config: left as it is.")
    elif not light:
        print("No [led chamber_led] in printer.base.cfg: the printer's own light is left as it is.")
    if not changes:
        print("my-printer.cfg already up to date: Klipper not restarted.")
        return
    save(place, changes)
    print("my-printer.cfg %s: WLED macros%s." % ("created" if old is None else "updated",
                                                 " and printer light off at start" if light else ""))
    if include:
        print("[include my-printer.cfg] %s in printer.cfg." % include)
    restart_klipper(place)


def install_file(place, folder, blocks, there, before, old, mine, rest, light, own_light):
    """The sections in a file of ours. What the versions before had in my-printer.cfg goes away."""
    name, text = "%s/%s" % (folder, FILE), HEAD + "\n" + "\n".join(blocks)
    changed = False
    if own_light:
        print("[led chamber_led] is already in your config: left as it is.")
    elif not light:
        print("No [led chamber_led] in printer.base.cfg: the printer's own light is left as it is.")
    if blocks and there != text:
        place.write(name, text)       # first the new ones, then the old ones away
        print("%s: WLED macros%s." % (name, " and printer light off at start" if light else ""))
        changed = True
    elif not blocks and ours(there):
        place.delete(name)
        changed = True
    if ours(before):
        place.delete("%s/%s" % (folder, OTHER))
        changed = True
    if rest != mine.strip("\n"):
        save(place, [("my-printer.cfg", old, rest + "\n" if rest else "# my-printer.cfg: personal settings\n")])
        print("my-printer.cfg: the WLED block of the versions before is no longer there.")
        changed = True
    if changed:
        restart_klipper(place)
    else:
        print("%s already up to date: Klipper not restarted." % name)


def remove(place):
    old = place.read("my-printer.cfg")
    mine = repair(old or "")
    gone = False
    for name in ["%s/%s" % (place.folder, n) for n in (FILE, OTHER)]:
        if ours(place.read(name)):
            place.delete(name)
            print("%s removed." % name)
            gone = True
    if "# BEGIN oc-wled" not in mine:
        if gone:
            restart_klipper(place)
        return
    rest = LED_BLOCK_RE.sub("\n", BLOCK_RE.sub("\n", mine)).strip("\n")
    # the file and its include stay: other plugins use them
    save(place, [("my-printer.cfg", old, rest + "\n" if rest else "# my-printer.cfg: personal settings\n")])
    print("WLED macros and light setting removed from my-printer.cfg.")
    restart_klipper(place)


if __name__ == "__main__":
    a = sys.argv[1:]
    try:
        if len(a) == 3 and a[0] == "install":
            install(Local(a[1]), a[2])
        elif len(a) == 2 and a[0] == "remove":
            remove(Local(a[1]))
        elif len(a) == 3 and a[0] == "install-remote":
            install(Remote(a[1]), a[2])
        elif len(a) == 2 and a[0] == "remove-remote":
            remove(Remote(a[1]))
        else:
            raise SystemExit(__doc__)
    except Denied:
        print("Moonraker of the SBC does not trust this address.")
        raise SystemExit(3)
    except (OSError, ValueError, RuntimeError) as e:
        raise SystemExit("ERROR: %s" % e)
