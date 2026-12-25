#!/usr/bin/env python3
"""Generate the FT8/FT4 panel assets (C headers) from the IC-705 FT assets.

Sources (MIT/OFL, outside the repository):
  * $IC705_FIRMWARE_DIR/samples/ftx/font/*.ttf   -> message/panel/QTH glyphs
  * $IC705_FIRMWARE_DIR/samples/ftx/j140_key_face.h -> 33 px key gradient
  * $CTY_DAT + $DXCC_JSON + $FLAG_ICONS_DIR      -> flags/country lookup

Outputs (app-ft8/):
  ftx_msg_tiles.h   RX_CHARS x 8x14 tiles, two list backgrounds (normal, CQ yellow)
  ftx_panel_font.h  ASCII glyph masks (12/13/15 px) rendered from ft-panel-sc.ttf
  ftx_flags.h       flag bitmaps 16x12 (RGB565 nibble palette) + atlas + lookup tables

The generated outputs are committed, so normal builds do not need this
script. Set the environment variables above only when regenerating assets.
"""
from __future__ import annotations

import json
import os
import re
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

REPO_ROOT = Path(__file__).resolve().parents[2]
WS = REPO_ROOT.parent
SEVEN = Path(os.environ.get("IC705_FIRMWARE_DIR", WS / "IC-705-Firmware"))
OUT = Path(os.environ.get("FT8_OUT_DIR", REPO_ROOT / "app-ft8"))
FONT_DIR = SEVEN / "samples" / "ftx" / "font"
FLAGS_ROOT = Path(os.environ.get("FLAG_ICONS_DIR", WS / "flags"))
CTY = Path(os.environ.get("CTY_DAT", REPO_ROOT / "data" / "cty.dat"))
DXCC = Path(os.environ.get("DXCC_JSON", REPO_ROOT / "data" / "dxcc_list.json"))
NOTO_FONT = Path(os.environ.get(
    "NOTO_SANS_SC_FONT",
    Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts" / "NotoSansSC-VF.ttf",
))

RX_CHARS = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ+-./?<>dzm"


def coverage_palette() -> list[int]:
    """Same 16-level RGB565 coverage palette as the 705 FT panel (0..15 text inks)."""
    # foreground colours: white 0xf7be for normal text; the yellow and green
    # CQ/worked variants are applied at draw time by recolouring the tile.
    fg = 0xF7BE
    bg = 0x0000
    out = []
    for alpha in range(16):
        r = ((fg >> 11) & 31) * alpha // 15 + ((bg >> 11) & 31) * (15 - alpha) // 15
        g = ((fg >> 5) & 63) * alpha // 15 + ((bg >> 5) & 63) * (15 - alpha) // 15
        b = (fg & 31) * alpha // 15 + (bg & 31) * (15 - alpha) // 15
        out.append((r << 11) | (g << 5) | b)
    return out


def message_tiles() -> bytes:
    """8x14 alpha masks (0..15 coverage) for every RX_CHARS glyph."""
    size = 13 * 8
    font = ImageFont.truetype(str(FONT_DIR / "ft-message-latin.ttf"), size)
    # The 705 message subset only contains the uppercase FT8 alphabet.  Its
    # source family is Noto Sans SC Thin, so recover the lowercase header
    # glyphs (d/z/m for dB/Hz/Km) from the full variable font.  At 8x14 the
    # Thin lowercase x-height strokes lose their cores to anti-aliasing and
    # look grey next to the uppercase letters, so add a small stroke and a
    # stronger coverage curve to keep the same apparent colour and weight.
    fallback = None
    for path in (
        NOTO_FONT,
        FONT_DIR / "ft-panel-sc.ttf",
    ):
        if not path.exists():
            continue
        candidate = ImageFont.truetype(str(path), size)
        try:
            candidate.set_variation_by_name("Thin")
        except Exception:
            pass
        fallback = candidate
        break
    tiles = bytearray()
    for ch in RX_CHARS:
        bbox = font.getbbox(ch, anchor="ls")
        is_fallback = not (bbox and bbox[2] > bbox[0] and bbox[3] > bbox[1])
        active = fallback if is_fallback else font
        if active is None:
            raise RuntimeError(f"no font covers {ch!r}")
        stroke = 2 if is_fallback else 0
        gamma = 0.50 if is_fallback else 0.85
        width = max(64, active.getbbox(ch, anchor="ls")[2] + stroke * 2)
        glyph = Image.new("L", (width, 112))
        ImageDraw.Draw(glyph).text(
            (stroke, 88), ch, font=active, fill=255, anchor="ls",
            stroke_width=stroke, stroke_fill=255,
        )
        alpha = glyph.resize((8, 14), Image.Resampling.LANCZOS)
        for value in alpha.tobytes():
            tiles.append(round(15 * (value / 255) ** gamma))
    return bytes(tiles)


