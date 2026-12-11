import json
import os
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from http.server import BaseHTTPRequestHandler, HTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "app"))
sys.path.insert(0, os.path.join(HERE, ".."))

import config as cfgmod  # noqa: E402
import effects as fx  # noqa: E402
from engine import Engine  # noqa: E402
from moonraker import Status, parse  # noqa: E402
from wled import packets  # noqa: E402
import wled_daemon  # noqa: E402

WHITE, RED = (255, 255, 255), (255, 0, 0)


class Clock:
    def __init__(self):
        self.t = 100.0

    def __call__(self):
        return self.t


def make_engine(**over):
    cfg = cfgmod.defaults()
    for path, value in over.items():
        node = cfg
        keys = path.split("__")
        for k in keys[:-1]:
            node = node[k]
        node[keys[-1]] = value
    clock = Clock()
    return Engine(cfg, clock), clock


def settle(engine, clock, seconds=1.0):
    out = None
    for _ in range(int(seconds / 0.05) + 1):
        clock.t += 0.05
        out = engine.render()
    return out


class Effects(unittest.TestCase):
    def test_gradient_white_to_red(self):
        stops = [WHITE, RED]
        self.assertEqual(fx.gradient(stops, 0), WHITE)
        self.assertEqual(fx.gradient(stops, 1), RED)
        mid = fx.gradient(stops, 0.5)
        self.assertAlmostEqual(mid[0], 255)
        self.assertAlmostEqual(mid[1], 127.5)

    def test_fill_lights_proportionally(self):
        frame = fx.heating_fill(10, 0.5, [WHITE, RED], 1.0)
        self.assertGreater(frame[4][0], 200)
        self.assertEqual(frame[5], (0, 0, 0))

    def test_carriage_peak_and_base(self):
        frame = fx.carriage(65, 30.0, WHITE, WHITE, 0.2, 1.0, 10)
        peak = max(range(65), key=lambda i: frame[i][0])
        self.assertEqual(peak, 30)
        self.assertAlmostEqual(frame[30][0], 255)
        self.assertAlmostEqual(frame[0][0], 51, delta=1)

    def test_packets_split_and_header(self):
        pk = packets([(1, 2, 3)] * 600, 2, offset=0)
        self.assertEqual(len(pk), 2)
        self.assertEqual(pk[0][:4], bytes((4, 2, 0, 0)))
        self.assertEqual(len(pk[0]), 4 + 489 * 3)
        index = 489
        self.assertEqual(pk[1][2:4], bytes((index >> 8, index & 255)))
        self.assertEqual(len(pk[1]), 4 + 111 * 3)
        self.assertEqual(packets([(9, 9, 9)], 1, offset=300)[0][2:4], bytes((1, 44)))


class Config(unittest.TestCase):
    def test_defaults_are_stable(self):
        self.assertEqual(cfgmod.sanitize(cfgmod.defaults()), cfgmod.defaults())

    def test_bad_values_reset(self):
        raw = {"wled": {"host": "a b;rm", "led_count": 99999, "master_brightness": "x"},
               "states": {"heating": {"gradient": ["#zzz"], "mode": "bogus"},
                          "printing": {"tool_colors": ["#fff"]}}, "moonraker_url": "ftp://x"}
        out = cfgmod.sanitize(raw)
        self.assertEqual(out["wled"]["host"], "")
        self.assertEqual(out["wled"]["led_count"], 2000)
        self.assertEqual(out["wled"]["master_brightness"], 255)
        self.assertEqual(out["states"]["heating"]["gradient"], ["#ffffff", "#ff0000"])
        self.assertEqual(out["states"]["heating"]["mode"], "fill")
        self.assertEqual(len(out["states"]["printing"]["tool_colors"]), 4)
        self.assertEqual(out["moonraker_url"], "")

    def test_any_led_count(self):
        for count in (30, 50, 65, 70, 100):
            self.assertEqual(cfgmod.sanitize({"wled": {"led_count": count}})["wled"]["led_count"], count)


