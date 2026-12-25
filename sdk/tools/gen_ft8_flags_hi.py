#!/usr/bin/env python3
"""Generate a compact 64x48 flag atlas for the TX page badge.

Source: lipis/flag-icons (MIT), 4x3 SVGs rendered at 64x48.
Each flag is quantised to 8 RGB565 colours and stored as nibble-free RLE:
  token = (colour << 5) | length   for lengths 1..31
  token = (colour << 5)            followed by (length - 32) for 32..287
The file starts with (N+1) little-endian uint32 offsets into the blob.
"""
from __future__ import annotations

import json
import os
import struct
from io import BytesIO
from pathlib import Path

from PIL import Image
import resvg_py

REPO_ROOT = Path(__file__).resolve().parents[2]
APP = REPO_ROOT / "app-ft8"
FLAGS_ROOT = Path(os.environ.get("FLAG_ICONS_DIR", REPO_ROOT.parent / "flags"))
OUT = Path(os.environ.get("FT8_OUT_DIR", APP))


def main() -> None:
    candidates = sorted(FLAGS_ROOT.glob("flag-icons-*"))
    if not candidates:
        raise SystemExit(
            "flag-icons checkout not found; set FLAG_ICONS_DIR to the parent "
            "directory containing flag-icons-*/flags/4x3"
        )
    flags_src = candidates[0]
    codes = json.loads((APP / "ftx_flag_codes.json").read_text(encoding="utf8"))
    blobs: list[bytes] = []
    for code in codes:
        svg = (flags_src / "flags" / "4x3" / f"{code}.svg").read_text(encoding="utf8")
        png = resvg_py.svg_to_bytes(svg_string=svg, width=64, height=48)
        im = (
            Image.open(BytesIO(png))
            .convert("RGB")
            .quantize(colors=8, dither=Image.Dither.NONE)
        )
        pal = bytes(im.getpalette()[:24]).ljust(24, b"\0")
        blob = bytearray()
        for r, g, b in zip(pal[::3], pal[1::3], pal[2::3]):
            blob += struct.pack("<H", ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
        idx = im.tobytes()
        k = 0
        while k < len(idx):
            colour = idx[k]
            j = k + 1
            while j < len(idx) and idx[j] == colour:
                j += 1
            remaining = j - k
            while remaining > 0:
                chunk = min(remaining, 287)
                if chunk <= 31:
                    blob.append((colour << 5) | chunk)
                else:
                    blob.append(colour << 5)
                    blob.append(chunk - 32)
                remaining -= chunk
            k = j
        blobs.append(bytes(blob))

    header_size = (len(codes) + 1) * 4
    offsets = []
    cursor = header_size
    for blob in blobs:
        offsets.append(cursor)
        cursor += len(blob)
    offsets.append(cursor)
    data = struct.pack(f"<{len(offsets)}I", *offsets) + b"".join(blobs)
    (OUT / "ftx_flags_hi.bin").write_bytes(data)
    print("high-res flags", len(codes), "bytes", len(data),
          "max", max(len(b) for b in blobs))


if __name__ == "__main__":
    main()
