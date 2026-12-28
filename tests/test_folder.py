#!/usr/bin/env python3
"""Our file in the folder of the API Server / Mode Monitor.   python3 tests/test_folder.py [apply_macros.py] [bridge command]"""
import configparser, glob, json, os, re, subprocess, sys, tempfile, threading, urllib.parse
from http.server import BaseHTTPRequestHandler, HTTPServer
HERE = os.path.dirname(os.path.abspath(__file__)); APPLY = sys.argv[1] if len(sys.argv) > 1 else HERE + "/../scripts/apply_macros.py"
BRIDGE = sys.argv[2] if len(sys.argv) > 2 else None
MINE = re.search(r'^FILE, OTHER = "([^"]+)", "([^"]+)"', open(APPLY).read(), re.M); FILE, OTHER = MINE.group(1), MINE.group(2)
BASE = "[led chamber_led]\nwhite_pin: PB5\nhardware_pwm: False\ninitial_WHITE: 1.0\n"
PRINTER = "[include printer.base.cfg]\n[include plugins/*.cfg]\n[include my-printer.cfg]\n\n#*# <--- SAVE_CONFIG --->\n#*# [probe]\n"
bad = 0
def check(what, ok):
    global bad
    bad += not ok; print("ok   " if ok else "FAIL ", what)
def where(R, sbc): return R + ("/printer_data/config" if sbc else "/klipper/config")
def make(folder, mine="", sbc=False):
    R = tempfile.mkdtemp(); d = where(R, sbc); os.makedirs(d + "/plugins")
    put(d, "printer.cfg", PRINTER); put(d, "printer.base.cfg", BASE); put(d, "my-printer.cfg", mine)
    if folder: host(d, folder)
    return R, d
def host(d, folder):
    os.makedirs(d + "/" + folder, exist_ok=True); put(d, "%s/%s.cfg" % (folder, folder), "# x\n"); put(d, "plugins/h.cfg", "[include ../%s/*.cfg]\n" % folder)
def put(d, n, t):
    with open(d + "/" + n, "w") as f: f.write(t)
def get(d, n):
    try:
        with open(d + "/" + n) as f: return f.read()
    except FileNotFoundError: return None
def load(d):
    c = configparser.RawConfigParser(strict=False, inline_comment_prefixes=(";", "#"), delimiters=(":", "="))
    def read(p):
        part = []
        for l in open(p).read().split("#*#")[0].splitlines(True):
            m = re.match(r"\[include (.+)\]", l)
            if m:
                c.read_string("".join(part)); part = []
                for g in sorted(glob.glob(os.path.join(os.path.dirname(p), m.group(1)))): read(g)
            else: part.append(l)
        c.read_string("".join(part))
    read(d + "/printer.cfg"); return {s: dict(c[s]) for s in c.sections()}
