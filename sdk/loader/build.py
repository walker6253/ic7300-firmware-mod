#!/usr/bin/env python3
"""Build the homebrew loader firmware: a stock 1.43 container with sdk/loader/loader.c appended
and wired in. Flash the result once (SET > SD Card > Firmware Update); after that, apps are just
.BIN files in \\homebrew\\ on the SD card (sdk/tools/build_app.py), picked from MODS.

Usage:
    python3 sdk/loader/build.py [container.dat] [output.dat]

Defaults to $ICOM_FW_DIR/7300_143.dat (default firmware/7300_143.dat) ->
build/7300_143_L.dat (repo-relative).

Patches, all checked against the expected stock bytes first:
  - main_idle_loop's `bl civ_tx_pump` (0x20052f80) -> `bl hb_idle_hook` (per-pass app tick)
  - main_idle_loop's `bl ui_input_poll_tick` (0x20052f40) -> `bl hb_input_hook` (input grab)
  - ssif0_rx_pump_dx_rec's `bl ssif_rx0L_ring_push36` (0x200606f4) -> `bl hb_audio_hook`
    (RX audio for the app, ABI v4; runs in the tick ISR)
  - SD CARD menu (g_settings_category_registry[0x18]): 8 -> 9 items, list pointer -> a copy
    with a "MODS" row appended, whose catalog record's action is hb_menu_action.
    The list, label and record live in a confirmed-unused padding gap inside the image, so
    only the action pointer reaches into appended RAM. The 14 catalog slots after that record
    are left zero for the app picker's rows, which loader.c fills in at runtime (see
    sdk/examples/homebrew-apps-menu/README.md for why, and notes/ui-menu.md).
  - MENU page 2 slot 1: its blank-tile background draw is routed through hb_mods_tile_draw,
    drawing the generated MODS tile; hb_input_hook turns a tap on that tile into hb_menu_action.
  - QUICK menu: unused record 0 is populated as a MODS action row and included in the
    Quick-menu container's four-entry map.
"""

from __future__ import annotations

import os
import re
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
SDK = HERE.parent
REPO = SDK.parent
FW_DIR = Path(os.environ.get("ICOM_FW_DIR", REPO / "firmware"))
sys.path.insert(0, str(REPO / "tools"))
sys.path.insert(0, str(HERE))
from icom_fw.container import pack, parse  # noqa: E402
from mods_icon import write_c as write_mods_icon  # noqa: E402

# IC-7300 firmware 1.43 patch sites. Relocated from the 1.42 builder by matching
# instruction bytes, BL targets and literal-pool words in the stock 1.43 body.
# 1.43 moves code/data in contiguous bands: +0x24 (0x2002c000..0x20052000),
# +0x1c (0x20052000..0x2014e800), +0x20 (0x20185000..0x20360000); RAM unchanged.
BODY_BASE = 0x20005000
LOADER_ADDR = 0x20600000

IDLE_CALL_SITE = 0x20052f80
IDLE_CALL_ORIG = bytes.fromhex("fff8feeb")          # bl civ_tx_pump (0x20011384)
INPUT_CALL_SITE = 0x20052f40
INPUT_CALL_ORIG = bytes.fromhex("6173ffeb")         # bl ui_input_poll_tick (0x2002fccc)
AUDIO_CALL_SITE = 0x200606f4
AUDIO_CALL_ORIG = bytes.fromhex("12fdffeb")         # bl ssif_rx0L_ring_push36 (0x2005fb44)

MENU_TILE_BG_SITE = 0x20083ab0
MENU_TILE_BG_TARGET = 0x200ad950

QUICK_TABLE_BASE = 0x2018f10c
QUICK_CONTAINER_RECORD = QUICK_TABLE_BASE + 0x48
QUICK_TEMPLATE_RECORD = QUICK_TABLE_BASE + 16 * 0x48
QUICK_ORIG_MAP = 0x2018f074

REGISTRY_SD_CARD = 0x20199520
REGISTRY_ORIG_COUNT = 8
REGISTRY_ORIG_LIST = 0x201990dc

CATALOG_BASE = 0x2018ed68
NEW_CATALOG_INDEX = 0x881                          # the MODS row
APP_ROW_SLOTS = 14                                 # 0x882.., filled at runtime (loader.c MAX_APPS)
NEW_CATALOG_RECORD = CATALOG_BASE + NEW_CATALOG_INDEX * 20
NEW_LIST_ADDR = NEW_CATALOG_RECORD + 20 * (1 + APP_ROW_SLOTS)
NEW_LABEL_ADDR = NEW_LIST_ADDR + 36
GAP_END = 0x201998ec
FORMAT_FLAGS = 0x00010700
LABEL = b"MODS\0"

CFLAGS = [
    "-mcpu=cortex-a9", "-marm", "-mfloat-abi=soft", "-Os", "-std=c11", "-Wall", "-Wextra",
    "-ffreestanding", "-fno-builtin", "-nostdlib", "-fno-pic", f"-I{SDK / 'include'}",
]


def compile_loader(work: Path) -> tuple[bytes, dict[str, int]]:
    elf = work / "loader.elf"
    icon_c = work / "mods_icon.c"
    write_mods_icon(icon_c)
    subprocess.run(["arm-none-eabi-gcc", *CFLAGS, "-T", str(HERE / "loader.ld"),
                    str(HERE / "loader.c"), str(icon_c), "-lgcc", "-o", str(elf)], check=True)
    blob = work / "loader.bin"
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", str(elf), str(blob)], check=True)
    nm = subprocess.run(["arm-none-eabi-nm", str(elf)], check=True, capture_output=True,
                        text=True).stdout
    syms = {m.group(2): int(m.group(1), 16)
            for m in (re.match(r"^([0-9a-fA-F]+)\s+\S+\s+(\S+)$", l) for l in nm.splitlines()) if m}
    return blob.read_bytes(), syms


