#!/usr/bin/env python3
"""OpenCreator WLED: printer state -> WLED strip, with a settings web page."""
import argparse
import json
import mimetypes
import os
import signal
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import config as cfgmod  # noqa: E402
import effects as fx  # noqa: E402
from engine import TEST_STATES, Engine  # noqa: E402
from moonraker import MoonrakerClient  # noqa: E402
from netutil import is_lan  # noqa: E402
from wled import WledLink  # noqa: E402

VERSION = "0.3.0"
MAX_BODY = 64 * 1024
INFO_EVERY = 15.0


def log(message):
    print("[OpenCreator WLED] " + message, flush=True)


class Daemon:
    def __init__(self, data_dir, web_dir):
        self.cfg_path = os.path.join(data_dir, "config.json")
        self.state_path = os.path.join(data_dir, "state.json")
        try:
            with open(self.state_path, encoding="utf-8") as handle:
                self.manual_off = bool(json.load(handle).get("off", False))
        except (OSError, ValueError, AttributeError):
            self.manual_off = False
        self.web_dir = web_dir
        self.cfg = cfgmod.load(self.cfg_path)
        self.engine = Engine(self.cfg)
        self.link = WledLink()
        self.moon = MoonrakerClient(lambda: self.cfg["moonraker_url"])
        self.stop = threading.Event()
        self.wake = threading.Event()
        self.moon_status = self.engine.status
        self.info = None
        self.info_ok = False
        self.last_info = 0.0
        self.desired_power = True
        self.applied_power = None
        self.applied_master = None
        self.last_payload = None
        self.last_send = 0.0
        self.sent_ok = False
        self.chamber_led_state_path = os.path.join(data_dir, "chamber_led_state.json")
        self.chamber_led_active = False
        self.chamber_led_saved = None
        self.chamber_led_prev_pos = None
        self.chamber_led_last_motion = 0.0
        try:
            with open(self.chamber_led_state_path, encoding="utf-8") as handle:
                saved = json.load(handle)
            color = saved.get("color")
            if saved.get("active") and isinstance(color, list) and len(color) == 4:
                self.chamber_led_saved = tuple(float(v) for v in color)
                self.chamber_led_active = True
                log("restored saved chamber_led state")
        except (OSError, ValueError, TypeError, AttributeError):
            pass

    # ----- configuration -------------------------------------------------------
    def set_config(self, raw):
        new = cfgmod.sanitize(raw)
        old_host = self.cfg["wled"]["host"]
        cfgmod.save(self.cfg_path, new)
        self.cfg = new
        self.engine.set_config(new)
        if new["wled"]["host"] != old_host:
            self.info, self.info_ok, self.last_info = None, False, 0.0
            self.engine.set_detected_leds(0)
        self.applied_power = self.applied_master = None
        self.wake.set()
        return new

    def set_power(self, on):
        """Manual on/off (survives restarts); off keeps the strip dark whatever the printer does."""
        self.manual_off = not on
        try:
            os.makedirs(os.path.dirname(self.state_path), exist_ok=True)
            tmp = self.state_path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as handle:
                json.dump({"off": self.manual_off}, handle)
            os.replace(tmp, self.state_path)
        except OSError as exc:
            log("cannot save power state: %s" % exc)
        self.wake.set()

    def set_brightness(self, percent):
        """Master brightness in percent (1-100), stored as WLED's 1-255."""
        percent = min(100.0, max(1.0, float(percent)))
        new = json.loads(json.dumps(self.cfg))
        new["wled"]["master_brightness"] = max(1, round(percent * 255 / 100))
        self.set_config(new)

    # ----- worker threads ------------------------------------------------------------
    def _save_chamber_led_state(self):
        if self.chamber_led_saved is None:
            try:
                os.unlink(self.chamber_led_state_path)
            except OSError:
                pass
            return
        tmp = self.chamber_led_state_path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as handle:
            json.dump({"active": True, "color": list(self.chamber_led_saved)}, handle)
        os.replace(tmp, self.chamber_led_state_path)

    def _update_chamber_led(self, status, now):
        if not status.connected:
            return

        moving = status.live_velocity > 0.1
        pos = status.pos
        if pos is not None:
            previous = self.chamber_led_prev_pos
            if previous is not None and any(
                abs(a - b) > 0.05 for a, b in zip(pos[:3], previous[:3])
            ):
                moving = True
            self.chamber_led_prev_pos = pos

        if moving:
            self.chamber_led_last_motion = now

        active = (
            status.print_state in ("printing", "paused")
            or now - self.chamber_led_last_motion < 1.5
        )

        if active and not self.chamber_led_active:
            color = status.chamber_led_color
            if color is None:
                return
            self.chamber_led_saved = color
            self.chamber_led_active = True
            try:
                self._save_chamber_led_state()
            except OSError as exc:
                self.chamber_led_saved = None
                self.chamber_led_active = False
                log("cannot save chamber_led state: %s" % exc)
                return
            if self.moon.run_script(
                "SET_LED LED=chamber_led RED=0 GREEN=0 BLUE=0 WHITE=0"
            ):
                log("chamber_led switched off")
            else:
                self.chamber_led_active = False
                self.chamber_led_saved = None
                self._save_chamber_led_state()

        elif (active and self.chamber_led_active
              and status.chamber_led_color is not None
              and any(v > 0.001 for v in status.chamber_led_color)):
            if self.moon.run_script(
                "SET_LED LED=chamber_led RED=0 GREEN=0 BLUE=0 WHITE=0"
            ):
                log("chamber_led switched off after daemon restart")

        elif not active and self.chamber_led_active and self.chamber_led_saved is not None:
            r, g, b, w = self.chamber_led_saved
            script = (
                "SET_LED LED=chamber_led RED={:.5f} GREEN={:.5f} "
                "BLUE={:.5f} WHITE={:.5f}"
            ).format(r, g, b, w)
            if self.moon.run_script(script):
                self.chamber_led_active = False
                self.chamber_led_saved = None
                self._save_chamber_led_state()
                log("chamber_led restored")

    def poll_loop(self):
        while not self.stop.is_set():
            status = self.moon.fetch()
            self.moon_status = status
            self._update_chamber_led(status, time.monotonic())
            self.engine.update_status(status)
            interval_ms = self.engine.poll_interval_ms()
            self.stop.wait(interval_ms / 1000.0)

    def control_loop(self):
        """WLED JSON API: LED count detection, power and master brightness."""
        while not self.stop.is_set():
            self.wake.wait(0.5)
            self.wake.clear()
            wled = self.cfg["wled"]
            host = wled["host"]
            if not host or not self.cfg["enabled"]:
                continue
            now = time.monotonic()
            if now - self.last_info >= INFO_EVERY:
                self.last_info = now
                try:
                    self.info = self.link.fetch_info(host)
                    if not self.info_ok:
                        log("WLED connected: %s (%s LEDs)" % (
                            self.info.get("name"), self.info.get("leds", {}).get("count")))
                        self.applied_power = self.applied_master = None
                    self.info_ok = True
                    self.engine.set_detected_leds(self.info.get("leds", {}).get("count", 0))
                except Exception as exc:
                    if self.info_ok:
                        log("WLED unreachable: %s" % exc)
                    self.info_ok = False
                    self.last_info = now - INFO_EVERY + 2.0   # retry in ~2 s, not 15
            if not self.info_ok:
                continue
            power, master = self.desired_power, wled["master_brightness"]
            if power != self.applied_power or (power and master != self.applied_master):
                state = {"on": True, "bri": master, "lor": 0, "live": False} if power else {"on": False}
                try:
                    self.link.post_state(host, state)
                    self.applied_power = power
                    self.applied_master = master if power else self.applied_master
                except Exception as exc:
                    log("WLED state change failed: %s" % exc)
                    self.info_ok = False

    def render_loop(self):
        while not self.stop.is_set():
            started = time.monotonic()
            state, frame, power = self.engine.render()
            power = power and not self.manual_off
            if power != self.desired_power:
                self.desired_power = power
                self.wake.set()
            wled = self.cfg["wled"]
            if self.cfg["enabled"] and wled["host"] and power:
                out = frame[::-1] if wled["reverse"] else frame
                payload = fx.to_bytes(out)
                now = time.monotonic()
                if payload != self.last_payload or now - self.last_send >= 0.5:
                    self.sent_ok = self.link.send(wled["host"], wled["udp_port"], out, 255, wled["offset"])
                    self.last_payload, self.last_send = payload, now
            fps = self.cfg["engine"]["fps"]
            self.stop.wait(max(0.0, 1.0 / fps - (time.monotonic() - started)))

    def release(self):
        """Keep the last realtime frame active when the daemon stops."""
        wled = self.cfg["wled"]
        if wled["host"] and self.engine._out:
            out = self.engine._out[::-1] if wled["reverse"] else self.engine._out
            self.link.send(wled["host"], wled["udp_port"], out, 255, wled["offset"])

    # ----- status for the web page -------------------------------------------------------
    def status(self):
        s = self.moon_status
        hottest = max(((t, g) for t, g in s.extruders.values()), default=(0.0, 0.0),
                      key=lambda pair: (pair[1], pair[0]))
        frame = self.engine._out or []
        info = self.info or {}
        address = self.link.address
        return {
            "version": VERSION,
            "enabled": self.cfg["enabled"],
            "state": self.engine.state,
            "n": self.engine.n,
            "frame": fx.to_bytes(frame).hex(),
            "testing": self.engine.override is not None,
            "test_motion": (self.engine.override or {}).get("motion"),
            "printer": {
                "connected": s.connected, "klippy": s.klippy, "print_state": s.print_state,
                "progress": round(s.progress, 3), "hotend": hottest, "bed": s.bed,
                "active_extruder": s.active_extruder,
            },
            "moonraker": {"url": self.moon.url, "connected": s.connected},
            "wled": {
                "host": self.cfg["wled"]["host"],
                "ip": address.compressed if address else "",
                "ok": self.info_ok,
                "name": info.get("name", ""),
                "version": info.get("ver", ""),
                "count": info.get("leds", {}).get("count", 0),
                "power": self.applied_power,
                "manual_off": self.manual_off,
                "brightness": round(self.cfg["wled"]["master_brightness"] * 100 / 255),
            },
        }

    def check_wled(self, host):
        if not cfgmod.HOST_RE.match(host or ""):
            return {"ok": False, "error": "invalid host"}
        probe = WledLink()
        try:
            address = probe.ip(host)
            if address is None:
                return {"ok": False, "error": "cannot resolve " + host}
            if not is_lan(address):
                return {"ok": False, "error": "not a local network address"}
            try:
                info = probe.fetch_info(host, timeout=4.0)
            except Exception as exc:
                return {"ok": False, "error": str(exc), "ip": address.compressed}
        finally:
            probe.sock.close()
        return {"ok": True, "ip": address.compressed, "name": info.get("name", ""),
                "version": info.get("ver", ""), "count": info.get("leds", {}).get("count", 0)}