def panel_font() -> bytes:
    """1-bit-per-pixel masks, 15 rows tall, left-aligned in a 16px cell."""
    font = ImageFont.truetype(str(FONT_DIR / "ft-panel-sc.ttf"), 15 * 8)
    out = bytearray()
    for code in range(32, 127):
        ch = chr(code)
        width = 8 if ch.isascii() else 16
        surface = Image.new("L", (width * 8, 15 * 8))
        pen = ImageDraw.Draw(surface)
        if ch == "▶":
            pen.polygon([(3 * 8, 2 * 8), (3 * 8, 13 * 8), (13 * 8, 7.5 * 8)], fill=255)
        elif ch == "■":
            pen.rectangle((3 * 8, 3 * 8, 12 * 8, 12 * 8), fill=255)
        else:
            pen.text((0, 13 * 8), ch, font=font, anchor="ls", fill=255)
        alpha = surface.resize((width, 15), Image.Resampling.LANCZOS)
        for row in range(15):
            for x in range(width):
                bit = 1 if alpha.getpixel((x, row)) > 96 else 0
                if x % 8 == 0:
                    out.append(0)
                if bit:
                    out[-1] |= 0x80 >> (x % 8)
    return bytes(out)


def flags():
    """Build the flag atlas: 16x12 RGB565 quantised to 16 colours, plus lookup."""
    candidates = sorted(FLAGS_ROOT.glob("flag-icons-*"))
    if not candidates:
        raise SystemExit(
            "flag-icons checkout not found; set FLAG_ICONS_DIR to the parent "
            "directory containing flag-icons-*/flags/4x3"
        )
    flags_src = candidates[0]
    codes = sorted(p.stem for p in (flags_src / "flags" / "4x3").glob("*.svg"))
    pixels = bytearray()
    for code in codes:
        svg = (flags_src / "flags" / "4x3" / f"{code}.svg").read_text(encoding="utf8")
        from resvg_py import svg_to_bytes

        png = svg_to_bytes(svg_string=svg, width=96, height=72)
        from io import BytesIO

        im = (
            Image.open(BytesIO(png))
            .convert("RGB")
            .resize((16, 12), Image.Resampling.LANCZOS)
            .quantize(colors=16, dither=Image.Dither.NONE)
        )
        pal = bytes(im.getpalette()[:48]).ljust(48, b"\0")
        for r, g, b in zip(pal[::3], pal[1::3], pal[2::3]):
            pixels.extend(struct.pack("<H", (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)))
        indices = im.tobytes()
        pixels.extend(a | b << 4 for a, b in zip(indices[::2], indices[1::2]))
    return codes, bytes(pixels)


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    tiles = message_tiles()
    font = panel_font()
    codes, flag_bytes = flags()
    print("tiles", len(tiles), "font", len(font), "flags", len(codes), len(flag_bytes))
    (OUT / "ftx_msg_tiles.bin").write_bytes(tiles)
    (OUT / "ftx_panel_font.bin").write_bytes(font)
    (OUT / "ftx_flags.bin").write_bytes(flag_bytes)
    (OUT / "ftx_flag_codes.json").write_text(json.dumps(codes))


if __name__ == "__main__":
    main()