state = {"dir": "", "restarts": 0}
class Moonraker(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def out(self, code, body=b"{}"): self.send_response(code); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def file(self): return state["dir"] + "/" + urllib.parse.unquote(self.path[len("/server/files/config/"):])
    def do_GET(self):
        if not self.path.startswith("/server/files/config/"): return self.out(200, b'{"result": {"status": {"print_stats": {"state": "standby"}}}}')
        try:
            with open(self.file(), "rb") as f: self.out(200, f.read())
        except FileNotFoundError: self.out(404)
    def do_DELETE(self): os.unlink(self.file()); self.out(200)
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        if "RESTART" in self.path: state["restarts"] += 1; return self.out(200)
        f = {}
        for p in body.split(b"--" + self.headers["Content-Type"].split("boundary=")[1].encode())[1:-1]:
            h, v = p.split(b"\r\n\r\n", 1); f[re.search(rb'name="([^"]+)"', h).group(1).decode()] = v[:-2]
            n = re.search(rb'filename="([^"]+)"', h)
            if n: f["name"] = n.group(1).decode()
        t = os.path.join(state["dir"], f.get("path", b"").decode(), f["name"]); os.makedirs(os.path.dirname(t), exist_ok=True)
        with open(t, "wb") as o: o.write(f["file"])
        self.out(201)
srv = HTTPServer(("127.0.0.1", 0), Moonraker); threading.Thread(target=srv.serve_forever, daemon=True).start()
code = open(APPLY).read().replace(":7125", ":%d" % srv.server_port); tmp = tempfile.mkdtemp() + "/am.py"; open(tmp, "w").write(code)
def local(R, what):
    d = next(where(R, x) for x in (0, 1) if os.path.isdir(where(R, x))); a = [what, d] + (["http://127.0.0.1:8790"] if what == "install" else []); state["dir"] = next(where(R, x) for x in (0, 1) if os.path.isdir(where(R, x)))
    return subprocess.run([sys.executable, tmp] + a, stdout=subprocess.PIPE, universal_newlines=True, check=True).stdout
def remote(R, what):
    state["dir"] = next(where(R, x) for x in (0, 1) if os.path.isdir(where(R, x)))
    return subprocess.run([sys.executable, tmp, what + "-remote", "127.0.0.1"] + (["http://opencreatorsoc.local:8790"] if what == "install" else []), stdout=subprocess.PIPE, universal_newlines=True, check=True).stdout
def bridge(R, what):
    os.makedirs(R + "/tunneled", exist_ok=True); put(R, "tunneled/tunneled.sh", ""); os.chmod(R + "/tunneled/tunneled.sh", 0o755)
    return subprocess.run([sys.executable, BRIDGE], input=json.dumps({"install": "http://opencreatorsbc.local:8790"} if what == "install" else {"remove": True}), env=dict(os.environ, OC_API_BASE_DIR=R), stdout=subprocess.PIPE, universal_newlines=True, check=True).stdout
for kind, run in [("local", local), ("remote", remote)] + ([("bridge", bridge)] if BRIDGE else []):
    for folder in (("api-server", "mode-monitor") if kind == "local" else ("mode-monitor",) if kind == "remote" and FILE == "oc-wled.cfg" else ("api-server",)):
        R, d = make(None, sbc=folder == "mode-monitor", mine="[gcode_macro A]\ngcode: G28\n\n# mine\n[include x.cfg]\n"); mine = get(d, "my-printer.cfg")
        run(R, "install"); old = load(d); inside = "# BEGIN oc-wled" in get(d, "my-printer.cfg")
        put(d, "my-printer.cfg", get(d, "my-printer.cfg").replace("initial_WHITE: 0.0", "initial_WHITE: 0.3")); host(d, folder); old["led chamber_led"]["initial_white"] = "0.3"
        put(d, "%s/%s" % (folder, OTHER), "# Written by OC WLED: x\n[gcode_macro WLED_OLD]\ngcode: G28\n")
        wrong = {"api-server": "mode-monitor", "mode-monitor": "api-server"}[folder]; os.makedirs(d + "/" + wrong); put(d, "%s/%s.cfg" % (wrong, wrong), "# copied from the other machine\n")
        n0 = state["restarts"]; run(R, "install"); n = "%s/%s" % (folder, FILE)
        check("%s, %s: moved, same sections, light kept" % (kind, folder), inside and load(d) == old and get(d, "my-printer.cfg") == mine and get(d, n) and get(d, "%s/%s" % (folder, OTHER)) is None and (kind == "bridge" or state["restarts"] == n0 + 1))
        snap = {f: os.stat(f).st_mtime_ns for f in glob.glob(d + "/**", recursive=True)}; out = run(R, "install")
        check("again: nothing written", "up to date" in out and snap == {f: os.stat(f).st_mtime_ns for f in glob.glob(d + "/**", recursive=True)})
        put(d, "my-printer.cfg", mine + "\n[gcode_macro WLED_ON]\ngcode: M117\n[led chamber_led]\ninitial_WHITE: 0.9\n"); run(R, "install")
        check("the user's own sections win", "WLED_ON]" not in get(d, n) and "chamber_led]" not in get(d, n) and "WLED_OFF]" in get(d, n) and load(d)["led chamber_led"]["initial_white"] == "0.9")
        put(d, "my-printer.cfg", mine); run(R, "remove")
        check("removed", get(d, n) is None and get(d, "my-printer.cfg") == mine and get(d, "%s/%s.cfg" % (folder, folder)))
R, d = make("api-server"); put(d, "printer.cfg", PRINTER.replace("[include plugins/*.cfg]\n", "").replace("[include printer.base", "[include plugins/*.cfg]\n[include printer.base"))
local(R, "install"); check("folder loaded before printer.base.cfg: my-printer.cfg as before", get(d, "api-server/" + FILE) is None and load(d)["led chamber_led"]["initial_white"] == "0.0")
print("all ok" if not bad else "%d FAILED" % bad); sys.exit(bool(bad))
