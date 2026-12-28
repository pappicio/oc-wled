#!/usr/bin/env python3
"""The daemon against a fake WLED and Moonraker, with the page of the touchscreen.   sudo python3 tests/test_screen.py BINARY

BINARY: a build for this PC (see README, "Trying it on a PC"). It needs port 80."""
import http.server
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
bad = []


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "   %s" % (detail,)))
    if not ok:
        bad.append(name)


def wait(test, seconds=8):
    end = time.time() + seconds
    while time.time() < end and not test():
        time.sleep(0.05)
    return test()


# ---- the fakes
strip = {"on": True, "bri": 128, "live": False, "frame": b"", "posts": [], "cfg": {
    "id": {"mdns": "wled"}, "nw": {"ins": [{"ssid": "home", "ip": [0, 0, 0, 0], "gw": [0, 0, 0, 0], "sn": [255, 255, 255, 0]}]},
    "hw": {"led": {"total": 40, "maxpwr": 850, "ins": [{"len": 40, "pin": [16], "type": 22, "maxpwr": 850}]}}, "def": {"ps": 0}}}
printer = {"webhooks": {"state": "ready"}, "print_stats": {"state": "standby", "filament_used": 0},
           "virtual_sdcard": {"progress": 0}, "toolhead": {"homed_axes": "xyz", "extruder": "extruder"},
           "motion_report": {"live_position": [128, 128, 5, 0], "live_velocity": 0}, "heater_bed": {"temperature": 25, "target": 0},
           "extruder": {"temperature": 25, "target": 0}, "led chamber_led": {"color_data": [[0, 0, 0, 0.7]]}}
screen = {"agent": None, "ask": [], "answers": []}
state = {"mode": b"on", "up": True, "scripts": []}


