"""Configuration: defaults, validation and atomic load/save."""
import copy
import json
import os
import re

DEFAULTS = {
    "version": 1,
    "enabled": True,
    "language": "auto",
    "moonraker_url": "",
    "wled": {
        "host": "",
        "udp_port": 21324,
        "led_count": 0,
        "offset": 0,
        "reverse": False,
        "master_brightness": 255,
        "idle_power_off_min": 0,
    },
    "engine": {"fps": 20, "poll_ms": 600, "poll_fast_ms": 200, "poll_carriage_ms": 100},
    "states": {
        "idle": {"enabled": True, "color": "#ffb36b", "brightness": 12},
        "heating": {
            "enabled": True,
            "mode": "fill",
            "gradient": ["#ffffff", "#ff0000"],
            "brightness": 80,
            "bed_enabled": True,
            "bed_gradient": ["#ffffff", "#ff7a00"],
            "idle_heating": True,
        },
        "ready": {"enabled": True, "color": "#ff0000", "brightness": 80, "breathe": False},
        "printing": {
            "effect": "carriage",
            "max_x": 256,
            "max_y": 256,
            "x_min_offset_adjust": 0,
            "x_max_offset_adjust": 0,
            "y_min_offset_adjust": 0,
            "y_max_offset_adjust": 0,
            "axis": "x",
            "invert": False,
            "base_color": "#ffffff",
            "glow_color": "#ffffff",
            "secondary_color": "#0000ff",
            "base_brightness": 20,
            "glow_brightness": 100,
            "glow_width": 10,
            "progress_color": "#00a2ff",
            "use_tool_colors": False,
            "tool_colors": ["#ff3b30", "#34c759", "#0a84ff", "#ffd60a"],
            "range_start": 0,
            "range_end": 100,
            "segments_enabled": False,
            "reverse_x": False,
            "reverse_y": False,
            "segments": {
                "x1": {"enabled": True, "start": 0, "count": 22},
                "y":  {"enabled": True, "start": 22, "count": 21},
                "x2": {"enabled": True, "start": 43, "count": 22},
            },
        },
        "paused": {"enabled": True, "color": "#ffa000", "brightness": 60, "period_s": 3.0},
        "complete": {
            "enabled": True,
            "effect": "rainbow",
            "color": "#00ff55",
            "brightness": 80,
            "duration_s": 30,
        },
        "cancelled": {"enabled": True, "color": "#ff0000", "brightness": 80, "duration_s": 5},
        "cooldown": {
            "enabled": True,
            "from": "#ff2000",
            "to": "#0040ff",
            "low_temp": 45,
            "brightness": 35,
        },
        "error": {"enabled": True, "color": "#ff0000", "brightness": 100},
    },
}

# States whose effect can be switched off: strip dark (fallback_off) or a fixed colour/brightness.
FALLBACK_STATES = ("idle", "heating", "ready", "printing", "paused", "cooldown", "error")
DEFAULTS["states"]["printing"]["enabled"] = True
for _name in FALLBACK_STATES:
    DEFAULTS["states"][_name].update(
        {"fallback_off": True, "fallback_color": "#ffffff", "fallback_brightness": 50})

