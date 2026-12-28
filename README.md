# IC-7300 1.43 Homebrew：CW、FT8/FT4、BPM/WWV 与 SPECTRUM

[![CI](https://github.com/walker6253/ic7300-firmware-mod/actions/workflows/ci.yml/badge.svg)](https://github.com/walker6253/ic7300-firmware-mod/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

面向 IC-7300 v1.43 的非官方 SD 卡应用集合，包含四个互相独立的程序：

- `CW.BIN`：实时 CW 解码、速度/滤波/显示设置与下半屏波形界面。
- `FT8.BIN`：FT8/FT4 解码、发射、自动通联、发送列表、ADIF 日志和 SD 卡配置文件。
- `BPM.BIN`：中国 BPM / 美国 WWV 短波授时解码与电台本地时钟校准。
- `SPECTRUM.BIN`：全屏 3D/2D 射频频谱、完整频段计划条、运行状态面板和发射仪表 HUD。

CW、FT8/FT4、BPM/WWV 保留 IC-7300 上半屏的原厂频率界面，只接管下半屏和对应按钮；
SPECTRUM 在运行时接管全屏，退出后恢复原界面和 Band Scope 状态。本项目独立开发，
与 Icom Inc. 无关联。

> [!WARNING]
> 刷写自制固件存在变砖风险。请先备份 SD 卡、电台设置和原版 `7300_143.dat`，并确认
> 可恢复方案。本仓库**不包含** Icom 原厂固件、生成的 loader `.dat` 或任何成品
> `.BIN`；必须使用自己合法取得的 IC-7300 v1.43 原厂固件在本地构建。

## 免责声明 / Disclaimer

本项目是个人开发、免费提供的非官方开源项目，与 Icom Inc. 没有关联、赞助或认可关系。
刷写自制固件、运行 SD 卡应用、修改系统文件或使用发射功能均存在风险，包括但不限于：
电台无法开机、固件损坏、设备变砖、数据丢失、硬件损坏或原厂保修失效。

使用者应自行评估风险、备份重要数据和原厂固件，并自行承担使用本项目造成的一切后果。
对于因使用、误用、配置错误、刷写失败、兼容性问题或其他原因造成的任何直接、间接、
偶然或后果性损失，作者及贡献者不承担任何责任。

**THE AUTHORS AND CONTRIBUTORS PROVIDE THIS PROJECT “AS IS”, WITHOUT WARRANTY OF
ANY KIND. THEY ARE NOT LIABLE FOR ANY DAMAGE, DATA LOSS, BRICKED DEVICE, HARDWARE
FAILURE, OR OTHER LOSS ARISING FROM THE USE OR MISUSE OF THIS PROJECT.**

## 功能

### CW 解码

- 对 8 kHz 接收音频进行 9 频点 Goertzel 检测，并通过自适应点划时长状态机完成 CW
  解码。
- 默认识别 600 Hz 音调；支持 `AUTO`、`WIDE` 和 `FIX` 滤波模式。`WIDE` 针对
  IC-7300 的 RX 音频电平保留了更多低电平量化位并降低静音门限，避免低音量下漏检；
  `AUTO` 和 `FIX` 的自适应门限逻辑不受影响。
- 下半屏显示 4 行绿色译文字符，满行时自动上滚。
- 波形窗显示约 640 ms 音频包络；频谱窗显示 300–1250 Hz 分析结果和瀑布图。
- `< 1 >` / `< 2 >` 翻页，`HOLD/CLR` 短按冻结、长按清空，`ADJ` 调整阈值/滤波/速度，
  `TX MEM` 打开原厂 KEYER 发送存储页（M1–M8），`SET` 调整 FFT、波形和文字颜色。
- CW 模式下仍可使用电台的频率旋钮、频率输入、模式切换、MENU 和 FUNCTION。电台自身
  弹出菜单或对话框时，CW 面板自动隐藏，退出弹窗后恢复。

### FT8 / FT4 解码

- 支持 FT8 15 秒时隙和 FT4 7.5 秒时隙，采用 Costas 同步、瀑布图 FFT 与 LDPC 解码。
- 音频捕获过程中持续增量搜索同步候选；FT8 收满 80 个符号块（约 12.8 秒，含完整
  79 符号波形和 1 块时序余量）后在时隙最后约 2 秒开始解码，FT4 收满 125 块后在
  最后约 1.5 秒开始解码，无需等到时隙边界，界面、进度条和触摸输入不会被长时间阻塞。
- 每轮主循环都会排空 RX 音频环，并同时校验符号块数量和捕获后的实际时间，避免后台
  解码分片造成旧音频堆积、解码提前或时隙错位。
- 解码任务在界面循环中分片执行；上一时隙未完成时进入一格待解码队列，不在边界丢失。
- 守听列表最多保留 10 页（100 条），最新结果在最上方；支持 `ALL` 与 `CQ` 过滤。
- 自动识别呼号、网格、信号报告、`RR73`、`73` 与 CQ，并显示旗标、QTH、dB、Hz 和
  大圆距离。

### FT8 / FT4 发射与自动通联

- 只有电台处于 `USB-D` 时才允许发射；普通 USB、LSB、CW、AM、FM 等模式会拒绝发射。
- 发射波形为 8 kHz PCM：FT8 使用持续 12.64 秒，FT4 使用持续 5.04 秒；通过 0.75 ms
  音频中断持续补充原厂监听环和 Voice-TX 发射环。
- 发射期间同步驱动 1.43 的 Voice-TX DSP 增益链，保证发射音频不被 DSP 参数表乘零；
  在 USB-D、正确功率和负载条件下可正常产生 ALC。
- `SEND` 会等到当前 A/B 时隙边界后请求 PTT；`STOP` / `CUT` 在发射状态下显示为红色。
- 手动 `SEND` 会持续重发当前 CQ 或回复，直到收到应答并进入完整 QSO。
- `AUTO` 可锁定选中呼号，或自动监听新报文并优先应答点名本台的呼叫；开启 AUTO 后
  手动 `SEND` 禁用，关闭 AUTO 后恢复。
- 回复他人时可设置连续失败上限（默认 3 次）。达到上限后，自动和手动模式都会停止；
  `CQ AFTER FAIL=YES` 时会清除失败目标并转为持续发送本台 CQ。
- QSO 状态机支持完整流程：网格交换、信号报告、`R` 报告、`RR73`、`73`。
- QSO 写入日志后，FT8 界面会弹出 3 秒提示窗，显示完成时刻 `HH:MM`、对方呼号和
  “完成了一次QSO”（英文界面为 `QSO COMPLETED`）。
- 切换模式、VFO 或频率会立即中止发射；`CUT`、机身 `EXIT` 和关闭 AUTO 也会安全停发。
- 释放阶段有超时兜底：重复的模式/频率变化或弹窗不会重置释放计时；PTT 已断开时
  立即回到待机，不会停留在“正在释放”。

### 界面与操作

- 下半屏采用 480×272 自绘界面；标题、列名和报文使用固定点阵字模和固定列宽。
- 标题显示工作模式、实际页码/总页数、当前 A/B 时隙及中英文列名。
- 守听界面右侧：`CALL` / `REPLY`、`LOG`、`CLEAR`、`MENU`。
  - 选中一条守听结果后，`CALL` 变为 `REPLY`。
  - 按 `REPLY / 回应` 直接进入发射状态（AUTO 开启时进入自动通联），无需再按 `SEND`。
  - 只要解码报文里含有有效呼号即可回应，不再限于 CQ：点名本台的报文按当前 QSO
    阶段续接；旁听到的其他电台通联或 CQ 则以本台网格重新呼叫该台。
  - 已有发射任务时再选另一个呼号按 `REPLY / 回应`，会立即用新目标替换发射页内容，
    取消旧发射/排队；若旧发射正在释放，释放完成后自动启动新目标。
  - `CLEAR` 立即清空当前守听解码列表，不影响发送列表和 SD 卡日志。
- 发射页右侧：`SEND/STOP`、`AUTO`、`START CQ / 发起CQ`、`TX LIST`、`BACK`。
  `START CQ` 在自动或手动模式下都会退出当前目标、保留当前模式，并把发射报文改为
  `CQ <MYCALL> <MYGRID>`；若当前有正在进行的通联或排队等待回复的电台，会一并放弃，
  下一次发射固定为本台 CQ。等待发射期间收到的回复先排队，CQ 发出后再逐个通联。
- 发射页右上角显示当前通联呼号的国家名、国旗（64×48 高分辨率图集，由矢量源直接渲染）
  及下方的大圆距离；
  英文国名过长时自动缩为三位国家代码，无有效网格或呼号时显示 `--`，发起本台 CQ
  时隐藏。
- 主动 CQ 后若有多台同时回复，会按收到顺序逐个完成通联；完成一个后自动进入下一个，
  全部处理完再继续发送本台 CQ。
- 点击 `REPLY / 回应` 启动发射时，即使距离正确的时隙边界已不足 1 秒，也会直接使用
  这个即将到来的边界，不再跳过一整轮；波形仍严格对齐时隙边界，不会在半途起播。
- 发送列表：本台主动 CQ 和回复显示为红色，对方点名本台的回复显示为金色；右侧
  `REPLY / 回应`（位于 `BACK` 上方）回应选中记录，`BACK` 返回发射页，`CLEAR` 清空
  发送列表。可用 `MULTI` 或直接触屏选中任意一条含有效呼号的记录，按 `REPLY / 回应`
  立即开始发射：点名本台的记录续接当前 QSO，本台发出的定向记录改为重新呼叫该台，
  本台 CQ 记录则重新进入持续 CQ；AUTO 开启时进入自动通联，关闭时直接手动发射。
- 设置菜单共 10 项、每页 6 项、每行 30 px；旋转 `MULTI` 可逐行移动并在页首/页尾
  自动翻页。支持 `MY CALL`、`MY GRID`、`TX SLOT`、`TX TONE`、`LANGUAGE`、
  `CQ FILTER`、`FT MODE`、`DISTANCE`、`REPLY FAIL MAX`、
  `CQ AFTER FAIL`。
- 按钮和设置菜单统一采用与 `BPM.BIN` 相同的深色面板、1 px 灰色描边和平面样式；
  停止/切断使用红色平面按钮，设置菜单每行独立描边、白色标签、绿色数值，
  `MULTI` 选中行使用绿色边框。
- 在守听列表、发送列表、QSO 日志和设置菜单中旋转 `MULTI` 可移动选中项并自动翻页；
  按下 `MULTI` 时打开原厂 RF POWER / MIC GAIN / COMP / MONITOR 弹窗，此时 FT8 面板
  保留在左侧 374 px 区域，关闭弹窗后恢复全宽。
- 打开原厂 MENU、FUNCTION、模式或频率弹窗时，FT8 面板自动隐藏并释放输入；关闭后
  自动恢复。

### 通联日志

- 每次手动或自动 QSO 完整走到最终 `73` 后，向 SD 卡追加一条记录：
  `\mods\<本台呼号><YYYYMMDD>.adi`
- 每天一个文件，同日多条 QSO 追加到文件末尾；扩展名固定为小写 `.adi`。
- 文件格式为 ADIF 3.1.0，包含 QSO 日期/时间、模式、频率、对方呼号、网格、本台网格、
  本台呼号、发送/接收报告等字段。
- `LOG` 页面扫描 `\mods` 下的日文件并按时间合并，最新记录在最上方；支持中英文
  表头和 `MULTI` 跨页。

### BPM / WWV 授时

- `BPM.BIN` 是独立应用，不读取或修改 CW/FT8 的配置文件。
- 默认中文界面、`+8:00` 时区和 `中国 BPM 5M`；进入应用会自动把当前 VFO 切到
  目标频率并设为 AM。
- 主界面标题栏内直接显示 `<` / `>`，可在中国/美国当前频段组内左右切换频率。
- `菜单` 按钮位于 `退出` 下方；设置菜单中可切换中文/英文、中国 BPM / 美国 WWV、
  以及时区。切换语言时中文默认 `+8:00`、英文默认 `-5:00`；时区按 30 分钟步进，
  可在 `-12:00` 到 `+14:00` 间手动加减。修改国家后立即自动切台。
- 内置中国 BPM 5 / 10 / 15 / 2.5 MHz，以及美国 WWV 5 / 10 / 15 / 20 MHz。
- 中国 BPM 5 MHz 的**高速时码**每秒发送一帧 52 个 10 ms OOK 码元（1 kHz 音调，
  前 5 ms 有突发为 1、无突发为 0），单帧包含完整的年、月、日、时、分、秒及
  奇校验。连续收到两帧一致时码后，在下一秒边界写入 RTC，通常约 3 秒完成，
  无需等待 60 秒帧。
- 中国 BPM 同时保留常规 1 kHz 秒/整分时号后备：连续收到 3 个 10 ms 短秒脉冲后，
  可按电台当前日期时间在约 3 秒内对齐 RTC 秒；UT1 的 100 ms 秒脉冲会跳过。
- 100 Hz / 125 Hz 的 60 秒时码解码继续用于美国 WWV 及兼容信号。
- 中间区域分两行显示“本地时间”和“接收时间”：第一行直接显示电台 RTC 时钟，
  不做额外时区加减；第二行以解码得到的 UTC 时间加应用内时区换算为当地时间。
  收到过有效时号或时码后，接收时间会按 1 秒步进持续更新，两行都不显示 `UTC`
  后缀。设置中的时区应与电台自身的时区一致。
- 解码器持续运行并缓存最近有效的时间帧；校准时把“接收时间”对应的当地时间写入
  电台 RTC，不必再等下一轮。校准后“本地时间”和“接收时间”会保持一致。
- 常规 1 kHz 时号后备在 UT1 分钟（25–29、55–59）会跳过 100 ms 秒脉冲，避免 DUT1
  带来亚秒级误差；BPM 高速时码直接按帧内 UTC 字段校准。
- BPM 帧内 UTC 先按 BPM 设置里的时区换算成当地时间，再写入电台 RTC；因此电台
  自身的时钟和 BPM 应用中的时区设置需要保持一致。
- 校时期间显示 `搜索信号` / `校准 时码` / `校准 时号` 及进度条；若 8 秒内没有
  可用时码或秒脉冲，会显示 `校准失败` 并恢复校准按钮，不会一直停在“校准中”。
- 点击 `RESTORE`、机身 `EXIT` 或界面 `EXIT` 会恢复进入前的频率、模式和 DATA 状态；
  只通过原厂 CI-V 和 RTC 接口改变运行状态，不写 Flash 或固件。

### 3D 射频频谱（SPECTRUM）

- `SPECTRUM.BIN` 是独立全屏插件，不修改原厂固件、loader 或 CW/FT8/BPM 插件。
- 读取 1.43 原厂 Band Scope 的 475 点实时扫描，保存 456×140 原始历史并绘制
  3D 透视频谱或 2D 瀑布；软件跨度覆盖 `0.5 kHz–500 kHz`，支持 `MULTI` 缩放和
  `PWR` 功率调节模式。
- 频段计划条覆盖 IC-7300 整个接收范围：业余段显示 `CW / DIG / SSB / BCN`，
  LW/MW 与国际短波广播显示 `BCST`，27 MHz CB 显示 `CB`，其它频率使用 `GEN`
  通用底带，不再出现空白计划条。
- 频率跨入新的计划区段或切换到另一个业余频段时自动跟随模式：SSB 进入 CW 专用段
  切为 CW，进入 SSB/全模式段按频率使用 LSB 或 USB（10 MHz 以下 LSB、以上 USB）。
  手动和自动切换都会同步默认滤波器：`CW/CW-R → FIL3`、`LSB/USB → FIL2`、
  `AM/FM → FIL1`；RTTY 保留用户选择。
- 顶部模式、频率、`FIL1/2/3`、`VFO A/B`、本地时钟和 S 表都由插件重绘；状态牌直接
  显示并控制 `TUNER / NB / NR / NOTCH / AGC / P.AMP1/2 / ATT / COMP / BK-IN / VOX`，
  同时绑定机身对应按键。全屏 `MENU` 管理频谱参数，`FUNCTION` 管理常用快捷开关，
  支持中英文界面。
- 发射时支持居中 HUD 或右上角紧凑面板，显示 `PWR / SWR / ALC` 连续平面进度条；
  `COMP` 在顶部状态牌原位显示为背景进度条。居中 HUD 的标题、标签列、进度条和数值列
  均按面板中轴对称并在每行内垂直居中。
- 机身 `EXIT` 先关闭插件菜单/弹窗或功率调节，再退出插件，并恢复进入前的 Band Scope
  开关状态和跨度。

### SD 卡配置文件

程序启动时读取 `\mods\FT8.CFG`；文件不存在时自动生成默认模板。模板同时保存在
[`sdcard/mods/FT8.CFG`](sdcard/mods/FT8.CFG)。

```ini
MY_CALL=N0CALL
MY_GRID=JO01
TX_SLOT=A
TX_TONE=1500
LANGUAGE=EN
CQ_FILTER=ALL
FT_MODE=FT8
DISTANCE=ON
REPLY_FAIL_MAX=3
CQ_AFTER_FAIL=NO
```

| 键 | 说明 |
|---|---|
| `MY_CALL` | 3–6 位本台呼号；留空沿用电台原厂 MY CALL |
| `MY_GRID` | 4 或 6 位 Maidenhead 网格；留空则不设置 |
| `TX_SLOT` | `A` 或 `B` |
| `TX_TONE` | `200`–`2800` Hz |
| `LANGUAGE` | `EN` 或 `ZH` |
| `CQ_FILTER` | `ALL` 或 `CQ` |
| `FT_MODE` | `FT8` 或 `FT4` |
| `DISTANCE` | `ON` 或 `OFF` |
| `REPLY_FAIL_MAX` | 连续回复最多发送次数，范围 `1`–`99` |
| `CQ_AFTER_FAIL` | 回复失败后继续本台 CQ：`YES` 或 `NO` |

每行一个 `KEY=VALUE`；`#` 或 `;` 开头为注释。配置文件启动时读取一次，修改后重新打开
FT8 App 生效；App 内设置页的修改不会回写配置文件。

## 实现原理

### 加载方式

loader 在 IC-7300 v1.43 原厂固件中加入少量钩子和菜单数据补丁：

1. `main_idle_loop`：执行 homebrew App 输入与调度回调。
2. 原厂按键扫描：在 App 需要时接管下半屏触摸和指定按键。
3. SSIF 音频接收中断：把 12 kHz 单声道音频送入 App 环形缓冲。
4. `MENU` 第二页、`QUICK` 菜单和 `MENU > SET > SD Card` 各注册一个 **MODS** 入口。

三个入口共用同一个插件列表，扫描 `\mods\*.BIN` 并加载应用。应用本体与 loader
使用固定 ABI；本版菜单入口会改动 loader，因此需要重刷一次 `7300_143_L.dat`，
之后更新插件仍只需覆盖 SD 卡上的 `.BIN`。

### 显示与输入

- 主界面由 GR2 原厂图层继续绘制；App 使用 VDC5 顶层 GR3 绘制下半屏。
- 电台弹出原厂窗口时，App 暂时关闭 GR3 并将输入完全交还原厂逻辑。
- 触摸坐标按面板区域分流：上半屏交给原厂 UI，下半屏由 App 处理。
- 所有界面使用固定坐标、RGB565 绘图和离线点阵字模，不依赖系统字体或动态内存分配。

### CW 信号链

1. SSIF 中断累积音频块。
2. 重采样器将 12 kHz 转为 8 kHz。
3. 9 频点 Goertzel 检测目标 CW 音调并生成包络。
4. 自适应状态机判断点、划、字符间隔和词间隔，输出文本。
5. 文本、波形和频谱写入下半屏；输入事件在同一个主循环中更新页面状态。

### FT8/FT4 信号链

- **接收**：8 kHz 音频进入 STFT/瀑布流水线；每完成一个 FFT 块就搜索 Costas 同步
  位置并累积候选。收满波形块后在时隙末段交换瀑布快照和候选队列，随后在后台分片
  执行 LDPC 解码，使解码结果和自动回复在下一时隙边界前就绪。
- **发射**：报文编码为 FT8/FT4 符号序列，经 Gaussian 脉冲成形和相位累加生成 8 kHz
  PCM。PTT 建立后，SSIF 中断按 6 样本块持续填充原厂监听环与 Voice-TX 环。
- **同步**：进度条、A/B 时隙和 QSO 阶段读取 1.43 RTC 影子，统一按 15 秒或 7.5 秒
  边界对齐；RTC 不可用时回退到启动后的单调时钟。
- **回复失败判定**：QSO 收到对方下一阶段报文时清零连续计数；达到 `REPLY_FAIL_MAX`
  后保留一个完整接收时隙和 500 ms 解码宽限，仍未推进才停止或切换到本台 CQ。
- **持久化**：配置文件和 ADIF 日志通过固件文件 RPC 读写 SD 卡；日志按呼号与日期分文件，
  追加写入，不覆盖既有记录。

### BPM / WWV 授时信号链

- BPM 高速时码使用 1 kHz 正交混频和 5 ms 相干窗，每 1 ms 输出一次包络，按 1 秒
  周期累积相位剖面并锁定每秒起始处孤立的 5 ms 同步突发；随后在 52 个 10 ms 码元
  内采样 5 ms 半格，校验帧头、字段范围和 7 组奇校验。连续两帧日期时间递增一致后，
  在下一个同步突发边界写入完整 UTC 日期时间。
- 100 Hz / 125 Hz 的 60 秒时码路径使用正交混频、窄带低通、峰值跟踪、迟滞比较和
  50 ms 消抖；按 200/500/800 ms 或 170/470/770 ms 脉宽区分 0 / 1 / 位置标记，
  校验位置标记、固定零位和 BCD 字段后输出 UTC。
- 解码器持续运行并缓存最近有效结果，用单调毫秒时钟外推当前接收时间；校准时优先
  使用新解出的 BPM 高速时码或有效缓存。
- 常规 BPM 时号使用 1 kHz 正交混频和 250 Hz 包络低通；连续 3 个短秒脉冲确认
  10 ms UTC 秒时号后做约 3 秒的快速秒对齐，整分脉冲再消除整分偏差；
  100 ms UT1 秒脉冲不参与校准。
- 进入应用时记录原 VFO 频率和模式；频率、AM 模式与退出恢复全部通过 1.43 原厂
  CI-V 分发器和 VFO 状态完成。

### SPECTRUM 信号链与状态绑定

- **频谱采集**：插件通过原厂 CI-V 临时打开/调整 Band Scope，读取 475 点扫描结果；
  每行历史同时记录当时的中心频率和跨度，频率或缩放改变后按新坐标轴重映射，
  避免旧轨迹错位。
- **3D 绘制**：历史行先做平滑和底噪分离，再按 33 条深度轨迹进行透视缩放、逐列遮挡、
  峰值保持和 RGB565 渐变填充；时间轴只向前推进，背景采用连续透视网格。
- **频段与模式**：计划表由业余段、广播段、CB 段和通用接收底带组成；跨段或跨业余
  频段时计算默认模式和滤波器，再通过 `06 mode filter` CI-V 命令同步到电台。
- **状态与按键**：功率、模式、频率、天调、NB/NR/NOTCH/AGC/COMP/VOX/BK-IN 等使用
  1.43 原厂 CI-V 或 RAM 状态；P.AMP/ATT、V/M、A/B 和系统命令调用原厂切换入口。
  `MULTI` 使用进程内临时调用钩子读取，正常退出时恢复原指令，不写 Flash。

## 构建

### 环境

- Linux 或 WSL
- Python 3.10+
- `arm-none-eabi-gcc`、`arm-none-eabi-objcopy`、`arm-none-eabi-nm`
- 自己合法取得的 IC-7300 v1.43 原厂固件，放在 `firmware/7300_143.dat`

已生成的字模、国家表、旗标和资源文件均已包含在仓库中，正常构建不需要重新生成。

### 构建 loader 和应用

```sh
git clone https://github.com/walker6253/ic7300-firmware-mod.git
cd ic7300-firmware-mod

mkdir -p firmware build
cp /path/to/7300_143.dat firmware/7300_143.dat

python3 sdk/loader/build.py firmware/7300_143.dat build/7300_143_L.dat
python3 sdk/tools/build_app.py -o build/CW.BIN app/main.c app/resample/resample.c
python3 sdk/tools/build_ft8.py -o build/FT8.BIN
python3 sdk/tools/build_app.py -o build/BPM.BIN \
  app-bpm/main.c app-bpm/bpm_decode.c app-bpm/bpm_coded.c \
  app-bpm/bpm_cn_assets.c
python3 sdk/tools/build_app.py -o build/SPECTRUM.BIN app-spectrum/main.c
```

CI 会自动编译 `CW.BIN`、`FT8.BIN`、`BPM.BIN` 和 `SPECTRUM.BIN`；原厂固件和
生成物不会进入 Git。

### 安装到电台

1. 备份 SD 卡、电台设置和原版 `7300_143.dat`。
2. 将 `build/7300_143_L.dat` 放入 SD 卡 `IC-7300/`，通过
   `MENU > SET > SD Card > Firmware Update` 刷写一次。
3. 将 `build/CW.BIN`、`build/FT8.BIN`、`build/BPM.BIN`、`build/SPECTRUM.BIN` 和
   [`sdcard/mods/FT8.CFG`](sdcard/mods/FT8.CFG) 放入 SD 卡 `\mods\`。
4. 以后更新应用只需替换对应 `.BIN`，不需要重刷 loader。插件可通过 `MENU` 第二页、
   `QUICK` 菜单或 `MENU > SET > SD Card` 中的 **MODS** 入口启动。
   从旧版升级时，把 SD 卡上的 `homebrew` 文件夹整体改名为 `mods` 即可保留
   原有 BIN、`FT8.CFG` 和 `.adi` 日志。

完整步骤、安全注意事项和回退方法见 [INSTALL_真机.md](INSTALL_真机.md)。

## 项目结构

```text
ic7300-firmware-mod/
├─ app/                       CW 解码应用
├─ app-ft8/                   FT8/FT4 解码、发射和完整界面
├─ app-bpm/                   BPM/WWV 授时解码与界面
├─ app-spectrum/              3D/2D 频谱、计划条与发射 HUD
├─ sdk/                       1.43 适配的 loader、运行时、头文件与构建脚本
├─ third_party/               构建所需第三方源码
├─ tools/icom_fw/             固件容器解析与重打包工具
├─ sdcard/mods/FT8.CFG        SD 卡配置模板
├─ LICENSES/                  第三方许可与声明
├─ README.md
└─ INSTALL_真机.md
```

## 验证

- GitHub Actions：编译 CW、FT8/FT4、BPM/WWV 与 SPECTRUM 应用。
- 模拟器：CW/FT8/FT4 解码、中英文界面、菜单、MULTI、发射音频、ALC 链路、
  自动/手动 QSO、发送列表、SD 配置、ADIF 日志和日志查询；BPM 高速时码（约 3 秒
  完成）、BPM 1kPPS 后备、BPM/WWV 60 秒时码与自动切频/退出恢复；SPECTRUM 3D/2D
  渲染、0.5k–500k 缩放、完整计划条、模式/FIL 联动、功能键绑定及发射 HUD 像素对齐。
- 真机：CW 解码、FT8/FT4 接收与发射、USB-D 音频、ALC、功率输出、QSO 日志以及
  原厂菜单/频率/模式交互。

## 参与贡献与安全

提交代码前请阅读 [CONTRIBUTING.md](CONTRIBUTING.md)。安全问题请按
[SECURITY.md](SECURITY.md) 私下报告。请勿提交原厂固件、生成后的 loader、个人日志
或凭据。

## 已知限制

- 仅供 IC-7300 v1.43 使用；其他主固件版本的地址不兼容。
- CW `MANUAL` 速度模式尚未读取电台 KEY SPEED 设置，暂时等同 `AUTO`。
- 真机发射前必须确认天线/假负载、频段、功率、驻波比和功放设置；建议先使用小功率
  和假负载验证。
- `SPECTRUM` 的显示/配色/语言等菜单设置当前只在本次插件运行期间有效，每次重新进入
  恢复默认值；频段计划跟随和 `FIL` 默认值仍会实时作用于电台。

## 许可证

项目原创代码采用 MIT License，见 [LICENSE](LICENSE)。Icom 商标及衍生材料的权属、
第三方组件许可和例外说明见 [NOTICE](NOTICE) 与 [`LICENSES/`](LICENSES/)。

## 致谢

以下项目为本实现提供了参考、基础工具或第三方组件，完整许可文本见 `NOTICE` 和
`LICENSES/`：

- [BI1BIF/IC-705-Firmware](https://github.com/BI1BIF/IC-705-Firmware)：CW 解码、
  FT8/FT4 交互与界面实现参考。
- [jeskko/ic7300-homebrew](https://github.com/jeskko/ic7300-homebrew)：IC-7300
  模拟器、loader、homebrew SDK 与逆向资料。
- [kgoba/ft8_lib](https://github.com/kgoba/ft8_lib)：FT8/FT4 编解码库。
- [sq6emm/icap-sdk](https://github.com/sq6emm/icap-sdk)：FIR 重采样器与 ICAP SDK 参考。
- [Guru-RF/OpenX6X00](https://github.com/Guru-RF/OpenX6X00)：3D 频谱轨迹、透视网格与
  瀑布调色板参考（相关调色板数据保留 LGPL-2.1-or-later 声明）。
- KISS FFT（BSD-3-Clause）。
- Noto Sans SC、Fusion Pixel、Ark Pixel（SIL Open Font License 1.1）。
- Barlow Condensed Bold（SIL Open Font License 1.1）。
- flag-icons（MIT）。
- DXCC 元数据（MIT）。
