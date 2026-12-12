"""Moonraker polling: one HTTP query, normalised into a Status."""
import json
import os
import re
import time
import urllib.request
import urllib.parse
from dataclasses import dataclass, field

from netutil import CachedResolver

API_CONFIG = "/usr/data/opencreator/api-server.json"
TUNNELED_MARKER = "/usr/data/opencreator/tunneled/tunneled.sh"
EXTRUDER_RE = re.compile(r"^extruder\d*$")


@dataclass
class Status:
    connected: bool = False
    klippy: str = "unknown"
    print_state: str = "standby"
    progress: float = 0.0
    filament_used: float = 0.0
    active_extruder: str = "extruder"
    extruders: dict = field(default_factory=dict)  # name -> (temperature, target)
    bed: tuple = (0.0, 0.0)
    pos: tuple = None  # (x, y, z)
    homed_axes: str = ""
    axis_min: tuple = (0.0, 0.0, 0.0)
    axis_max: tuple = (250.0, 250.0, 250.0)
    live_velocity: float = 0.0
    chamber_led_color: tuple = None


def _pair(section):
    try:
        return (float(section.get("temperature", 0.0)), float(section.get("target", 0.0)))
    except (AttributeError, TypeError, ValueError):
        return (0.0, 0.0)


def _triple(values, default):
    try:
        return tuple(float(v) for v in values[:3])
    except (TypeError, ValueError):
        return default


def parse(status):
    """Normalise the result.status object of /printer/objects/query."""
    out = Status(connected=True)
    out.klippy = str(status.get("webhooks", {}).get("state", "ready"))
    stats = status.get("print_stats", {})
    out.print_state = str(stats.get("state", "standby"))
    out.filament_used = float(stats.get("filament_used", 0.0) or 0.0)
    out.progress = float(status.get("virtual_sdcard", {}).get("progress", 0.0) or 0.0)
    head = status.get("toolhead", {})
    out.homed_axes = str(head.get("homed_axes", ""))
    out.active_extruder = str(head.get("extruder", "extruder"))
    out.axis_min = _triple(head.get("axis_minimum"), out.axis_min)
    out.axis_max = _triple(head.get("axis_maximum"), out.axis_max)
    motion = status.get("motion_report", {})
    live = motion.get("live_position")
    out.pos = _triple(live or head.get("position"), None) if (live or head.get("position")) else None
    try:
        out.live_velocity = abs(float(motion.get("live_velocity", 0.0) or 0.0))
    except (TypeError, ValueError):
        out.live_velocity = 0.0
    led_data = status.get("led chamber_led", {}).get("color_data")
    try:
        if led_data and len(led_data[0]) >= 4:
            out.chamber_led_color = tuple(float(v) for v in led_data[0][:4])
    except (TypeError, ValueError, IndexError):
        out.chamber_led_color = None
    for name, section in status.items():
        if EXTRUDER_RE.match(name):
            out.extruders[name] = _pair(section)
    if "heater_bed" in status:
        out.bed = _pair(status["heater_bed"])
    return out


class MoonrakerClient:
    def __init__(self, url_override=lambda: "", timeout=3.0, resolver=None):
        self.url_override = url_override
        self.timeout = timeout
        self.resolver = resolver or CachedResolver(ttl=30.0)
        self.objects = None
        self.url = ""

    def base_url(self):
        forced = self.url_override()
        if forced:
            return forced
        if os.path.isfile(TUNNELED_MARKER) and os.access(TUNNELED_MARKER, os.X_OK):
            try:
                with open(API_CONFIG, encoding="utf-8") as handle:
                    host = str(json.load(handle).get("remote_host", "")).strip()
            except (OSError, ValueError, AttributeError):
                host = ""
            address = self.resolver.get(host) if host else None
            if address is None:
                return ""
            text = "[%s]" % address.compressed if address.version == 6 else address.compressed
            return "http://%s:7125" % text
        return "http://127.0.0.1:7125"

    def _get(self, base, path):
        with urllib.request.urlopen(base + path, timeout=self.timeout) as response:
            return json.load(response)

    def fetch(self):
        """Current Status; a disconnected Status when Moonraker is unreachable."""
        base = self.base_url()
        if base != self.url:
            self.url, self.objects = base, None
        if not base:
            return Status()
        try:
            if self.objects is None:
                listing = self._get(base, "/printer/objects/list")
                self.objects = set(listing["result"]["objects"])
            wanted = [o for o in self.objects
                      if o in ("webhooks", "print_stats", "toolhead", "motion_report",
                               "virtual_sdcard", "heater_bed", "led chamber_led")
                      or EXTRUDER_RE.match(o)]
            query = "&".join(urllib.parse.quote(o, safe="") for o in sorted(wanted))
            data = self._get(base, "/printer/objects/query?" + query)
            return parse(data["result"]["status"])
        except Exception:
            self.objects = None
            return Status()

    def run_script(self, script):
        base = self.base_url()
        if not base:
            return False
        try:
            body = urllib.parse.urlencode({"script": script}).encode("utf-8")
            request = urllib.request.Request(
                base + "/printer/gcode/script",
                data=body,
                headers={"Content-Type": "application/x-www-form-urlencoded"},
                method="POST",
            )
            with urllib.request.urlopen(request, timeout=self.timeout):
                return True
        except Exception:
            return False