def status(**kw):
    s = Status(connected=True)
    s.extruders = {"extruder": (25.0, 0.0)}
    for k, v in kw.items():
        setattr(s, k, v)
    return s


class Logic(unittest.TestCase):
    def test_leds_auto_and_override(self):
        e, c = make_engine()
        self.assertEqual(e.n, 65)
        e.set_detected_leds(100)
        self.assertEqual(e.n, 100)
        e.cfg["wled"]["offset"] = 10
        self.assertEqual(e.n, 90)
        e.cfg["wled"]["led_count"] = 30
        self.assertEqual(e.n, 30)

    def test_heating_goes_white_to_red_then_ready(self):
        e, c = make_engine(states__heating__mode="fade")
        e.update_status(status(print_state="printing", extruders={"extruder": (25.0, 220.0)}))
        state, frame, _ = settle(e, c)
        self.assertEqual(state, "heating")
        cold = frame[0]
        e.update_status(status(print_state="printing", extruders={"extruder": (120.0, 220.0)}))
        _, frame, _ = settle(e, c)
        warm = frame[0]
        e.update_status(status(print_state="printing", extruders={"extruder": (210.0, 220.0)}))
        _, frame, _ = settle(e, c)
        hot = frame[0]
        self.assertGreater(cold[1], warm[1])      # white -> less green/blue
        self.assertGreater(warm[1], hot[1])
        self.assertLess(hot[1], 40)
        e.update_status(status(print_state="printing", extruders={"extruder": (219.0, 220.0)}))
        state, frame, _ = settle(e, c)
        self.assertEqual(state, "ready")
        self.assertAlmostEqual(frame[0][0], 204, delta=2)  # red at 80%
        self.assertEqual(frame[0][1], 0)

    def test_no_heating_effect_mid_print(self):
        e, c = make_engine()
        e.update_status(status(print_state="printing", filament_used=500.0,
                               extruders={"extruder": (150.0, 220.0)}))
        state, _, _ = settle(e, c)
        self.assertEqual(state, "printing")

    def test_bed_heating_uses_bed_gradient(self):
        e, c = make_engine(states__heating__mode="fade")
        e.update_status(status(print_state="printing", bed=(30.0, 60.0)))
        e.update_status(status(print_state="printing", bed=(40.0, 60.0)))
        state, frame, _ = settle(e, c)
        self.assertEqual(state, "heating")
        self.assertGreater(frame[0][0], frame[0][2] + 40)   # orange-ish, not white
        e.update_status(status(print_state="printing", bed=(59.0, 60.0)))
        self.assertEqual(settle(e, c)[0], "ready")

    def test_carriage_follows_x(self):
        e, c = make_engine()
        n = 65
        peaks = []
        for x in (0.0, 125.0, 250.0):
            e.update_status(status(print_state="printing", filament_used=10.0, pos=(x, 100.0, 5.0),
                                   axis_min=(0, 0, 0), axis_max=(250, 250, 250)))
            _, frame, _ = settle(e, c, 2.0)
            peaks.append(max(range(n), key=lambda i: frame[i][0]))
        self.assertLess(peaks[0], 3)
        self.assertAlmostEqual(peaks[1], 32, delta=2)
        self.assertGreater(peaks[2], n - 4)

    def test_three_virtual_carriage_segments_follow_x_and_y(self):
        e, c = make_engine(states__printing__segments_enabled=True,
                           states__printing__segments__x1__start=0,
                           states__printing__segments__x1__count=20,
                           states__printing__segments__y__start=22,
                           states__printing__segments__y__count=20,
                           states__printing__segments__x2__start=44,
                           states__printing__segments__x2__count=20)
        n = 65
        e.update_status(status(print_state="printing", filament_used=10.0, pos=(0.0, 0.0, 5.0),
                               axis_min=(0, 0, 0), axis_max=(250, 250, 250)))
        _, frame, _ = settle(e, c, 2.0)
        peak = lambda a, b: max(range(a, b), key=lambda i: frame[i][0])
        self.assertLess(peak(0, 20), 3)
        self.assertLess(peak(22, 42), 25)
        self.assertLess(peak(44, 64), 47)

    def test_virtual_y_segment_tracks_y_while_both_x_segments_track_x(self):
        e, c = make_engine(states__printing__segments_enabled=True,
                           states__printing__segments__x1__start=0,
                           states__printing__segments__x1__count=20,
                           states__printing__segments__y__start=22,
                           states__printing__segments__y__count=20,
                           states__printing__segments__x2__start=44,
                           states__printing__segments__x2__count=20)
        e.update_status(status(print_state="printing", filament_used=10.0, pos=(0.0, 250.0, 5.0),
                               axis_min=(0, 0, 0), axis_max=(250, 250, 250)))
        _, frame, _ = settle(e, c, 2.0)
        self.assertLess(max(range(0, 20), key=lambda i: frame[i][0]), 3)
        self.assertGreater(max(range(22, 42), key=lambda i: frame[i][0]), 38)
        self.assertLess(max(range(44, 64), key=lambda i: frame[i][0]), 47)

    def test_three_virtual_segments_share_x_reverse_but_y_is_independent(self):
        e, c = make_engine(states__printing__segments_enabled=True,
                           states__printing__reverse_x=True,
                           states__printing__reverse_y=False,
                           states__printing__segments__x1__start=0,
                           states__printing__segments__x1__count=20,
                           states__printing__segments__y__start=22,
                           states__printing__segments__y__count=20,
                           states__printing__segments__x2__start=44,
                           states__printing__segments__x2__count=20)
        e.update_status(status(print_state="printing", filament_used=10.0, pos=(0.0, 0.0, 5.0),
                               axis_min=(0, 0, 0), axis_max=(250, 250, 250)))
        _, frame, _ = settle(e, c, 2.0)
        self.assertGreater(max(range(0, 20), key=lambda i: frame[i][0]), 16)
        self.assertLess(max(range(22, 42), key=lambda i: frame[i][0]), 25)
        self.assertGreater(max(range(44, 64), key=lambda i: frame[i][0]), 60)

    def test_segment_motion_simulation_x_y_and_diagonal(self):
        def configured_engine():
            e, c = make_engine(states__printing__segments_enabled=True,
                               states__printing__segments__x1__start=0,
                               states__printing__segments__x1__count=20,
                               states__printing__segments__y__start=22,
                               states__printing__segments__y__count=20,
                               states__printing__segments__x2__start=44,
                               states__printing__segments__x2__count=20)
            return e, c

        def peak(frame, start, count=20):
            return max(range(start, start + count), key=lambda i: frame[i][0])

        # X test: X1/X2 travel to the far end; Y stays at its midpoint.
        e, c = configured_engine()
        e.set_override("printing", seconds=30, motion="x")
        c.t += 3.0
        _, frame, _ = e.render()
        self.assertGreater(peak(frame, 0), 16)
        self.assertGreater(peak(frame, 44), 60)
        self.assertTrue(30 <= peak(frame, 22) <= 33)
        c.t += 3.0
        _, frame, _ = e.render()
        self.assertLess(peak(frame, 0), 3)
        self.assertLess(peak(frame, 44), 47)

        # Y test: only the central segment travels.
        e, c = configured_engine()
        e.set_override("printing", seconds=30, motion="y")
        c.t += 3.0
        _, frame, _ = e.render()
        self.assertTrue(8 <= peak(frame, 0) <= 11)
        self.assertGreater(peak(frame, 22), 38)
        self.assertTrue(52 <= peak(frame, 44) <= 55)
        c.t += 3.0
        _, frame, _ = e.render()
        self.assertLess(peak(frame, 22), 25)

        # Diagonal test: all three segments reach the far end together.
        e, c = configured_engine()
        e.set_override("printing", seconds=30, motion="diagonal")
        c.t += 3.0
        _, frame, _ = e.render()
        self.assertGreater(peak(frame, 0), 16)
        self.assertGreater(peak(frame, 22), 38)
        self.assertGreater(peak(frame, 44), 60)
        c.t += 3.0
        _, frame, _ = e.render()
        self.assertLess(peak(frame, 0), 3)
        self.assertLess(peak(frame, 22), 25)
        self.assertLess(peak(frame, 44), 47)

        with self.assertRaises(ValueError):
            e.set_override("printing", seconds=30, motion="z")

    def test_invert_and_range(self):
        e, c = make_engine(states__printing__invert=True)
        e.update_status(status(print_state="printing", filament_used=10.0, pos=(0.0, 0.0, 5.0),
                               axis_min=(0, 0, 0), axis_max=(250, 250, 250)))
        _, frame, _ = settle(e, c, 2.0)
        self.assertGreater(max(range(65), key=lambda i: frame[i][0]), 60)

    def test_tool_colors(self):
        e, c = make_engine(states__printing__use_tool_colors=True)
        e.update_status(status(print_state="printing", filament_used=10.0, active_extruder="extruder1",
                               pos=(125.0, 0.0, 5.0)))
        _, frame, _ = settle(e, c, 2.0)
        r, g, b = frame[32]
        self.assertGreater(g, r)  # tool 1 is green (#34c759)

    def test_complete_then_cooldown_then_idle(self):
        e, c = make_engine()
        e.update_status(status(print_state="printing", filament_used=50.0))
        settle(e, c)
        e.update_status(status(print_state="complete", extruders={"extruder": (200.0, 0.0)}))
        self.assertEqual(settle(e, c)[0], "complete")
        c.t += 40
        self.assertEqual(settle(e, c)[0], "cooldown")
        e.update_status(status(print_state="complete", extruders={"extruder": (30.0, 0.0)}))
        self.assertEqual(settle(e, c)[0], "idle")

    def test_pause_cancel_error_offline(self):
        e, c = make_engine()
        e.update_status(status(print_state="paused", filament_used=5.0))
        self.assertEqual(settle(e, c)[0], "paused")
        e.update_status(status(print_state="cancelled"))
        self.assertEqual(settle(e, c)[0], "cancelled")
        e.update_status(status(klippy="shutdown"))
        self.assertEqual(settle(e, c)[0], "error")
        e.update_status(Status(connected=False))
        self.assertEqual(settle(e, c)[0], "idle")

    def test_disabled_state_uses_fallback(self):
        hot = status(print_state="printing", extruders={"extruder": (25.0, 220.0)})
        # strip off
        e, c = make_engine(states__heating__enabled=False)
        e.update_status(hot)
        st, frame, _ = settle(e, c)
        self.assertEqual(st, "heating")
        self.assertTrue(all(px == (0, 0, 0) for px in frame))
        # fixed colour at 50 %
        e, c = make_engine(states__heating__enabled=False, states__heating__fallback_off=False,
                           states__heating__fallback_color="#ff0000", states__heating__fallback_brightness=50)
        e.update_status(hot)
        st, frame, _ = settle(e, c)
        self.assertTrue(120 <= frame[0][0] <= 135 and frame[0][1] == 0)
        # test button still shows the real effect
        e.set_override("heating", 0.5, 10)
        st, frame, _ = settle(e, c, 0.6)
        self.assertTrue(any(px[1] > 0 for px in frame))

    def test_disabled_printing_idle(self):
        e, c = make_engine(states__printing__enabled=False, states__idle__enabled=False)
        e.update_status(status(print_state="printing", filament_used=5.0))
        self.assertTrue(all(px == (0, 0, 0) for px in settle(e, c)[1]))
        e.update_status(status())
        self.assertTrue(all(px == (0, 0, 0) for px in settle(e, c)[1]))

    def test_idle_power_off(self):
        e, c = make_engine(wled__idle_power_off_min=1)
        e.update_status(status())
        self.assertTrue(settle(e, c, 1.0)[2])
        c.t += 61
        self.assertFalse(settle(e, c, 0.2)[2])
        e.update_status(status(print_state="paused", filament_used=5.0))
        self.assertTrue(settle(e, c, 0.2)[2])

    def test_override_test_mode(self):
        e, c = make_engine()
        e.update_status(status())
        e.set_override("heating", 1.0, 5)
        self.assertEqual(settle(e, c)[0], "heating")
        c.t += 10
        self.assertEqual(settle(e, c)[0], "idle")
        with self.assertRaises(ValueError):
            e.set_override("nope")

    def test_parse_moonraker(self):
        s = parse({"webhooks": {"state": "ready"}, "print_stats": {"state": "printing", "filament_used": 3},
                   "virtual_sdcard": {"progress": 0.25}, "extruder": {"temperature": 200.04, "target": 220},
                   "extruder2": {"temperature": 30, "target": 0}, "heater_bed": {"temperature": 60, "target": 60},
                   "toolhead": {"extruder": "extruder", "position": [1, 2, 3, 4],
                                "axis_minimum": [0, 0, 0, 0], "axis_maximum": [250, 260, 270, 0]},
                   "motion_report": {"live_position": [10, 20, 30, 0]}})
        self.assertEqual(s.pos, (10.0, 20.0, 30.0))
        self.assertEqual(s.axis_max, (250.0, 260.0, 270.0))
        self.assertEqual(sorted(s.extruders), ["extruder", "extruder2"])
        self.assertEqual(s.bed, (60.0, 60.0))


