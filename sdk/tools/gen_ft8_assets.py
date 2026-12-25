#!/usr/bin/env python3
"""Turn the generated binaries + cty.dat into one C source (app-ft8/ftx_assets.c).

Also writes ftx_assets.h with sizes and the prefix lookup API.
"""
from __future__ import annotations

import json
import os
import re
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

REPO_ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = REPO_ROOT.parent
APP = Path(os.environ.get("FT8_OUT_DIR", REPO_ROOT / "app-ft8"))
CTY = Path(os.environ.get("CTY_DAT", REPO_ROOT / "data" / "cty.dat"))
DXCC = Path(os.environ.get("DXCC_JSON", REPO_ROOT / "data" / "dxcc_list.json"))
IC705_ROOT = Path(os.environ.get(
    "IC705_FIRMWARE_DIR", WORKSPACE / "IC-705-Firmware"
))
FONT_DIR = Path(os.environ.get(
    "IC705_FONT_DIR", IC705_ROOT / "samples" / "ftx" / "font"
))
CJK_FALLBACK_FONT = Path(os.environ.get(
    "CJK_FALLBACK_FONT",
    Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts" / "msyh.ttc",
))
CN_FONTS = (
    FONT_DIR / "ft-panel-sc.ttf",
    FONT_DIR / "ft-qth-sc.ttf",
    CJK_FALLBACK_FONT,
)
CN_MASK_BYTES = 120  # 16 x 15 pixels, four bits of coverage per pixel
CN_UI_CHARS = (
    "守听国家强度频率距离呼叫半自动接收页菜单网格错误"
    "语言过滤全部仅工作模式本台未设置显示开关清空列表或位退格确定返回"
)


def cn_glyph_mask(ch: str) -> bytes:
    """Render one CJK glyph in the same 16x15 coverage format as the 705 panel.

    The two 705 Noto Sans SC subsets cover almost every country-name character.
    Only the handful omitted from those compact subsets falls back to Microsoft
    YaHei at build time; the generated binary contains bitmaps, not the fonts.
    """
    chosen = None
    for path in CN_FONTS:
        if not path.exists():
            continue
        probe = ImageFont.truetype(str(path), 128)
        if probe.getmask(ch).getbbox() is not None:
            chosen = path
            break
    if chosen is None:
        raise RuntimeError(f"no CJK font covers {ch!r} U+{ord(ch):04X}")

    scale = 8
    font = ImageFont.truetype(str(chosen), 15 * scale)
    surface = Image.new("L", (16 * scale, 15 * scale))
    draw = ImageDraw.Draw(surface)
    draw.text((0, 14 * scale), ch, font=font, fill=255, anchor="ls")
    alpha = surface.resize((16, 15), Image.Resampling.LANCZOS)
    out = bytearray()
    for row in range(15):
        for col in range(0, 16, 2):
            a = round(15 * (alpha.getpixel((col, row)) / 255) ** 0.9)
            b = round(15 * (alpha.getpixel((col + 1, row)) / 255) ** 0.9)
            out.append((a & 15) | ((b & 15) << 4))
    assert len(out) == CN_MASK_BYTES
    return bytes(out)


def cbytes(name: str, data: bytes) -> str:
    out = [f"const unsigned char {name}[] = {{"]
    for i in range(0, len(data), 16):
        out.append("  " + ",".join(str(b) for b in data[i:i + 16]) + ",")
    out.append("};")
    return "\n".join(out)