LIMITS = {
    "wled.udp_port": (1, 65535),
    "wled.led_count": (0, 2000),
    "wled.offset": (0, 2000),
    "wled.master_brightness": (1, 255),
    "wled.idle_power_off_min": (0, 1440),
    "engine.fps": (5, 40),
    "engine.poll_ms": (250, 10000),
    "engine.poll_fast_ms": (100, 2000),
    "engine.poll_carriage_ms": (50, 1000),
    "states.printing.max_x": (1, 1000),
    "states.printing.max_y": (1, 1000),
    "states.printing.x_min_offset_adjust": (-100, 100),
    "states.printing.x_max_offset_adjust": (-100, 100),
    "states.printing.y_min_offset_adjust": (-100, 100),
    "states.printing.y_max_offset_adjust": (-100, 100),
    "states.idle.brightness": (0, 100),
    "states.heating.brightness": (1, 100),
    "states.ready.brightness": (1, 100),
    "states.printing.glow_width": (1, 60),
    "states.printing.base_brightness": (0, 100),
    "states.printing.glow_brightness": (1, 100),
    "states.printing.range_start": (0, 100),
    "states.printing.range_end": (0, 100),
    "states.printing.segments.x1.start": (0, 2000),
    "states.printing.segments.x1.count": (0, 2000),
    "states.printing.segments.y.start": (0, 2000),
    "states.printing.segments.y.count": (0, 2000),
    "states.printing.segments.x2.start": (0, 2000),
    "states.printing.segments.x2.count": (0, 2000),
    "states.paused.brightness": (1, 100),
    "states.paused.period_s": (0.5, 20),
    "states.complete.brightness": (1, 100),
    "states.complete.duration_s": (1, 600),
    "states.cancelled.brightness": (1, 100),
    "states.cancelled.duration_s": (1, 60),
    "states.cooldown.brightness": (1, 100),
    "states.cooldown.low_temp": (25, 120),
    "states.error.brightness": (1, 100),
}
for _name in FALLBACK_STATES:
    LIMITS["states.%s.fallback_brightness" % _name] = (1, 100)

CHOICES = {
    "language": ("auto", "it", "en"),
    "states.heating.mode": ("fill", "fade"),
    "states.printing.effect": ("carriage", "progress", "carriage_progress", "solid"),
    "states.printing.axis": ("x", "y"),
    "states.complete.effect": ("rainbow", "pulse", "solid"),
}

COLOR_LISTS = {
    "states.heating.gradient": (2, 6),
    "states.heating.bed_gradient": (2, 6),
    "states.printing.tool_colors": (4, 4),
}

COLOR_RE = re.compile(r"^#[0-9a-fA-F]{6}$")
HOST_RE = re.compile(r"^[A-Za-z0-9._-]{1,253}$")


def _color(value, default):
    return value.lower() if isinstance(value, str) and COLOR_RE.match(value) else default


def _number(value, default, low, high):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return default
    if value != value:  # NaN
        return default
    value = min(max(value, low), high)
    return int(round(value)) if isinstance(default, int) else float(value)


def sanitize(raw, defaults=DEFAULTS, path=""):
    """Return a complete, validated copy: unknown keys dropped, bad values reset."""
    out = {}
    raw = raw if isinstance(raw, dict) else {}
    for key, default in defaults.items():
        where = key if not path else path + "." + key
        value = raw.get(key, default)
        if isinstance(default, dict):
            out[key] = sanitize(value, default, where)
        elif where in COLOR_LISTS:
            low, high = COLOR_LISTS[where]
            stops = [_color(c, None) for c in value] if isinstance(value, list) else []
            stops = [c for c in stops if c]
            if len(stops) < low:
                stops = list(default)
            out[key] = stops[:high]
        elif where in CHOICES:
            out[key] = value if value in CHOICES[where] else default
        elif isinstance(default, bool):
            out[key] = value if isinstance(value, bool) else default
        elif isinstance(default, (int, float)):
            low, high = LIMITS.get(where, (-1e9, 1e9))
            out[key] = _number(value, default, low, high) if where != "version" else default
        elif isinstance(default, str) and default.startswith("#"):
            out[key] = _color(value, default)
        elif where == "wled.host":
            out[key] = value if isinstance(value, str) and HOST_RE.match(value) else ""
        elif where == "moonraker_url":
            ok = isinstance(value, str) and re.match(r"^https?://[A-Za-z0-9._:\[\]-]{1,253}(/)?$", value)
            out[key] = value.rstrip("/") if ok else ""
        else:
            out[key] = value if isinstance(value, str) else default
    return out


def defaults():
    return copy.deepcopy(DEFAULTS)


def load(path):
    try:
        with open(path, encoding="utf-8") as handle:
            return sanitize(json.load(handle))
    except (OSError, ValueError):
        return defaults()


def save(path, config):
    folder = os.path.dirname(path)
    os.makedirs(folder, exist_ok=True)
    temp = path + ".tmp"
    with open(temp, "w", encoding="utf-8") as handle:
        json.dump(config, handle, indent=2)
        handle.write("\n")
    os.replace(temp, path)
