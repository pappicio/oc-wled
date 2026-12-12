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

    def set_override(self, state, progress=None, seconds=20.0, motion=None):
        if state not in TEST_STATES:
            raise ValueError("unknown state")
        if motion not in (None, "x", "y", "diagonal"):
            raise ValueError("unknown carriage test motion")
        with self.lock:
            self.override = {"state": state, "progress": progress, "motion": motion,
                             "start": self.clock(), "until": self.clock() + float(seconds)}

    def clear_override(self):
        with self.lock:
            self.override = None

    def poll_interval_ms(self):
        """Polling cadence independent from render FPS."""
        with self.lock:
            engine = self.cfg["engine"]
            printing = self.cfg["states"]["printing"]
            if self.status.connected and self.status.chamber_led_color is not None:
                return engine.get("poll_carriage_ms", 100)
            preprint = (
                self.status.connected
                and self.status.print_state == "printing"
                and self.status.filament_used < 1.0
            )
            follows = (
                (self.state in ("printing", "idle") or preprint) and
                printing["effect"] in ("carriage", "carriage_progress")
            )
            if follows:
                return engine.get("poll_carriage_ms", 100)
            if self.state == "printing":
                return engine.get("poll_fast_ms", 200)
            return engine.get("poll_ms", 600)

    def wants_fast_poll(self):
        return self.poll_interval_ms() <= 200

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
            return name, {"p": progress, "test": True, "motion": ov.get("motion")}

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
            motion = ov.get("motion")
            if motion == "x" and st["axis"] == "y":
                u = 0.5
            elif motion == "y" and st["axis"] == "x":
                u = 0.5
            else:
                u = 0.5 - 0.5 * math.cos(2.0 * math.pi * (now - ov["start"]) / 6.0)
        elif status.connected:
            if (status.pos is not None
                    and "x" in status.homed_axes
                    and "y" in status.homed_axes):
                axis = 0 if st["axis"] == "x" else 1
                axis_name = "x" if axis == 0 else "y"
                limit = float(st.get("max_x" if axis == 0 else "max_y", 256))
                position = float(status.pos[axis])
                raw_u = fx.clamp(position / max(1e-6, limit))
                min_offset = float(st.get(axis_name + "_min_offset_adjust", 0))
                max_offset = float(st.get(axis_name + "_max_offset_adjust", 0))
                offset = min_offset + (max_offset - min_offset) * raw_u
                u = fx.clamp((position + offset) / max(1e-6, limit))
            else:
                u = 0.5
        else:
            u = fx.clamp(status.progress)
        if st["invert"]:
            u = 1.0 - u
        return u

    def _draw_printing(self, n, info, now, dt, background=None, background_brightness=None):
        st = self.cfg["states"]["printing"]
        s = self.status
        base, glow = hex_to_rgb(st["base_color"]), hex_to_rgb(st["glow_color"])
        if background is not None:
            base = hex_to_rgb(background)
        if background is None and st["use_tool_colors"] and not info.get("test"):
            name = s.active_extruder
            index = int(name[8:]) if name[8:].isdigit() else 0
            if name.startswith("extruder") and index < len(st["tool_colors"]):
                base = hex_to_rgb(st["tool_colors"][index])
        progress = info.get("p", 0.0)
        if info.get("test"):
            progress = ((now - self.override["start"]) % 12.0) / 12.0
        base_level = (st["base_brightness"] if background_brightness is None else background_brightness) / 100.0
        glow_level = st["glow_brightness"] / 100.0
        effect = st["effect"]
        carriage_glow = hex_to_rgb(st.get("secondary_color", "#0000ff")) if glow == base else glow
        if effect == "solid":
            return fx.solid(n, glow, glow_level)
        if effect == "progress":
            return fx.progress_bar(n, progress, hex_to_rgb(st["progress_color"]), glow_level)
        if st.get("segments_enabled"):
            # Three virtual regions inside one physical WLED segment.
            # X1 and X2 share the X direction; Y has its own direction.
            frame = fx.solid(n, base, base_level)
            if effect == "carriage_progress":
                frame = fx.progress_bar(n, progress, hex_to_rgb(st["progress_color"]), base_level)
            axis_u = {
                "x": self._carriage_u(now, dt, s, dict(st, axis="x", invert=False)),
                "y": self._carriage_u(now, dt, s, dict(st, axis="y", invert=False)),
            }
            for name, axis, reverse in (("x1", "x", st.get("reverse_x", False)),
                                        ("y", "y", st.get("reverse_y", False)),
                                        ("x2", "x", st.get("reverse_x", False))):
                seg = st.get("segments", {}).get(name, {})
                if not seg.get("enabled", False):
                    continue
                start = max(0, min(n, int(seg.get("start", 0))))
                count = max(0, min(n - start, int(seg.get("count", 0))))
                if count <= 0:
                    continue
                if info.get("test") and name == "x1":
                    reverse = not reverse
                if name == "x2":
                    reverse = not reverse
                u = 1.0 - axis_u[axis] if reverse else axis_u[axis]
                local_target = u * max(0, count - 1)
                key = "_pos_" + name
                old_pos = getattr(self, key, None)
                if old_pos is None or dt <= 0 or dt > 1.0:
                    pos = local_target
                else:
                    pos = old_pos + (local_target - old_pos) * (1.0 - math.exp(-dt * 10.0))
                setattr(self, key, pos)
                if effect == "carriage_progress":
                    part = fx.carriage_progress(count, pos, progress, hex_to_rgb(st["progress_color"]),
                                                glow, base_level, glow_level, st["glow_width"])
                else:
                    part = fx.carriage(count, pos, base, carriage_glow, base_level, st["glow_width"])
                frame[start:start + count] = part
            return frame

        u = self._carriage_u(now, dt, s, st)
        target = (st["range_start"] / 100.0 + u * (st["range_end"] - st["range_start"]) / 100.0) * (n - 1)
        if self._pos is None or dt <= 0 or dt > 1.0:
            self._pos = target
        else:
            self._pos += (target - self._pos) * (1.0 - math.exp(-dt * 10.0))
        if effect == "carriage_progress":
            return fx.carriage_progress(n, self._pos, progress, hex_to_rgb(st["progress_color"]),
                                        glow, base_level, glow_level, st["glow_width"])
        return fx.carriage(n, self._pos, base, carriage_glow, base_level, st["glow_width"])

    def _draw(self, state, info, now, dt, n):
        st = self.cfg["states"].get(state)
        if st and "fallback_off" in st and not st["enabled"] and not info.get("test"):
            if st["fallback_off"]:
                return fx.solid(n, (0, 0, 0))
            return fx.solid(n, hex_to_rgb(st["fallback_color"]), st["fallback_brightness"] / 100.0)
        return self._draw_effect(state, info, now, dt, n)

    def _apply_carriage_overlay(self, frame, now, dt, n):
        st = self.cfg["states"]["printing"]
        status = self.status
        if (st["effect"] not in ("carriage", "carriage_progress")
                or not status.connected
                or status.pos is None
                or "x" not in status.homed_axes
                or "y" not in status.homed_axes):
            return frame

        base = hex_to_rgb(st["base_color"])
        glow = hex_to_rgb(st["glow_color"])
        carriage_glow = hex_to_rgb(st.get("secondary_color", "#0000ff")) if glow == base else glow
        width = st["glow_width"]

        def apply_range(start, count, pos):
            sigma = max(0.5, width / 2.5)
            for i in range(count):
                k = math.exp(-0.5 * ((i - pos) / sigma) ** 2)
                index = start + i
                frame[index] = fx.mix(frame[index], carriage_glow, k)

        if st.get("segments_enabled"):
            axis_u = {
                "x": self._carriage_u(now, dt, status, dict(st, axis="x", invert=False)),
                "y": self._carriage_u(now, dt, status, dict(st, axis="y", invert=False)),
            }
            for name, axis in (("x1", "x"), ("y", "y"), ("x2", "x")):
                seg = st.get("segments", {}).get(name, {})
                if not seg.get("enabled", False):
                    continue
                start = max(0, min(n, int(seg.get("start", 0))))
                count = max(0, min(n - start, int(seg.get("count", 0))))
                if count <= 0:
                    continue
                reverse = st.get("reverse_y" if axis == "y" else "reverse_x", False)
                if name == "x2":
                    reverse = not reverse
                u = 1.0 - axis_u[axis] if reverse else axis_u[axis]
                target = u * max(0, count - 1)
                key = "_pos_" + name
                old = getattr(self, key, None)
                pos = target if old is None or dt <= 0 or dt > 1.0 else (
                    old + (target - old) * (1.0 - math.exp(-dt * 10.0))
                )
                setattr(self, key, pos)
                apply_range(start, count, pos)
        else:
            u = self._carriage_u(now, dt, status, st)
            target = (
                st["range_start"] / 100.0
                + u * (st["range_end"] - st["range_start"]) / 100.0
            ) * (n - 1)
            if self._pos is None or dt <= 0 or dt > 1.0:
                self._pos = target
            else:
                self._pos += (target - self._pos) * (1.0 - math.exp(-dt * 10.0))
            apply_range(0, n, self._pos)

        return frame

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
        printing = states["printing"]
        if (printing["effect"] == "carriage"
                and self.status.connected
                and self.status.pos is not None
                and "x" in self.status.homed_axes
                and "y" in self.status.homed_axes):
            return self._draw_printing(n, {"p": 0.0}, now, dt, st["color"], st["brightness"])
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
            if (state == "idle" or
                    (state in ("heating", "ready")
                     and self.status.print_state == "printing"
                     and self.status.filament_used < 1.0)):
                frame = self._apply_carriage_overlay(frame, now, dt, n)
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
            state_cfg = self.cfg["states"].get(state, {})
            strip_forced_off = (
                state_cfg.get("fallback_off", False)
                and not state_cfg.get("enabled", True)
                and not info.get("test")
            )
            self._out = frame
            self.state = state
            return state, frame, self._power(state, now)