class FakeMoonraker:
    def __init__(self):
        self.status = {"webhooks": {"state": "ready"}, "print_stats": {"state": "standby", "filament_used": 0},
                       "extruder": {"temperature": 25, "target": 0}, "heater_bed": {"temperature": 25, "target": 0},
                       "toolhead": {"extruder": "extruder", "position": [0, 0, 0, 0],
                                    "axis_minimum": [0, 0, 0, 0], "axis_maximum": [250, 250, 250, 0]}}
        outer = self

        class H(BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def do_GET(self):
                if self.path.startswith("/printer/objects/list"):
                    body = {"result": {"objects": list(outer.status)}}
                else:
                    body = {"result": {"status": outer.status}}
                raw = json.dumps(body).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

        self.http = HTTPServer(("127.0.0.1", 0), H)
        self.port = self.http.server_address[1]
        threading.Thread(target=self.http.serve_forever, daemon=True).start()


class EndToEnd(unittest.TestCase):
    def test_daemon_streams_to_wled_and_serves_api(self):
        import socket
        sys.path.insert(0, os.path.join(HERE, ".."))
        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        udp.bind(("127.0.0.1", 0))
        udp.settimeout(0.5)
        states = []

        class W(BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def do_GET(self):
                raw = json.dumps({"name": "WLED-test", "ver": "0.15.0", "leds": {"count": 70}}).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

            def do_POST(self):
                states.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
                self.send_response(200)
                self.send_header("Content-Length", "2")
                self.end_headers()
                self.wfile.write(b"{}")

        http = HTTPServer(("127.0.0.1", 0), W)
        threading.Thread(target=http.serve_forever, daemon=True).start()
        moon = FakeMoonraker()
        web = os.path.join(HERE, "..", "web")
        with tempfile.TemporaryDirectory() as tmp:
            d = wled_daemon.Daemon(tmp, os.path.abspath(web))
            d.link._url = lambda host, path: "http://127.0.0.1:%d%s" % (http.server_address[1], path)
            d.set_config({"wled": {"host": "127.0.0.1", "udp_port": udp.getsockname()[1]},
                          "moonraker_url": "http://127.0.0.1:%d" % moon.port,
                          "engine": {"fps": 20, "poll_ms": 250, "poll_fast_ms": 100}})
            server = wled_daemon.ThreadingHTTPServer(("127.0.0.1", 0), wled_daemon.make_handler(d))
            threading.Thread(target=server.serve_forever, daemon=True).start()
            for target in (d.poll_loop, d.control_loop, d.render_loop):
                threading.Thread(target=target, daemon=True).start()
            base = "http://127.0.0.1:%d" % server.server_address[1]
            try:
                data = udp.recv(4096)
                self.assertEqual(data[0], 4)
                self.assertEqual((len(data) - 4) % 3, 0)
                time.sleep(1.2)
                st = json.load(urllib.request.urlopen(base + "/api/status"))
                self.assertTrue(st["wled"]["ok"])
                self.assertEqual(st["wled"]["count"], 70)
                self.assertEqual(st["n"], 70)           # auto LED count from WLED
                self.assertEqual(len(st["frame"]), 70 * 6)
                self.assertTrue(st["moonraker"]["connected"])
                self.assertIn({"on": True, "bri": 255}, states)
                # printer starts heating: strip follows
                moon.status["print_stats"]["state"] = "printing"
                moon.status["extruder"] = {"temperature": 150, "target": 220}
                time.sleep(1.0)
                st = json.load(urllib.request.urlopen(base + "/api/status"))
                self.assertEqual(st["state"], "heating")
                # test button
                req = urllib.request.Request(base + "/api/test", data=b'{"state":"paused"}', method="POST")
                self.assertEqual(json.load(urllib.request.urlopen(req))["ok"], True)
                time.sleep(0.8)
                st = json.load(urllib.request.urlopen(base + "/api/status"))
                self.assertEqual((st["state"], st["testing"]), ("paused", True))
                # carriage motion test modes are accepted and validated by the API
                post = lambda path, body: json.load(urllib.request.urlopen(
                    urllib.request.Request(base + path, data=json.dumps(body).encode(), method="POST")))
                self.assertTrue(post("/api/test", {"state": "printing", "motion": "diagonal",
                                                    "seconds": 30})["ok"])
                self.assertEqual(d.engine.override["motion"], "diagonal")
                bad_motion = urllib.request.Request(
                    base + "/api/test", data=b'{"state":"printing","motion":"z"}', method="POST")
                with self.assertRaises(urllib.error.HTTPError) as ctx:
                    urllib.request.urlopen(bad_motion)
                self.assertEqual(ctx.exception.code, 400)
                # config roundtrip + validation
                req = urllib.request.Request(base + "/api/config", data=json.dumps(
                    {"wled": {"host": "127.0.0.1", "led_count": 50}}).encode(), method="POST")
                self.assertEqual(json.load(urllib.request.urlopen(req))["config"]["wled"]["led_count"], 50)
                self.assertEqual(wled_daemon.cfgmod.load(os.path.join(tmp, "config.json"))["wled"]["led_count"], 50)
                # manual power + brightness (macros / web page)
                post = lambda path, body: json.load(urllib.request.urlopen(
                    urllib.request.Request(base + path, data=json.dumps(body).encode(), method="POST")))
                self.assertEqual(post("/api/power", {"on": "off"})["on"], False)
                time.sleep(1.0)
                st = json.load(urllib.request.urlopen(base + "/api/status"))
                self.assertTrue(st["wled"]["manual_off"])
                self.assertIn({"on": False}, states)
                self.assertTrue(json.load(open(os.path.join(tmp, "state.json")))["off"])
                self.assertEqual(post("/api/power", {"on": "toggle"})["on"], True)
                post("/api/brightness", {"value": 50})
                time.sleep(1.0)
                st = json.load(urllib.request.urlopen(base + "/api/status"))
                self.assertEqual((st["wled"]["manual_off"], st["wled"]["brightness"]), (False, 50))
                self.assertIn({"on": True, "bri": 128}, states)
                # check endpoint rejects non-LAN and bad hosts
                for host, ok in (("8.8.8.8", False), ("a b", False)):
                    req = urllib.request.Request(base + "/api/wled/check",
                                                 data=json.dumps({"host": host}).encode(), method="POST")
                    self.assertEqual(json.load(urllib.request.urlopen(req))["ok"], ok)
                # static page, 404, oversized body
                self.assertIn(b"OpenCreator", urllib.request.urlopen(base + "/").read())
                with self.assertRaises(urllib.error.HTTPError) as ctx:
                    urllib.request.urlopen(base + "/../app/config.py")
                self.assertEqual(ctx.exception.code, 404)
            finally:
                d.stop.set()
                server.shutdown()


if __name__ == "__main__":
    unittest.main()
