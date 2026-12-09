"""Embed the web badges and preconvert the LCD pixels at build time."""

from pathlib import Path
import re
import struct
import zlib

Import("env")


def lcd_pixels(png, path):
    chunks = {}
    offset = 8
    while offset < len(png):
        size, kind = struct.unpack_from(">I4s", png, offset)
        chunks.setdefault(kind, []).append(png[offset + 8:offset + 8 + size])
        offset += size + 12

    # The supplied badges use unfiltered, non-interlaced, 8-bit palette PNGs.
    if chunks[b"IHDR"][0] != struct.pack(">IIBBBBB", 54, 24, 8, 3, 0, 0, 0):
        raise ValueError(f"Unexpected audio badge format: {path}")
    rows = zlib.decompress(b"".join(chunks[b"IDAT"]))
    if len(rows) != 55 * 24 or any(rows[::55]):
        raise ValueError(f"Unexpected audio badge row filters: {path}")

    alpha = chunks.get(b"tRNS", [b""])[0]
    palette = []
    for index, rgb in enumerate(struct.iter_unpack("BBB", chunks[b"PLTE"][0])):
        opacity = alpha[index] if index < len(alpha) else 255
        red, green, blue = ((channel * opacity + 127) // 255 for channel in rgb)
        palette.append((red >> 3) << 11 | (green >> 2) << 5 | (blue >> 3))
    return [palette[index] for row in range(0, len(rows), 55)
            for index in rows[row + 1:row + 55]]


def append_array(lines, declaration, values, digits):
    lines.append(declaration + "[] PROGMEM = {")
    for offset in range(0, len(values), 12):
        lines.append("    " + ", ".join(f"0x{value:0{digits}x}"
                                      for value in values[offset:offset + 12]) + ",")
    lines.append("};")


assets = Path(env.subst("$PROJECT_DIR")) / "docs/icons/gloss-enamel"
generated = Path(env.subst("$BUILD_DIR")) / "generated"
generated.mkdir(parents=True, exist_ok=True)
env.AppendUnique(CPPPATH=[str(generated)])

lines = ["#pragma once", "",
         "constexpr int AUDIO_BADGE_WIDTH = 54;",
         "constexpr int AUDIO_BADGE_HEIGHT = 24;",
         "struct AudioBadgeAsset {",
         "    const char* name;",
         "    const uint8_t* png;",
         "    size_t pngSize;",
         "    const lgfx::rgb565_t* lcd;",
         "    uint32_t sampleRate;",
         "    uint8_t bitDepth;",
         "};", ""]
symbols = []
for path in sorted(assets.glob("*.png")):
    name = path.stem
    match = re.fullmatch(r"codec-[a-z0-9]+|sample-rate-(\d+)hz|bit-depth-(\d+)bit", name)
    if not match:
        raise ValueError(f"Unexpected audio badge filename: {path}")
    rate, depth = (int(value or 0) for value in match.groups())
    symbol = name.upper().replace("-", "_")
    png = path.read_bytes()
    append_array(lines, f"constexpr uint8_t {symbol}_PNG", png, 2)
    append_array(lines, f"constexpr lgfx::rgb565_t {symbol}_LCD", lcd_pixels(png, path), 4)
    lines.append(f'constexpr AudioBadgeAsset {symbol} = {{"{name}", {symbol}_PNG, '
                 f'sizeof({symbol}_PNG), {symbol}_LCD, {rate}, {depth}}};')
    symbols.append("&" + symbol)

lines.append("constexpr const AudioBadgeAsset* AUDIO_BADGES[] = {")
lines.extend("    " + symbol + "," for symbol in symbols)
lines.append("};")
header = generated / "audio_badges.h"
contents = ("\n".join(lines) + "\n").encode("ascii")
if not header.exists() or header.read_bytes() != contents:
    header.write_bytes(contents)
