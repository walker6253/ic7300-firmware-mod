# Contributing

Contributions are welcome. Please open an issue before starting a large change
so hardware behavior, safety constraints, and UI expectations can be discussed
first.

## Safety and legal requirements

- Never commit an Icom firmware image, a generated loader `.dat`, or a file
  containing Icom proprietary code. Build the loader locally from a 7300 v1.43
  image you obtained legally.
- Never include personal SD-card logs, callsign databases, credentials, or
  machine-specific absolute paths.
- RF/transmit changes must be tested at low power with a dummy load before
  hardware use. Emulator-only testing must be stated explicitly in the PR.

## Build checks

```sh
cd ic7300-firmware-mod
mkdir -p build
python3 sdk/loader/build.py firmware/7300_143.dat build/hb_loader_143.dat
python3 sdk/tools/build_app.py -o build/CW.BIN app/main.c app/resample/resample.c
python3 sdk/tools/build_ft8.py -o build/FT8.BIN
python3 sdk/tools/build_app.py -o build/BPM.BIN \
  app-bpm/main.c app-bpm/bpm_decode.c app-bpm/bpm_coded.c \
  app-bpm/bpm_cn_assets.c
python3 sdk/tools/build_app.py -o build/SPECTRUM.BIN app-spectrum/main.c
```

`firmware/7300_143.dat` and `build/` are intentionally ignored by Git.

## Pull requests

- Keep changes focused and explain the user-visible effect.
- Update `README.md` or `INSTALL_真机.md` when behavior or installation changes.
- Update the relevant app README under `app*/README.md` when controls, filters,
  menus, display modes, or hardware interactions change.
- Preserve existing third-party notices and attribution.
- Include the exact QEMU or hardware test performed, including pass/fail result.