def arm_bl(site: int, target: int) -> bytes:
    off = (target - (site + 8)) >> 2
    assert -(1 << 23) <= off < (1 << 23)
    return struct.pack("<I", 0xeb000000 | (off & 0xffffff))


def build(container_in: Path, container_out: Path) -> None:
    work = HERE / "build"
    work.mkdir(exist_ok=True)
    loader, syms = compile_loader(work)
    action, idle, inp = syms["hb_menu_action"], syms["hb_idle_hook"], syms["hb_input_hook"]
    audio = syms["hb_audio_hook"]
    mods_tile_draw = syms["hb_mods_tile_draw"]
    mods_quick_map = syms["hb_mods_quick_map"]
    mods_label = syms["hb_mods_label"]
    assert len(loader) < 0x10000, "loader exceeds its 64 KB RAM window"
    print(f"loader.c -> {len(loader)} bytes at {LOADER_ADDR:#x} "
          f"(hb_menu_action {action:#x}, hb_idle_hook {idle:#x})")

    body = bytearray(parse(container_in.read_bytes()).body.decompressed)

    def at(addr: int, n: int) -> bytes:
        return bytes(body[addr - BODY_BASE:addr - BODY_BASE + n])

    def put(addr: int, data: bytes) -> None:
        body[addr - BODY_BASE:addr - BODY_BASE + len(data)] = data

    def word(addr: int) -> int:
        return struct.unpack("<I", at(addr, 4))[0]

    # Check everything we're about to overwrite is what we expect (i.e. this is 1.43).
    assert at(IDLE_CALL_SITE, 4) == IDLE_CALL_ORIG, "idle call site mismatch -- wrong version?"
    assert at(INPUT_CALL_SITE, 4) == INPUT_CALL_ORIG, "input call site mismatch -- wrong version?"
    assert at(AUDIO_CALL_SITE, 4) == AUDIO_CALL_ORIG, "audio call site mismatch -- wrong version?"
    assert word(REGISTRY_SD_CARD) == REGISTRY_ORIG_COUNT, "SD CARD registry count mismatch"
    assert word(REGISTRY_SD_CARD + 4) == REGISTRY_ORIG_LIST, "SD CARD registry list mismatch"
    assert at(MENU_TILE_BG_SITE, 4) == arm_bl(MENU_TILE_BG_SITE, MENU_TILE_BG_TARGET), \
        "MENU page 2 tile draw call mismatch -- wrong version?"
    assert at(QUICK_CONTAINER_RECORD + 1, 1) == b"\x02", "Quick menu item count mismatch"
    assert word(QUICK_CONTAINER_RECORD + 0x44) == QUICK_ORIG_MAP, \
        "Quick menu item map mismatch"
    assert NEW_LABEL_ADDR + len(LABEL) <= GAP_END
    assert at(NEW_CATALOG_RECORD, GAP_END - NEW_CATALOG_RECORD).count(0) == GAP_END - NEW_CATALOG_RECORD, \
        "padding gap not empty"

    put(IDLE_CALL_SITE, arm_bl(IDLE_CALL_SITE, idle))
    put(INPUT_CALL_SITE, arm_bl(INPUT_CALL_SITE, inp))
    put(AUDIO_CALL_SITE, arm_bl(AUDIO_CALL_SITE, audio))
    put(MENU_TILE_BG_SITE, arm_bl(MENU_TILE_BG_SITE, mods_tile_draw))

    # Reuse the otherwise-unused Quick-table sentinel record 0 as the MODS
    # action item, cloned from stock item 16 (a stock immediate-action row).
    quick_item = bytearray(at(QUICK_TEMPLATE_RECORD, 72))
    struct.pack_into("<I", quick_item, 0x08, action)
    for off in (0x30, 0x34, 0x38, 0x3c):
        struct.pack_into("<I", quick_item, off, mods_label)
    put(QUICK_TABLE_BASE, bytes(quick_item))
    put(QUICK_CONTAINER_RECORD + 1, b"\x03")       # four slots (0..3)
    put(QUICK_CONTAINER_RECORD + 0x44, struct.pack("<I", mods_quick_map))

    new_list = at(REGISTRY_ORIG_LIST, 4 * REGISTRY_ORIG_COUNT) + struct.pack("<I", 3 | (NEW_CATALOG_INDEX << 16))
    put(NEW_LIST_ADDR, new_list)
    put(NEW_LABEL_ADDR, LABEL)
    put(NEW_CATALOG_RECORD, struct.pack("<5I", action, 0, FORMAT_FLAGS, NEW_LABEL_ADDR, NEW_LABEL_ADDR))
    put(REGISTRY_SD_CARD, struct.pack("<2I", REGISTRY_ORIG_COUNT + 1, NEW_LIST_ADDR))

    pad = LOADER_ADDR - BODY_BASE - len(body)
    assert pad > 0
    new_body = bytes(body) + bytes(pad) + loader
    out = pack(container_in.read_bytes(), new_body)
    container_out.write_bytes(out)
    print(f"wrote {container_out} ({len(out)} bytes)")


if __name__ == "__main__":
    src = Path(sys.argv[1]) if len(sys.argv) > 1 else FW_DIR / "7300_143.dat"
    dst = Path(sys.argv[2]) if len(sys.argv) > 2 else REPO / "build" / "7300_143_L.dat"
    dst.parent.mkdir(parents=True, exist_ok=True)
    build(src, dst)
