#!/usr/bin/env python3
"""my-printer.cfg on the Creator and on the SBC (fake Moonraker). Run: python3 tests/test_my_printer.py"""
import configparser
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "scripts"))
import apply_macros as am  # noqa: E402

BASE = "[mcu]\nserial: x\n\n[led chamber_led]\nwhite_pin: PB5\nhardware_pwm: False\ninitial_WHITE: 1.0\n\n[heater_fan f]\npin: PC11\n"
PRINTER = ("[include printer.base.cfg]\n[include printer.macro.cfg]\n# SAVE_CONFIG writes below\n[stepper_z]\npin: a\n\n"
           "#*# <---------------------- SAVE_CONFIG ---------------------->\n#*# DO NOT EDIT\n#*# [probe]\n#*# z_offset = 1.2\n")
URL = "http://127.0.0.1:8790"
state = {"printing": "standby", "deny": False, "restarts": 0, "dir": ""}


class Moonraker(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def out(self, code, body=b"{}"):
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if state["deny"]:
            return self.out(401)
        if self.path.startswith("/server/files/config/"):
            try:
                with open(os.path.join(state["dir"], self.path.split("/")[-1]), "rb") as f:
                    return self.out(200, f.read())
            except FileNotFoundError:
                return self.out(404)
        if state["printing"] is None:
            return self.out(503)
        self.out(200, json.dumps({"result": {"status": {"print_stats": {"state": state["printing"]}}}}).encode())

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        if state["deny"]:
            return self.out(401)
        if "RESTART" in self.path:
            state["restarts"] += 1
            return self.out(200)
        mark = self.headers["Content-Type"].split("boundary=")[1].encode()
        part = body.split(b"--" + mark)[2]
        name = re.search(rb'filename="([^"]+)"', part).group(1).decode()
        with open(os.path.join(state["dir"], name), "wb") as f:
            f.write(part.split(b"\r\n\r\n", 1)[1][:-2])
        self.out(201)


def klipper(d):
    """As Klipper reads it: includes in place, last value wins."""
    def expand(name):
        out = []
        for line in open(os.path.join(d, name)):
            m = re.match(r"\[include (.+)\]", line)
            if m and os.path.exists(os.path.join(d, m.group(1))):
                out += expand(m.group(1))
            elif not m and not line.startswith("#*#"):
                out.append(line.split("#")[0].rstrip() + "\n")
        return out
    c = configparser.RawConfigParser(strict=False)
    c.read_string("".join(expand("printer.cfg")))
    return c


def folder(printer=PRINTER, my=None, base=BASE):
    d = tempfile.mkdtemp()
    for n, t in (("printer.cfg", printer), ("my-printer.cfg", my), ("printer.base.cfg", base)):
        if t is not None:
            open(os.path.join(d, n), "w").write(t)
    return d


def text(d, n="my-printer.cfg"):
    return open(os.path.join(d, n)).read()


def check(name, ok):
    print(("ok    " if ok else "FAIL  ") + name)
    check.bad += not ok


check.bad = 0
server = HTTPServer(("127.0.0.1", 0), Moonraker)
threading.Thread(target=server.serve_forever, daemon=True).start()
fake = "http://127.0.0.1:%d" % server.server_port


def place(kind, d):
    state.update(dir=d, restarts=0)
    p = am.Local(d) if kind == "SoC" else am.Remote("127.0.0.1")
    p.moonraker = fake
    return p


for kind in ("SoC", "SBC"):
    d = folder()
    am.install(place(kind, d), URL)
    c, pr = klipper(d), text(d, "printer.cfg")
    check(kind + " nothing there: created, light off", c["led chamber_led"]["initial_white"] == "0.0" and c["led chamber_led"]["white_pin"] == "PB5")
    check(kind + " include right before #*#", re.search(r"pin: a\n\n\[include my-printer\.cfg\]\n\n#\*# <", pr) is not None)
    check(kind + " calibrations untouched", pr[pr.index("#*#"):] == PRINTER[PRINTER.index("#*#"):])
    check(kind + " one restart", state["restarts"] == 1)
    before = (text(d), pr, sorted(os.listdir(d)))
    am.install(place(kind, d), URL)
    check(kind + " again: nothing changes", before == (text(d), text(d, "printer.cfg"), sorted(os.listdir(d))) and state["restarts"] == 0)
    edited = text(d).replace("initial_WHITE: 0.0", "initial_WHITE: 0.3")
    open(os.path.join(d, "my-printer.cfg"), "w").write(edited)
    am.install(place(kind, d), "http://opencreatorsoc.local:8790")
    check(kind + " user value kept", klipper(d)["led chamber_led"]["initial_white"] == "0.3" and "soc.local" in text(d))
    am.remove(place(kind, d))
    check(kind + " removed: light as before", klipper(d)["led chamber_led"]["initial_white"] == "1.0" and "oc-wled" not in text(d))

    mine = "[printer]\nmax_velocity: 300\n\n[led chamber_led]\ninitial_WHITE: 0.8\n\n# BEGIN oc-wled\nold\n# END oc-wled\n\n[include midi.cfg]\n"
    d = folder(my=mine, printer="[include my-printer.cfg]\n" + PRINTER)
    am.install(place(kind, d), URL)
    c = klipper(d)
    check(kind + " user light already there: not touched, not doubled", c["led chamber_led"]["initial_white"] == "0.8" and text(d).count("[led chamber_led]") == 1)
    check(kind + " user file kept", c["printer"]["max_velocity"] == "300" and "[include midi.cfg]" in text(d))
    check(kind + " old block replaced once", text(d).count("# BEGIN oc-wled\n") == 1 and "\nold\n" not in text(d))
    check(kind + " include moved, only one", text(d, "printer.cfg").count("[include my-printer.cfg]") == 1)
    check(kind + " backups made", any(n.startswith("printer.cfg.bak.oc-wled") for n in os.listdir(d)) and any(n.startswith("my-printer.cfg.bak.oc-wled") for n in os.listdir(d)))
    am.remove(place(kind, d))
    check(kind + " user light is back", klipper(d)["led chamber_led"]["initial_white"] == "0.8")

    mine = "[led  chamber_led]\ninitial_WHITE: 0.0\n\n[gcode_macro WLED_ON]\ngcode:\n    M118 mine\n"
    d = folder(my=mine + "\n" + am.light_block(BASE, ""))
    am.install(place(kind, d), URL)
    check(kind + " double light of 0.5.7 cleaned, user's kept", "oc-wled-light" not in text(d) and text(d).startswith(mine))
    check(kind + " user macro kept, only the missing ones added", text(d).count("[gcode_macro WLED_ON]") == 1 and text(d).count("[gcode_macro WLED_OFF]") == 1)
    before = text(d)
    am.install(place(kind, d), URL)
    check(kind + " again: nothing changes", before == text(d) and state["restarts"] == 0)
    d = folder(my="#[led chamber_led]\n#initial_WHITE: 0.0\n")
    am.install(place(kind, d), URL)
    check(kind + " commented section does not count", klipper(d)["led chamber_led"]["initial_white"] == "0.0")

    d = folder(printer="[include printer.base.cfg]\n")
    am.install(place(kind, d), URL)
    check(kind + " no #*# block", klipper(d)["led chamber_led"]["initial_white"] == "0.0")
    d = folder(base="[mcu]\nserial: x\n")
    am.install(place(kind, d), URL)
    check(kind + " printer without that light: not added", "chamber_led" not in text(d) and "WLED_ON" in text(d))
    for s, name in (("printing", "printing"), ("paused", "paused"), (None, "Klipper off")):
        state["printing"] = s
        d = folder()
        am.install(place(kind, d), URL)
        check("%s %s: written, no restart" % (kind, name), "chamber_led" in text(d) and state["restarts"] == 0)
    state["printing"] = "standby"

d = folder()
state["deny"] = True
try:
    am.install(place("SBC", d), URL)
    check("SBC not trusted: stops", False)
except am.Denied:
    check("SBC not trusted: stops, nothing written", sorted(os.listdir(d)) == ["printer.base.cfg", "printer.cfg"])
USER = "[user_a]\nx: 1\n\n[led mine]\npin: a\n"
for lost in ("# BEGIN oc-wled\n", "# BEGIN oc-wled-light\n"):
    d = folder(my=USER)
    am.install(am.Local(d), URL)
    good = text(d)
    with open(os.path.join(d, "my-printer.cfg"), "w") as f:
        f.write(good.replace(lost, ""))
    am.install(am.Local(d), URL)
    check("lost %s put back, rest untouched" % lost.strip(), text(d) == good)
    with open(os.path.join(d, "my-printer.cfg"), "w") as f:
        f.write(good.replace(lost, ""))
    am.remove(am.Local(d))
    check("lost %s: remove leaves only the user's" % lost.strip(), text(d).strip() == USER.strip())
r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "..", "scripts", "apply_macros.py"), "install", folder(printer="")], capture_output=True)
check("bad usage refused", r.returncode != 0)
print("FAILED: %d" % check.bad if check.bad else "all ok")
sys.exit(bool(check.bad))
