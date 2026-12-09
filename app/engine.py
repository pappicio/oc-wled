"""Decides the LED state from printer status and draws the frame."""
import math
import threading
import time

import effects as fx
from effects import hex_to_rgb
from moonraker import Status

FADE_S = 0.5          # cross-fade between states
HEAT_TOL = 2.0        # degrees below target still counted as "heating"
DEFAULT_LEDS = 65
TEST_STATES = ("idle", "heating", "heating_bed", "ready", "printing", "paused",
               "complete", "cancelled", "cooldown", "error")


class Engine:
    def __init__(self, cfg, clock=time.monotonic):
        self.lock = threading.RLock()
        self.cfg = cfg
        self.clock = clock
        self.status = Status()
        self.detected_leds = 0
        self.override = None
        self.state = "idle"
        self._prev_print_state = None
        self._timer = None          # (state, until)
        self._heat_start = {}
        self._heat_prev = {}
        self._cool_peak = 0.0
        self._cooling = False
        self._pos = None
        self._last = None
        self._key = None
        self._fade_from = None
        self._fade_t0 = 0.0
        self._out = None
        self._idle_since = None

    # ----- configuration / input -------------------------------------------------
    def set_config(self, cfg):
        with self.lock:
            self.cfg = cfg

    def set_detected_leds(self, count):
        with self.lock:
            self.detected_leds = int(count or 0)

    @property
    def n(self):
        with self.lock:
            wled = self.cfg["wled"]
            if wled["led_count"] > 0:
                return wled["led_count"]
            if self.detected_leds > 0:
                return max(1, self.detected_leds - wled["offset"])
            return DEFAULT_LEDS

    def update_status(self, status):
        with self.lock:
            self.status = status
            if status.connected:
                self._track_heaters(status)

    def set_override(self, state, progress=None, seconds=20.0):
        if state not in TEST_STATES:
            raise ValueError("unknown state")
        with self.lock:
            self.override = {"state": state, "progress": progress,
                             "start": self.clock(), "until": self.clock() + float(seconds)}

    def clear_override(self):
        with self.lock:
            self.override = None

    def wants_fast_poll(self):
        with self.lock:
            return self.state == "printing" and \
                self.cfg["states"]["printing"]["effect"] in ("carriage", "carriage_progress")

    # ----- heaters ------------------------------------------------------------------
    def _track_heaters(self, status):
        heaters = dict(status.extruders)
        heaters["heater_bed"] = status.bed
        for name, (temp, target) in heaters.items():
            previous = self._heat_prev.get(name, 0.0)
            if target > 0 and previous <= 0:
                self._heat_start[name] = min(temp, target - 10.0)
            if target <= 0:
                self._heat_start.pop(name, None)
            self._heat_prev[name] = target

    def _heat_progress(self, name, temp, target):
        start = self._heat_start.get(name, 20.0)
        return fx.clamp((temp - start) / max(5.0, target - start))

    def _heating(self, status):
        """("hotend"|"bed", progress), ("ready", 1.0) or None."""
        bed_on = self.cfg["states"]["heating"]["bed_enabled"]
        hot = [(n, t, g) for n, (t, g) in status.extruders.items() if g > 0]
        pending = [(n, t, g) for n, t, g in hot if t < g - HEAT_TOL]
        if pending:
            name, temp, target = min(pending, key=lambda x: self._heat_progress(*x))
            return ("hotend", self._heat_progress(name, temp, target))
        bed_temp, bed_target = status.bed
        if bed_on and bed_target > 0:
            if bed_temp < bed_target - HEAT_TOL:
                return ("bed", self._heat_progress("heater_bed", bed_temp, bed_target))
            return ("ready", 1.0)
        if hot:
            return ("ready", 1.0)
        return None

    # ----- state machine -----------------------------------------------------------
    def _enabled(self, name):
        return self.cfg["states"][name].get("enabled", True)

    def _decide(self, now):
        states = self.cfg["states"]
        ov = self.override
        if ov and now >= ov["until"]:
            self.override = ov = None
        if ov:
            name = ov["state"]
            progress = ov["progress"]
            if progress is None:
                progress = ((now - ov["start"]) % 8.0) / 8.0
            if name == "heating":
                return "heating", {"kind": "hotend", "p": progress, "test": True}
            if name == "heating_bed":
                return "heating", {"kind": "bed", "p": progress, "test": True}
            if name == "cooldown":
                return "cooldown", {"norm": 1.0 - progress, "test": True}
            return name, {"p": progress, "test": True}

        s = self.status
        if not s.connected:
            return "idle", {}
        if s.klippy in ("shutdown", "error"):
            return "error", {}
        ps = s.print_state
        if ps != self._prev_print_state:
            if ps in ("complete", "cancelled"):
                self._timer = (ps, now + states[ps]["duration_s"])
            elif ps in ("printing", "paused"):
                self._timer = None
            self._prev_print_state = ps
        if ps == "error":
            return "error", {}
        if ps == "paused":
            return "paused", {}

        preprint = ps == "printing" and s.filament_used < 1.0
        if ps == "printing" and not preprint:
            return "printing", {"p": s.progress}

        heat = None
        if ps == "printing" or states["heating"]["idle_heating"]:
            heat = self._heating(s)
        if heat and heat[0] in ("hotend", "bed"):
            return "heating", {"kind": heat[0], "p": heat[1]}
        if heat and heat[0] == "ready":
            return "ready", {}
        if ps == "printing":
            return "printing", {"p": s.progress}

        if self._timer and now < self._timer[1] and self._enabled(self._timer[0]):
            return self._timer[0], {"p": 1.0}

        hottest = max((t for t, _ in s.extruders.values()), default=0.0)
        targets = any(g > 0 for _, g in s.extruders.values())
        low = states["cooldown"]["low_temp"]
        if not targets and hottest > low:
            if not self._cooling:
                self._cooling, self._cool_peak = True, max(hottest, low + 10.0)
            self._cool_peak = max(self._cool_peak, hottest)
            return "cooldown", {"norm": (hottest - low) / (self._cool_peak - low)}
        self._cooling = False
        return "idle", {}

    # ----- drawing ----------------------------------------------------------------------
    def _level(self, state_cfg):
        return state_cfg.get("brightness", 100) / 100.0

    def _carriage_u(self, now, dt, status, st):
        ov = self.override
        if ov and ov["state"] == "printing":
            u = 0.5 - 0.5 * math.cos(2.0 * math.pi * (now - ov["start"]) / 6.0)
        elif status.pos is not None and status.connected:
            axis = 0 if st["axis"] == "x" else 1
            low, high = status.axis_min[axis], status.axis_max[axis]
            u = fx.clamp((status.pos[axis] - low) / max(1e-6, high - low))
        else:
            u = fx.clamp(status.progress)
        if st["invert"]:
            u = 1.0 - u
        return u

    def _draw_printing(self, n, info, now, dt):
        st = self.cfg["states"]["printing"]
        s = self.status
        base, glow = hex_to_rgb(st["base_color"]), hex_to_rgb(st["glow_color"])
        if st["use_tool_colors"] and not info.get("test"):
            name = s.active_extruder
            index = int(name[8:]) if name[8:].isdigit() else 0
            if name.startswith("extruder") and index < len(st["tool_colors"]):
                base = glow = hex_to_rgb(st["tool_colors"][index])
        progress = info.get("p", 0.0)
        if info.get("test"):
            progress = ((now - self.override["start"]) % 12.0) / 12.0
        base_level = st["base_brightness"] / 100.0
        glow_level = st["glow_brightness"] / 100.0
        effect = st["effect"]
        if effect == "solid":
            return fx.solid(n, glow, glow_level)
        if effect == "progress":
            return fx.progress_bar(n, progress, hex_to_rgb(st["progress_color"]), glow_level)
        u = self._carriage_u(now, dt, s, st)
        target = (st["range_start"] / 100.0 + u * (st["range_end"] - st["range_start"]) / 100.0) * (n - 1)
        if self._pos is None or dt <= 0 or dt > 1.0:
            self._pos = target
        else:
            self._pos += (target - self._pos) * (1.0 - math.exp(-dt * 10.0))
        if effect == "carriage_progress":
            return fx.carriage_progress(n, self._pos, progress, hex_to_rgb(st["progress_color"]),
                                        glow, base_level, glow_level, st["glow_width"])
        return fx.carriage(n, self._pos, base, glow, base_level, glow_level, st["glow_width"])

    def _draw(self, state, info, now, dt, n):
        st = self.cfg["states"].get(state)
        if st and "fallback_off" in st and not st["enabled"] and not info.get("test"):
            if st["fallback_off"]:
                return fx.solid(n, (0, 0, 0))
            return fx.solid(n, hex_to_rgb(st["fallback_color"]), st["fallback_brightness"] / 100.0)
        return self._draw_effect(state, info, now, dt, n)

    def _draw_effect(self, state, info, now, dt, n):
        states = self.cfg["states"]
        if state == "heating":
            st = states["heating"]
            stops = [hex_to_rgb(c) for c in (st["bed_gradient"] if info["kind"] == "bed" else st["gradient"])]
            draw = fx.heating_fill if st["mode"] == "fill" else fx.heating_fade
            return draw(n, info["p"], stops, self._level(st))
        if state == "ready":
            st = states["ready"]
            color = hex_to_rgb(st["color"])
            if st["breathe"]:
                return fx.breathe(n, color, self._level(st), now, 2.0)
            return fx.solid(n, color, self._level(st))
        if state == "printing":
            return self._draw_printing(n, info, now, dt)
        if state == "paused":
            st = states["paused"]
            return fx.breathe(n, hex_to_rgb(st["color"]), self._level(st), now, st["period_s"])
        if state == "complete":
            st = states["complete"]
            if st["effect"] == "rainbow":
                return fx.rainbow(n, now, self._level(st))
            if st["effect"] == "pulse":
                return fx.breathe(n, hex_to_rgb(st["color"]), self._level(st), now, 2.0)
            return fx.solid(n, hex_to_rgb(st["color"]), self._level(st))
        if state == "cancelled":
            st = states["cancelled"]
            return fx.flash(n, hex_to_rgb(st["color"]), self._level(st), now)
        if state == "cooldown":
            st = states["cooldown"]
            color = fx.mix(hex_to_rgb(st["to"]), hex_to_rgb(st["from"]), info["norm"])
            return fx.solid(n, color, self._level(st))
        if state == "error":
            st = states["error"]
            return fx.breathe(n, hex_to_rgb(st["color"]), self._level(st), now, 1.5)
        st = states["idle"]
        return fx.solid(n, hex_to_rgb(st["color"]), self._level(st))

    def _power(self, state, now):
        minutes = self.cfg["wled"]["idle_power_off_min"]
        if state != "idle":
            self._idle_since = None
            return True
        if self._idle_since is None:
            self._idle_since = now
        return not (minutes > 0 and now - self._idle_since >= minutes * 60.0)

    def render(self):
        """(state, frame, power) for the current instant."""
        now = self.clock()
        with self.lock:
            n = self.n
            dt = 0.0 if self._last is None else now - self._last
            self._last = now
            state, info = self._decide(now)
            frame = self._draw(state, info, now, dt, n)
            key = (state, info.get("kind"), n)
            if key != self._key:
                if self._out is not None and len(self._out) == n:
                    self._fade_from, self._fade_t0 = self._out, now
                self._key = key
            if self._fade_from is not None:
                t = (now - self._fade_t0) / FADE_S
                if t >= 1.0:
                    self._fade_from = None
                else:
                    frame = fx.blend(self._fade_from, frame, t)
            self._out = frame
            self.state = state
            return state, frame, self._power(state, now)
