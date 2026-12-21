"""Bake the touchscreen transport buttons into RGB565 flash assets."""

from math import exp, hypot
from pathlib import Path

Import("env")

WIDTH, HEIGHT = 54, 30
ICON_WIDTH, ICON_HEIGHT = (90, 50) if env.subst("$PIOENV") == "h705-usb" else (WIDTH, HEIGHT)
DIALOG_WIDTH, DIALOG_HEIGHT = 72, 40
SUBPIXELS = (0.125, 0.375, 0.625, 0.875)
PALETTES = {
    "gold": ((182, 154, 119), (139, 110, 76)),
    "teal": ((83, 157, 154), (45, 115, 114)),
    "rust": ((155, 97, 84), (115, 62, 52)),
    "violet": ((154, 120, 151), (112, 80, 112)),
    "disabled": ((71, 65, 63), (49, 46, 46)),
}


def rounded_distance(x, y):
    radius = 7.5
    dx = abs(x - WIDTH / 2) - (WIDTH / 2 - 0.8 - radius)
    dy = abs(y - HEIGHT / 2) - (HEIGHT / 2 - 0.8 - radius)
    return hypot(max(dx, 0), max(dy, 0)) + min(max(dx, dy), 0) - radius


def blend(first, second, amount):
    return tuple(a + (b - a) * amount for a, b in zip(first, second))


def triangle(x, y, left, right, half_height):
    return left <= x <= right and abs(y) <= half_height * (right - x) / (right - left)


def previous(x, y):
    return (-12 <= x <= -9 and abs(y) <= 8) or triangle(-x, y, -7, 8, 9)


def speaker(x, y, waves=True):
    body = (-12 <= x <= -7 and abs(y) <= 4) or (
        -8 <= x <= -2 and abs(y) <= 4 + (x + 8) * 0.7
    )
    distance = ((x + 5) ** 2 + y ** 2) ** 0.5
    arcs = waves and x > 0 and abs(y) < x + 4 and (
        abs(distance - 10) < 1 or abs(distance - 15) < 1
    )
    return body or arcs


def paint_button(palette, glyph, disabled, width=WIDTH, height=HEIGHT):
    top, bottom = palette
    edge_white = (241, 220, 194)
    shade = (48, 29, 24)
    ivory = (255, 246, 222) if not disabled else (136, 127, 114)

    def sample(x, y):
        edge = rounded_distance(x, y)
        if edge > 0:
            return (0, 0, 0)

        # An irregularly lit bevel frames a smooth, convex enamel face.
        depth = -edge
        upper = 1 - y / HEIGHT
        face = blend(top, bottom, y / HEIGHT)
        rim_shadow = 0.48 * exp(-((depth - 0.25) / 0.85) ** 2)
        lower_bevel = 0.39 * (1 - upper) * exp(-((depth - 1.9) / 0.95) ** 2)
        specular = 0.84 * upper ** 2 * exp(-((depth - 1.45) / 0.67) ** 2)
        broad_gloss = 0.16 * exp(-((y - 5.1) / 3.1) ** 2) * (1 - exp(-depth / 2))
        edge_light = (1 if not disabled else 0.22) * min(1, specular + broad_gloss)
        face = blend(blend(face, shade, min(1, rim_shadow + lower_bevel)), edge_white, edge_light)

        gx, gy = x - WIDTH / 2, y - HEIGHT / 2
        if glyph(gx, gy):
            return blend(ivory, (255, 253, 240), 0.15 * upper if not disabled else 0)
        if glyph(gx - 0.45, gy - 0.7):
            return blend(face, shade, 0.46)
        return face

    scale_x, scale_y = WIDTH / width, HEIGHT / height
    for y in range(height):
        for x in range(width):
            samples = [sample((x + dx) * scale_x, (y + dy) * scale_y)
                       for dx in SUBPIXELS for dy in SUBPIXELS]
            red, green, blue = [int(sum(channel) / len(samples)) for channel in zip(*samples)]
            yield (red >> 3) << 11 | (green >> 2) << 5 | (blue >> 3)


def play(x, y):
    return triangle(x, y, -8, 9, 9)


icons = {
    "PREVIOUS": ("gold", previous),
    "PLAY": ("teal", play),
    "PLAY_DISABLED": ("disabled", play),
    "PAUSE": ("teal", lambda x, y: 3 <= abs(x) <= 7 and abs(y) <= 8),
    "STOP": ("rust", lambda x, y: abs(x) <= 7 and abs(y) <= 7),
    "NEXT": ("gold", lambda x, y: previous(-x, y)),
    "VOLUME": ("violet", speaker),
    "MUTE": ("violet", lambda x, y: speaker(x, y, False)
             or (abs(x - 6) <= 4.5 and abs(abs(x - 6) - abs(y)) <= 1.25)),
    "UNMUTE": ("violet", speaker),
}

for name in ("PREVIOUS", "STOP", "NEXT"):
    icons[name + "_DISABLED"] = ("disabled", icons[name][1])

lines = ["#pragma once", f"constexpr int TRANSPORT_ICON_WIDTH = {ICON_WIDTH};",
         f"constexpr int TRANSPORT_ICON_HEIGHT = {ICON_HEIGHT};",
         f"constexpr int VOLUME_DIALOG_ICON_WIDTH = {DIALOG_WIDTH};",
         f"constexpr int VOLUME_DIALOG_ICON_HEIGHT = {DIALOG_HEIGHT};"]


def append_icon(name, color, glyph, width=WIDTH, height=HEIGHT):
    pixels = list(paint_button(PALETTES[color], glyph, color == "disabled", width, height))
    lines.append(f"constexpr lgfx::rgb565_t {name}[] PROGMEM = {{")
    for offset in range(0, len(pixels), 12):
        lines.append("    " + ", ".join(f"0x{value:04x}" for value in pixels[offset:offset+12]) + ",")
    lines.append("};")


for name, (color, glyph) in icons.items():
    append_icon("TRANSPORT_" + name, color, glyph, ICON_WIDTH, ICON_HEIGHT)
for name in ("MUTE", "UNMUTE"):
    append_icon("VOLUME_DIALOG_" + name, *icons[name], DIALOG_WIDTH, DIALOG_HEIGHT)

generated = Path(env.subst("$BUILD_DIR")) / "generated"
generated.mkdir(parents=True, exist_ok=True)
env.AppendUnique(CPPPATH=[str(generated)])
header = generated / "transport_icons.h"
contents = ("\n".join(lines) + "\n").encode("ascii")
if not header.exists() or header.read_bytes() != contents:
    header.write_bytes(contents)
