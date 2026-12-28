# SPECTRUM — 独立 3D 射频频谱插件

`SPECTRUM.BIN` 是一个独立 SD 卡插件，不修改现有 `CW.BIN`、`FT8.BIN`、`BPM.BIN`、
loader 或原厂固件。把文件放入 SD 卡 `\mods\SPECTRUM.BIN` 后，可从
`MENU 第二页 → MODS`、`QUICK 菜单 → MODS` 或 `MENU > SET > SD Card > MODS` 启动。

## 构建

在仓库根目录执行：

```bash
python3 sdk/tools/build_app.py -o build/SPECTRUM.BIN app-spectrum/main.c
```

## 操作

- `SPAN`：触摸切换 Band Scope 半跨度（2.5k / 5k / 10k / 25k / 50k / 100k / 250k）。
- `TILT`：触摸切换 3D 视角（30° / 38° / 48°）。
- `HOLD`：触摸冻结/恢复频谱历史。
- `3D`：切换 3D 曲面与 2D 瀑布。
- `BAND`：打开波段列表并切换频率。
- `MODE`：打开模式列表并切换 LSB/USB/CW/CW-R/RTTY/RTTY-R/AM/FM。
- `FILTER`：循环切换 FIL1 / FIL2 / FIL3。
- `MENU`：打开包含 HOLD、RESET VIEW、CLOSE、EXIT 的菜单。
- 机身 `EXIT`：关闭插件并恢复进入前的 Band Scope 开关状态和跨度。

## 数据来源

插件读取 1.43 原厂 Band Scope 的 475 点实时扫描结果（`0x203defb1`）和当前
中心/跨度元数据（`0x203fa170`）。它只通过原厂 CI-V dispatcher 临时打开/调整
Band Scope，不写 Flash、不改固件。
