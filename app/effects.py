"""Pure frame generators. A frame is a list of (r, g, b) float tuples, 0..255."""
import colorsys
import math


def hex_to_rgb(value):
    value = str(value).lstrip("#")
    return (int(value[0:2], 16), int(value[2:4], 16), int(value[4:6], 16))


def clamp(value, low=0.0, high=1.0):
    return low if value < low else high if value > high else value


def mix(a, b, t):
    t = clamp(t)
    return (a[0] + (b[0] - a[0]) * t,
            a[1] + (b[1] - a[1]) * t,
            a[2] + (b[2] - a[2]) * t)


def scale(color, k):
    return (color[0] * k, color[1] * k, color[2] * k)


def gradient(stops, t):
    """Piecewise-linear colour at t (0..1) across evenly spaced stops."""
    t = clamp(t)
    if len(stops) == 1:
        return stops[0]
    pos = t * (len(stops) - 1)
    index = int(pos)
    if index >= len(stops) - 1:
        return stops[-1]
    return mix(stops[index], stops[index + 1], pos - index)


def solid(n, color, level=1.0):
    return [scale(color, level)] * n


def heating_fade(n, progress, stops, level):
    """Whole strip changes tone along the gradient."""
    return solid(n, gradient(stops, progress), level)


def heating_fill(n, progress, stops, level):
    """Thermometer: LEDs light one after another, tone follows the gradient."""
    lit = clamp(progress) * n
    out = []
    for i in range(n):
        coverage = clamp(lit - i)
        out.append(scale(gradient(stops, (i + 0.5) / n), level * coverage))
    return out


def carriage(n, pos, base, glow, base_level, glow_level, width):
    """Dim base colour with a bright glow centred on LED position pos."""
    sigma = max(0.5, width / 2.5)
    base = scale(base, base_level)
    glow = scale(glow, glow_level)
    out = []
    for i in range(n):
        k = math.exp(-0.5 * ((i - pos) / sigma) ** 2)
        out.append(mix(base, glow, k))
    return out


def progress_bar(n, progress, color, level, unlit=0.15):
    lit = clamp(progress) * n
    out = []
    for i in range(n):
        k = clamp(lit - i)
        out.append(scale(color, level * (unlit + (1.0 - unlit) * k)))
    return out


def carriage_progress(n, pos, progress, bar_color, glow, base_level, glow_level, width):
    sigma = max(0.5, width / 2.5)
    bar = progress_bar(n, progress, bar_color, base_level)
    glow = scale(glow, glow_level)
    out = []
    for i in range(n):
        k = math.exp(-0.5 * ((i - pos) / sigma) ** 2)
        out.append(mix(bar[i], glow, k))
    return out


def breathe(n, color, level, t, period):
    period = max(0.5, period)
    wave = 0.5 - 0.5 * math.cos(2.0 * math.pi * t / period)
    return solid(n, color, level * (0.15 + 0.85 * wave))


def flash(n, color, level, t, hz=2.5):
    on = int(t * hz * 2) % 2 == 0
    return solid(n, color, level if on else 0.0)


def rainbow(n, t, level, speed=0.15):
    out = []
    for i in range(n):
        r, g, b = colorsys.hsv_to_rgb((i / max(1, n) + t * speed) % 1.0, 1.0, 1.0)
        out.append((r * 255 * level, g * 255 * level, b * 255 * level))
    return out


def blend(a, b, t):
    """Cross-fade between two frames of the same length."""
    if len(a) != len(b):
        return b
    return [mix(x, y, t) for x, y in zip(a, b)]


def to_bytes(frame):
    out = bytearray()
    for r, g, b in frame:
        out += bytes((int(clamp(r, 0, 255) + 0.5), int(clamp(g, 0, 255) + 0.5),
                      int(clamp(b, 0, 255) + 0.5)))
    return bytes(out)
