#!/usr/bin/env python3
import json
from http.server import BaseHTTPRequestHandler, HTTPServer
import subprocess
import threading

STATUS = {
    "webhooks": {"state": "ready"},
    "print_stats": {"state": "printing", "filament_used": 12.3},
    "virtual_sdcard": {"progress": 0.5},
    "toolhead": {"homed_axes": "xyz", "extruder": "extruder1", "position": [128, 90, 2]},
    "motion_report": {"live_position": [128, 90, 2], "live_velocity": 12.0},
    "heater_bed": {"temperature": 58, "target": 60},
    "led chamber_led": {"color_data": [[0.1, 0.2, 0.3, 0.4]]},
    "extruder": {"temperature": 210, "target": 210},
    "extruder1": {"temperature": 215, "target": 220},
}

class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *_):
        pass
    def reply(self, obj):
        data = json.dumps(obj).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)
    def do_GET(self):
        if self.path == "/printer/objects/list":
            data = json.dumps({"result": {"objects": list(STATUS)}}).encode()
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Connection", "close")
            self.end_headers()
            for part in (data[:17], data[17:]):
                self.wfile.write((format(len(part), "x") + "\r\n").encode() + part + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        elif self.path.startswith("/printer/objects/query?"):
            self.reply({"result": {"status": STATUS}})
        else:
            self.send_error(404)
    def do_POST(self):
        self.server.gcode_body = self.rfile.read(int(self.headers.get("Content-Length", "0"))).decode()
        self.reply({"result": {}})

server = HTTPServer(("127.0.0.1", 17125), Handler)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
try:
    subprocess.run(["./test_moonraker"], check=True)
    assert server.gcode_body == "script=SET_LED+LED%3Dchamber_led+RED%3D0"
finally:
    server.shutdown()
    server.server_close()