def main():
    tiles = (APP / "ftx_msg_tiles.bin").read_bytes()
    flags = (APP / "ftx_flags.bin").read_bytes()
    flags_hi = (APP / "ftx_flags_hi.bin").read_bytes()
    codes = json.loads((APP / "ftx_flag_codes.json").read_text())
    dxcc = json.loads(DXCC.read_text(encoding="utf8"))

    entries = []
    flag_aliases = {
        "en": "gb-eng",
        "ni2": "gb-nir",
        "sc2": "gb-sct",
        "wa": "gb-wls",
    }
    for key, v in dxcc.items():
        name = (v.get("aname") or v.get("name") or "").strip().upper()
        ccc = (v.get("ccc") or "").strip().upper()
        flag = (v.get("flag") or "").replace(".png", "").lower()
        flag = flag_aliases.get(flag, flag)
        if flag == "an":
            # Old table uses the removed Netherlands Antilles code for both
            # ANT and Saba/St Eustatius; map to their current flags.
            flag = "bq" if str(key) == "385" else "cw"
        primary = (v.get("pp") or "").strip()
        if name:
            entries.append((name, ccc, flag, primary))

    # country -> index by primary prefix from cty.dat
    by_primary = {}
    for i, (_, _, _, p) in enumerate(entries):
        by_primary.setdefault(p, i)

    prefix_map = {}
    for line in CTY.read_text(encoding="utf8", errors="ignore").splitlines():
        if not line.strip():
            continue
        if not line[0].isspace():
            parts = line.split(":")
            primary = parts[7].strip() if len(parts) > 7 else ""
            cur = by_primary.get(primary)
            continue
        if cur is None:
            continue
        for raw in line.strip().rstrip(",;").split(","):
            token = re.split(r"[\[(<{~]", raw)[0].strip()
            if token and not token.startswith("="):
                prefix_map[token] = cur

    def match(call):
        while call:
            if call in prefix_map:
                return prefix_map[call]
            call = call[:-1]
        return None

    kept = {k: v for k, v in prefix_map.items() if match(k[:-1]) != v}
    print("countries", len(entries), "prefixes", len(kept))

    flag_ids = {}
    for i, c in enumerate(codes):
        flag_ids[c] = i + 1

    names = []
    names_zh = []
    name_off = []
    name_zh_off = []
    name_pool = bytearray()
    name_zh_pool = bytearray()
    for name, ccc, flag, _ in entries:
        name_off.append(len(name_pool))
        name_pool.extend(name.encode("ascii", "replace") + b"\0")
    for key, v in dxcc.items():
        # entries follow the dxcc insertion order above
        if not (v.get("aname") or v.get("name") or "").strip():
            continue
        zh = (v.get("name") or v.get("aname") or "").strip()
        names_zh.append(zh)
        name_zh_off.append(len(name_zh_pool))
        name_zh_pool.extend(zh.encode("utf8") + b"\0")

    cn_chars = sorted(
        ({ch for name in names_zh for ch in name if ord(ch) >= 128} |
         set(CN_UI_CHARS) |
         {ch for ch in (APP / "main.c").read_text(encoding="utf8")
          if ord(ch) >= 128})
    )
    cn_masks = bytearray()
    cn_table = []
    for ch in cn_chars:
        cn_table.append((ord(ch), len(cn_masks)))
        cn_masks.extend(cn_glyph_mask(ch))
    print("country zh chars", len(cn_chars), "masks", len(cn_masks))
    cc = [e[1][:3] for e in entries]
    fid = [flag_ids.get(e[2], 0) for e in entries]

    c = []
    c.append("/* Generated by sdk/tools/gen_ft8_assets.py - do not edit. */")
    c.append('#include "ftx_assets.h"')
    c.append("")
    c.append(f"#define NCOUNTRY {len(entries)}")
    c.append("")
    c.append(cbytes("ftx_tiles", tiles))
    c.append("")
    c.append(cbytes("ftx_flag_data", flags))
    c.append("")
    c.append(cbytes("ftx_flag_hi_data", flags_hi))
    c.append("")
    c.append("const unsigned char ftx_country_names[] = {")
    for i in range(0, len(name_pool), 16):
        c.append("  " + ",".join(str(b) for b in name_pool[i:i + 16]) + ",")
    c.append("};")
    c.append("const unsigned short ftx_country_name_off[] = {")
    for i in range(0, len(name_off), 12):
        c.append("  " + ",".join(str(v) for v in name_off[i:i + 12]) + ",")
    c.append("};")
    c.append("const unsigned char ftx_country_names_zh[] = {")
    for i in range(0, len(name_zh_pool), 16):
        c.append("  " + ",".join(str(b) for b in name_zh_pool[i:i + 16]) + ",")
    c.append("};")
    c.append("const unsigned short ftx_country_name_zh_off[] = {")
    for i in range(0, len(name_zh_off), 12):
        c.append("  " + ",".join(str(v) for v in name_zh_off[i:i + 12]) + ",")
    c.append("};")
    c.append("const unsigned char ftx_cn_masks[] = {")
    for i in range(0, len(cn_masks), 16):
        c.append("  " + ",".join(str(b) for b in cn_masks[i:i + 16]) + ",")
    c.append("};")
    c.append("const struct ftx_cn_glyph ftx_cn_glyphs[] = {")
    for cp, off in cn_table:
        c.append(f"  {{{cp}, {off}}},")
    c.append("};")
    c.append("const unsigned short ftx_cn_count = " + str(len(cn_table)) + ";")
    c.append("const char ftx_country_code[][4] = {")
    for i in range(0, len(cc), 8):
        c.append("  " + ",".join('"' + v + '"' for v in cc[i:i + 8]) + ",")
    c.append("};")
    c.append("const unsigned short ftx_country_flag[] = {")
    for i in range(0, len(fid), 24):
        c.append("  " + ",".join(str(v) for v in fid[i:i + 24]) + ",")
    c.append("};")
    c.append("const unsigned short ftx_country_count = " + str(len(entries)) + ";")
    c.append("const unsigned short ftx_prefix_count = " + str(len(kept)) + ";")
    c.append("const struct ftx_prefix ftx_prefixes[] = {")
    for k, v in sorted(kept.items(), key=lambda kv: (-len(kv[0]), kv[0])):
        c.append(f'  {{"{k}", {v}}},')
    c.append("};")
    (APP / "ftx_assets.c").write_text("\n".join(c) + "\n", encoding="utf8")
    print("wrote ftx_assets.c", (APP / "ftx_assets.c").stat().st_size)

    h = """/* Generated by sdk/tools/gen_ft8_assets.py - do not edit. */
#ifndef FTX_ASSETS_H
#define FTX_ASSETS_H

struct ftx_prefix { char key[7]; unsigned short country; };
struct ftx_cn_glyph { unsigned short cp, offset; };

extern const unsigned char ftx_tiles[];
extern const unsigned char ftx_flag_data[];
extern const unsigned char ftx_flag_hi_data[];
extern const unsigned char ftx_country_names[];
extern const unsigned short ftx_country_name_off[];
extern const unsigned char ftx_country_names_zh[];
extern const unsigned short ftx_country_name_zh_off[];
extern const unsigned char ftx_cn_masks[];
extern const struct ftx_cn_glyph ftx_cn_glyphs[];
extern const unsigned short ftx_cn_count;
extern const char ftx_country_code[][4];
extern const unsigned short ftx_country_flag[];
extern const unsigned short ftx_country_count;
extern const unsigned short ftx_prefix_count;
extern const struct ftx_prefix ftx_prefixes[];

#endif
"""
    (APP / "ftx_assets.h").write_text(h, encoding="utf8")


if __name__ == "__main__":
    main()
