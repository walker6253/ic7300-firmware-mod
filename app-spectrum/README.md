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

## 3D 频谱

- 历史频谱按 456×140 原生采样保存，3D 场景直接使用全宽数据，不做低分辨率分块放大。
- 每一行同时记录采集时的中心频率和跨度；切换频率或 SPAN 后，历史行会重新映射到当前频率轴，
  旧轨迹不会在横向上错位或交叉。
- 每条轨迹先做 7 点平滑，并保留单像素窄带峰值，避免 CW 载波被平滑掉；背景噪声底
  直接切掉，空白区域只显示黑底透视网格，信号体按高度着色。
- 使用 32 条深度轨迹，信号固定横坐标并沿时间轴直向后方抬升，不随背景透视向中心偏移；
  逐列进行前景遮挡，并保留最新轨迹高亮、柔光和峰值保持。
- 3D 先在纵向 2 倍精度缓冲中绘制，再合成为 RGB565 屏幕像素，减少整像素量化造成的
  横向分层和锯齿。
- 背景包含 5 条纵深地板线、按 1/2/5 整数频率步进生成的参考线、左右透视边线、后墙和侧墙
  分层刻度，以及红色 VFO 中心线和通带色带。
- 2D 模式复用同一份高采样历史，直接绘制 456×120 瀑布，不使用色块放大。

## 致谢

3D 瀑布的轨迹堆叠、坐标网格、峰值保持与遮挡思路参考了 OpenX6X00
（LGPL-2.1-or-later）中的 `wf3d_shape` / `waterfall_view` 设计；本插件中的
RGB565 绘制代码针对 IC-7300 SDK 独立实现。
