"""Embed the HTML sources as deterministic gzip members with a bounded window."""

from pathlib import Path
import zlib

Import("env")

web_dir = Path(env.subst("$PROJECT_DIR")) / "web"
generated_dir = Path(env.subst("$BUILD_DIR")) / "generated"
generated_dir.mkdir(parents=True, exist_ok=True)
env.Append(CPPPATH=[str(generated_dir)])

window_bits = 12
lines = ["#pragma once", f"constexpr size_t PAGE_WINDOW_SIZE = {1 << window_bits};"]
for filename, symbol in (
    ("wifi_setup.html", "WIFI_SETUP_PAGE"),
    ("radio.html", "RADIO_PAGE"),
    ("player.html", "PLAYER_PAGE"),
    ("diagnostics.html", "DIAGNOSTICS_PAGE"),
):
    html = (web_dir / filename).read_text(encoding="utf-8")
    if "/* shared-tabs */" in html:
        html = html.replace("/* shared-tabs */", (web_dir / "tabs.css").read_text(encoding="utf-8"))
    if "/* shared-clock */" in html:
        html = html.replace("/* shared-clock */", (web_dir / "clock.js").read_text(encoding="utf-8"))
    if "/* shared-diagnostics */" in html:
        html = html.replace("/* shared-diagnostics */", (web_dir / "diagnostics.js").read_text(encoding="utf-8"))
    html = html.encode("utf-8")
    compressor = zlib.compressobj(level=9, wbits=16 + window_bits)
    gzip = compressor.compress(html) + compressor.flush()
    # The ROM decoder receives raw DEFLATE after the fixed gzip header.
    assert gzip[:4] == b"\x1f\x8b\x08\x00"
    assert zlib.decompress(gzip[10:-8], -window_bits) == html
    lines.append(f"constexpr uint8_t {symbol}_GZIP[] = {{")
    for offset in range(0, len(gzip), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in gzip[offset:offset + 16]) + ",")
    lines.append("};")
    lines.append(f"constexpr WebPage {symbol} = "
                 f"{{{symbol}_GZIP, sizeof({symbol}_GZIP), {len(html)}}};")

header = generated_dir / "compressed_web_pages.h"
contents = ("\n".join(lines) + "\n").encode("ascii")
if not header.exists() or header.read_bytes() != contents:
    header.write_bytes(contents)