class Fake(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def out(self, body, code=200):
        body = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Wled(Fake):
    def do_GET(self):
        info = {"name": "Strip", "ver": "0.15.0", "brand": "WLED", "mac": "aa", "ip": "127.0.0.2", "leds": {"count": 40}}
        if self.path == "/ws":
            self.send_response(101)
            self.end_headers()
            self.wfile.write(b"\x82\x7e" + (122).to_bytes(2, "big") + b"L\x01" + bytes([1, 2, 3]) * 40)
            self.wfile.flush()
            time.sleep(1)
            self.close_connection = True
            return None
        return self.out({"/json/info": info, "/json/cfg": strip["cfg"], "/json/effects": ["Solid", "Blink"],
                         "/json/state": {k: strip[k] for k in ("on", "bri")}}.get(self.path, {}))

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        strip["posts"].append((self.path, body))
        if self.path == "/json/cfg":
            strip["cfg"].update(body)
        else:
            for k in ("on", "bri", "live"):
                if k in body:
                    strip[k] = body[k]
        self.out({"success": True})


class Moon(Fake):
    def frame(self):
        head = self.rfile.read(2)
        size = head[1] & 0x7F
        size = int.from_bytes(self.rfile.read(2), "big") if size == 126 else size
        mask = self.rfile.read(4)
        return json.loads(bytes(b ^ mask[k & 3] for k, b in enumerate(self.rfile.read(size))))

    def tell(self, message):
        raw = json.dumps(message).encode()
        self.wfile.write(b"\x81" + (bytes([len(raw)]) if len(raw) < 126 else b"\x7e" + len(raw).to_bytes(2, "big")) + raw)
        self.wfile.flush()

    def socket(self):
        """What Moonraker does with an agent: a request of the touchscreen goes to it, and its answer comes back."""
        self.send_response(101)
        self.end_headers()
        screen["agent"] = self.frame()["params"]
        self.tell({"jsonrpc": "2.0", "method": "notify_proc_stat_update", "params": [{"x": "y" * 300}]})
        self.tell({"jsonrpc": "2.0", "result": {"connection_id": 1}, "id": 1})
        self.close_connection = True
        while state["up"]:
            if screen["ask"]:
                self.tell(dict(screen["ask"].pop(0), jsonrpc="2.0", id=77))
                screen["answers"].append(self.frame())
            time.sleep(0.02)

    def do_GET(self):
        if self.path == "/websocket" and state["up"]:
            return self.socket()
        if not state["up"]:
            return self.out(b"no", 503)
        if self.path.endswith("/list"):
            return self.out({"result": {"objects": list(printer) + ["gcode_macro X"]}})
        return self.out({"result": {"status": printer}})

    def do_POST(self):
        text = urllib.request.unquote(self.rfile.read(int(self.headers["Content-Length"])).decode().replace("+", " "))
        state["scripts"].append(text)
        if "SET_LED" in text:
            printer["led chamber_led"]["color_data"][0][3] = float(text.rsplit("WHITE=", 1)[1])
        self.out({"result": "ok"})


def serve(kind, address):
    s = http.server.ThreadingHTTPServer(address, kind)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s.server_port


def listen():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.2", 21324))
    while True:
        data = s.recv(2000)
        # like WLED: a frame lights the strip again
        strip.update(live=True, frame=data[4:], head=data[:4], at=time.time())


serve(Wled, ("127.0.0.2", 80))
moon = serve(Moon, ("127.0.0.1", 0))
threading.Thread(target=listen, daemon=True).start()
root = tempfile.mkdtemp(prefix="oc-wled-test-")
data, board = os.path.join(root, "oc_wled_data"), os.path.join(root, "bridge", "data", "oc-wled-screen")
os.makedirs(data)
os.makedirs(os.path.dirname(board))


def tick(rev, items):
    """What the API Server does when the other plugin writes."""
    with open(board + ".tmp", "w") as f:
        json.dump({"rev": rev, "items": items}, f)
    os.replace(board + ".tmp", board)


def ticked():
    with open(board) as f:
        return json.load(f)


pages, command = os.path.join(root, "pages"), os.path.join(root, "bridge", "cmd", "oc-happyscreen")
os.makedirs(os.path.dirname(command))
with open(command, "w") as f:
    f.write('#!/bin/sh\necho "$*" >> %s\necho "page $2"\n' % pages)
os.chmod(command, 0o755)


def asked():
    with open(pages) as f:
        return f.read().split("\n")[:-1]


tick(7, ["s:paused", "b:fire", "u:gone", "s:bad", 5])
with open(os.path.join(data, "config.json"), "w") as f:
    json.dump({"moonraker_url": "http://127.0.0.1:%d" % moon, "wled": {"host": "127.0.0.2"}, "log_level": "debug"}, f)
run = [os.path.abspath(sys.argv[1]), "--data-dir", data, "--port", "18790"]
service = subprocess.Popen(run, env=dict(os.environ, OC_ROOT=root, OC_PLUGIN_ROOT=ROOT), stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, universal_newlines=True)


def call(path, body=None):
    raw = None if body is None else body if isinstance(body, bytes) else json.dumps(body).encode()
    try:
        with urllib.request.urlopen(urllib.request.Request("http://127.0.0.1:18790" + path, data=raw), timeout=20) as r:
            text = r.read()
            return r.status, json.loads(text) if path.startswith("/api") else text
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def touch(method, **params):
    count = len(screen["answers"])
    screen["ask"].append({"method": method, "params": params})
    return screen["answers"][-1] if wait(lambda: len(screen["answers"]) > count, 9) else None


def now():
    return call("/api/status")[1]


try:
    def up():
        try:
            return call("/api/status")[0] == 200
        except OSError:
            return False
    check("starts", wait(up))
    check("page", b"<title>" in call("/")[1])
    check("Klipper connected", wait(lambda: now()["klipper"] == 1))
    check("WLED found, 40 LEDs", wait(lambda: now()["wled"]["ok"]) and now()["n"] == 40, now()["wled"])
    check("frames arrive", wait(lambda: len(strip["frame"]) == 120) and strip["head"] == bytes([4, 255, 0, 0]))
    check("brightness set", wait(lambda: strip["bri"] == 255) and strip["on"])
    strip["posts"].clear()

    call("/api/brightness", {"value": "50"})
    check("touchscreen: signed up to Moonraker", wait(lambda: screen["agent"]) and (screen["agent"]["client_name"], screen["agent"]["type"]) == ("oc_wled", "agent"))
    got = touch("state")
    check("touchscreen: state", got and got["id"] == 77 and got["result"]["on"] is True and got["result"]["brightness"] == 50 and got["result"]["strip"], got)
    check("touchscreen: off and on", touch("power", on=False)["result"]["on"] is False and wait(lambda: not strip["on"])
          and touch("power", on=True)["result"]["on"] is True and wait(lambda: strip["on"]))
    check("touchscreen: brightness", touch("brightness", value=80)["result"]["brightness"] == 80 and wait(lambda: strip["bri"] == 204))
    check("ticks: those of the board", call("/api/screen")[1] == {
        "rev": 7, "on": True, "items": ["s:paused", "b:fire", "u:gone"], "note": "page install"}, call("/api/screen"))
    check("page: put there once", asked() == ["--own install oc-wled"], asked())
    check("ticks: buttons, without the effect that is not here", touch("buttons")["result"]["items"] == [
        {"id": "s:paused", "text": "Paused"}, {"id": "b:fire", "text": "Fuoco"}])
    tick(9, ["b:fire"])
    check("ticks: the other plugin changes them, seen at once", touch("state")["result"]["buttons"] == "9.0"
          and call("/api/screen")[1]["items"] == ["b:fire"])
    tick(3, ["s:idle"])
    check("ticks: an older board is written again", call("/api/screen")[1]["rev"] == 9 and ticked() == {"rev": 9, "on": True, "items": ["b:fire"]}, ticked())
    os.unlink(board)
    check("ticks: and one that is gone", call("/api/screen")[1]["rev"] == 9 and ticked()["rev"] == 9)
    with open(board, "w") as f:
        f.write("{broken")
    check("ticks: and a broken one", call("/api/screen")[1]["rev"] == 9 and ticked()["rev"] == 9)
    check("ticks: a change goes to the board", call("/api/screen", {"items": ["b:fire", "s:complete"]})[1]["rev"] == 10
          and ticked() == {"rev": 10, "on": True, "items": ["b:fire", "s:complete"]}, ticked())
    check("ticks: wrong ones", [call("/api/screen", x)[0] for x in ({}, {"items": "x"}, {"items": ["s:no"]}, {"items": ["b:../x"]},
          {"items": ["b:fire", "b:fire"]}, {"items": [None]}, {"items": ["u:%d" % k for k in range(41)]})] == [400] * 7)
    got = call("/api/screen", {"on": False})[1]
    check("page: switched off, the ticks stay", got["on"] is False and got["items"] == ["b:fire", "s:complete"] and ticked()["on"] is False
          and wait(lambda: asked()[1:] == ["--own remove oc-wled"]) and wait(lambda: call("/api/screen")[1]["note"] == "page remove"), asked())
    with open(board + ".tmp", "w") as f:
        json.dump({"rev": 20, "on": True, "items": ["b:fire", "s:complete"]}, f)
    os.replace(board + ".tmp", board)
    touch("state")
    check("page: switched on by the other plugin", wait(lambda: asked()[2:] == ["--own install oc-wled"]), asked())
    check("page: wrong values", [call("/api/screen", {"on": x})[0] for x in ("x", 1, None)] == [400] * 3)
    label = touch("state")["result"]["buttons"]
    code, made = call("/api/effects/save", {"effect": {"name": "Mine", "layers": [{"type": "solid", "color": "#0000ff"}]}})
    check("ticks: an effect of the user", code == 200 and touch("state")["result"]["buttons"] != label
          and call("/api/screen", {"items": ["b:fire", "s:complete", made["id"]]})[0] == 200
          and touch("buttons")["result"]["items"][2] == {"id": "u:mine", "text": "Mine"})
    got = touch("play", id="s:complete")["result"]
    check("play an action", got["testing"] and got["id"] == "s:complete" and wait(lambda: now()["state"] == "complete"), got)
    call("/api/power", {"on": False})
    got = touch("play", id="b:fire", keep=True)["result"]
    check("play an effect, kept: the strip comes on", got["on"] and got["id"] == "b:fire" and got["playing"], got)
    printer["print_stats"].update(state="printing", filament_used=50)
    check("a print ends it", wait(lambda: now()["testing"] is False and now()["state"] == "printing"))
    printer["print_stats"].update(state="standby", filament_used=0)
    check("touchscreen: wrong requests", all("error" in touch(m, **a) for m, a in (
        ("brightness", {}), ("play", {"id": "b:aurora"}), ("play", {}), ("config", {}))))
    touch("test_stop")

    state["up"] = False
    time.sleep(3)
    screen["agent"] = None
    state["up"] = True
    check("Moonraker restarted: signed up again", wait(lambda: screen["agent"], 20) and touch("state")["result"]["on"])
    service.terminate()
    log = service.communicate(timeout=10)[0]
    check("stops", service.returncode == 0 and "Stopped" in log)
    check("no errors in the log", "Traceback" not in log and "ERROR" not in log and "runtime error" not in log, log[-1500:])
finally:
    service.kill()
print("ALL OK" if not bad else "FAILED: " + ", ".join(bad))
sys.exit(bool(bad))