def make_handler(daemon):
    class Handler(BaseHTTPRequestHandler):
        server_version = "OCWLED/" + VERSION

        def log_message(self, *_args):
            pass

        def _send(self, code, body, ctype="application/json"):
            if not isinstance(body, bytes):
                body = json.dumps(body).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _body(self):
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                length = 0
            if length < 0 or length > MAX_BODY:
                raise ValueError("body too large")
            raw = self.rfile.read(length) if length else b"{}"
            data = json.loads(raw or b"{}")
            if not isinstance(data, dict):
                raise ValueError("object expected")
            return data

        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path == "/api/status":
                return self._send(200, daemon.status())
            if path == "/api/config":
                return self._send(200, {"config": daemon.cfg, "defaults": cfgmod.DEFAULTS,
                                        "test_states": list(TEST_STATES)})
            if path in ("/", "/index.html"):
                path = "/index.html"
            target = os.path.normpath(os.path.join(daemon.web_dir, path.lstrip("/")))
            if target.startswith(daemon.web_dir + os.sep) and os.path.isfile(target):
                with open(target, "rb") as handle:
                    ctype = mimetypes.guess_type(target)[0] or "application/octet-stream"
                    return self._send(200, handle.read(), ctype)
            self._send(404, {"error": "not found"})

        def do_POST(self):
            path = self.path.split("?", 1)[0]
            try:
                data = self._body()
                if path == "/api/config":
                    return self._send(200, {"config": daemon.set_config(data)})
                if path == "/api/wled/check":
                    return self._send(200, daemon.check_wled(str(data.get("host", "")).strip()))
                if path == "/api/test":
                    progress = data.get("progress")
                    if progress is not None:
                        progress = fx.clamp(float(progress))
                    motion = data.get("motion")
                    if motion not in (None, "x", "y", "diagonal"):
                        raise ValueError("unknown carriage test motion")
                    daemon.engine.set_override(str(data.get("state", "")), progress,
                                               min(120.0, max(1.0, float(data.get("seconds", 20)))),
                                               motion=motion)
                    return self._send(200, {"ok": True})
                if path == "/api/power":
                    on = data.get("on")
                    if on is None or on == "toggle":
                        on = daemon.manual_off
                    daemon.set_power(on in (True, 1, "1", "true", "on"))
                    return self._send(200, {"ok": True, "on": not daemon.manual_off})
                if path == "/api/brightness":
                    daemon.set_brightness(float(data.get("value")))
                    return self._send(200, {"ok": True})
                if path == "/api/test/stop":
                    daemon.engine.clear_override()
                    return self._send(200, {"ok": True})
            except (ValueError, TypeError, json.JSONDecodeError) as exc:
                return self._send(400, {"error": str(exc)})
            self._send(404, {"error": "not found"})

    return Handler


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--data-dir", default="/usr/data/opencreator/oc_wled_data")
    parser.add_argument("--port", type=int, default=8790)
    parser.add_argument("--bind", default="0.0.0.0")
    args = parser.parse_args()
    web_dir = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "web")
    daemon = Daemon(args.data_dir, web_dir)

    for target in (daemon.poll_loop, daemon.control_loop, daemon.render_loop):
        threading.Thread(target=target, daemon=True).start()
    server = ThreadingHTTPServer((args.bind, args.port), make_handler(daemon))
    server.daemon_threads = True

    def shutdown(*_args):
        threading.Thread(target=server.shutdown, daemon=True).start()

    signal.signal(signal.SIGTERM, shutdown)
    signal.signal(signal.SIGINT, shutdown)
    log("Web page on port %d" % args.port)
    try:
        server.serve_forever()
    finally:
        daemon.stop.set()
        daemon.release()
        log("Stopped")


if __name__ == "__main__":
    main()
