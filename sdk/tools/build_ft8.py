#!/usr/bin/env python3
"""Build the FT8/FT4 decode app (FT8.BIN) against the homebrew SDK + ft8_lib.

Same ABI as build_app.py, but links ft8_lib's decoder (ft8/, common/monitor.c, fft/) and
newlib's -lm (sinf/cosf/log10f/expf/sqrtf). app-ft8/ft8_shim.c maps malloc/free/str* onto the
SDK and stubs printf/__errno. Uses app-ft8/app.ld for a 64 KB coroutine stack (the FFT keeps
~30 KB of temporaries on it).
"""

from __future__ import annotations

import argparse
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

SDK = Path(__file__).resolve().parent.parent
RUNTIME = SDK / "runtime"
INCLUDE = SDK / "include"
ROOT = SDK.parent
FT8 = ROOT / "third_party" / "ft8_lib"

APP_REGION = 0x20610000
APP_REGION_SIZE = 0x100000
APP_MAGIC = 0x31304248

CFLAGS = [
    "-mcpu=cortex-a9", "-marm", "-mfloat-abi=soft",
    "-O2", "-std=c11", "-Wall", "-Wextra",
    "-ffreestanding", "-fno-builtin", "-nostdlib", "-fno-pic",
    "-ffunction-sections", "-fdata-sections",
    "-fno-math-errno",
    "-DLOG_PRINTF(...)=((void)0)",
    f"-I{INCLUDE}",
    f"-I{FT8}",
]

# Candidate search, LDPC/BP and the waterfall FFT are the hot path.  Build
# those translation units at -O3 while the UI/runtime stay at -O2 so the
# image stays small but the post-slot decode burst is materially faster.
HOT_CFLAGS = ["-O3" if f == "-O2" else f for f in CFLAGS]

RUNTIME_SOURCES = ["crt0.S", "runtime.c", "ui_dialog.c", "gfx.c", "font.c", "heap.c",
                   "input.c", "math.c", "libc.c", "audio.c"]

FT8_SOURCES = sorted((FT8 / "ft8").glob("*.c"))
FT8_SOURCES += [FT8 / "common" / "monitor.c"]
FT8_SOURCES += sorted((FT8 / "fft").glob("*.c"))


def build(sources: list[Path], out: Path, keep_dir: Path | None = None) -> bytes:
    work = keep_dir or Path(tempfile.mkdtemp(prefix="hbft8-"))
    work.mkdir(parents=True, exist_ok=True)
    elf = work / "ft8.elf"
    all_sources = [RUNTIME / s for s in RUNTIME_SOURCES] + sources + FT8_SOURCES
    obj_dir = work / "obj"
    obj_dir.mkdir(exist_ok=True)
    objects: list[Path] = []
    for index, source in enumerate(all_sources):
        obj = obj_dir / f"{index:02d}-{source.stem}.o"
        flags = HOT_CFLAGS if source in FT8_SOURCES else CFLAGS
        subprocess.run(["arm-none-eabi-gcc", *flags, "-c", str(source),
                        "-o", str(obj)], check=True)
        objects.append(obj)
    subprocess.run(
        ["arm-none-eabi-gcc", "-mcpu=cortex-a9", "-marm", "-mfloat-abi=soft",
         "-nostdlib", "-T", str(ROOT / "app-ft8" / "app.ld"),
         "-Wl,--gc-sections", "-Wl,-Map," + str(work / "ft8.map"),
         *map(str, objects), "-lm", "-lgcc", "-o", str(elf)],
        check=True)
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", str(elf), str(out)], check=True)

    image = out.read_bytes()
    magic, abi, entry, image_end = struct.unpack_from("<4I", image)
    assert magic == APP_MAGIC, f"bad header magic {magic:#x}"
    assert APP_REGION <= entry < APP_REGION + len(image)
    assert image_end <= APP_REGION + APP_REGION_SIZE
    print(f"{out}: {len(image)} bytes, entry {entry:#x}, "
          f"RAM footprint {image_end - APP_REGION:#x} of {APP_REGION_SIZE:#x}")
    return image


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("-o", "--output", type=Path, required=True)
    ap.add_argument("--keep", type=Path)
    args = ap.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    build([ROOT / "app-ft8" / "main.c", ROOT / "app-ft8" / "ft8_shim.c",
           ROOT / "app-ft8" / "ftx_assets.c", ROOT / "app-ft8" / "ftx_tx.c"],
          args.output,
          args.keep)


if __name__ == "__main__":
    main()
