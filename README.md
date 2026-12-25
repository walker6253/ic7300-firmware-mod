# IC-7300 1.43 Homebrew：IC-705 CW 解码 + FT8/FT4

[![CI](https://github.com/walker6253/ic7300-cw-143/actions/workflows/ci.yml/badge.svg)](https://github.com/walker6253/ic7300-cw-143/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

Unofficial IC-7300 v1.43 homebrew applications: an IC-705-style CW decoder and an
independent FT8/FT4 decoder/transmitter with automatic QSO handling and ADIF logging.
This project is not affiliated with or endorsed by Icom Inc.

> [!WARNING]
> Flashing modified firmware can brick the radio. Keep a verified recovery path and
> back up the SD card and radio settings before testing. No Icom firmware, loader
> binary, or build output is included in this repository; supply your own legally
> obtained IC-7300 v1.43 firmware and build locally.

把 IC-705 固件里的 CW 解码器（`cw-arm.c`，9 频点 Goertzel 音调检测 + 自适应点划时序
状态机）接到 IC-7300 1.43 的 SD 卡应用（homebrew app）上。

不依赖 ICAP 的 SKIM，不依赖 `7300_CUSTOM_143.dat`。解码算法与参数以 IC-705 的
`samples/cw-arm.c` / `samples/cw-j140-lab.c` 为准。

## FT8 / FT4 解码与发射（`FT8.BIN`）

另附一个与 CW 完全独立的 SD 卡应用：`build/FT8.BIN`。接收解码算法使用
[kgoba/ft8_lib](https://github.com/kgoba/ft8_lib)（FT8 15 秒槽、FT4 7.5 秒槽，
Costas 同步 + LDPC）；发射波形器按 IC-705 `j140_tx.c` 移植（Gaussian 脉冲整形、
32 位相位累加器 + 64 点正弦表，输出 8 kHz 语音 PCM 交给 7300 原生 TX 音频链）。
界面按 IC-705 固件 1.8.1 的 FT8/FT4 页面复刻：

- 上方保留 7300 原厂频率界面；下方是 705 式 16px 表头 + 十行列表
  （A/B 时隙、呼号前缀旗标、报文、QTH、dB、Hz、km）
- 标题行：英文 `LISTEN FT8/FT4 <当前页>/<实际总页数> A QTH dB Hz Km`，中文
  `守听FT8/FT4 <当前页>/<实际总页数> A 国家 强度 频率 距离`；页码按实际
  可见行数计算（例如 11 条显示 `1/2`，空列表显示 `1/1`），`A/B` 随当前时隙动态切换。
  标题行上移到 y=74 覆盖原厂
  `-5.0k/+5.0k` 跨度行并紧贴频率数字，顶部是贯穿列表全宽的 2px 进度条
- 右侧栏：与标题行顶边对齐的 `CALL` / `REPLY`（中文 `呼叫` / `回应`，未选择行
  时是 `CALL`，选中一条守听结果后变成 `REPLY`），其下是 `LOG / 日志` 通联日志
  查询入口和 `CLEAR / 清理` 守听解码列表清空键，以及底部菜单键 `MENU`
  （中文 `菜单`）；`AUTO / 自动` 与 `TX LIST / 发送列表` 已移入 `CALL/REPLY`
  页，原来的 `SEMI/半自动`、`FT8 RX/FT4 RX`、倒计时、页码、独立 `A/B`
  按钮都已移除
- 报文文字使用 705 的 8×14 位图字模（`ft-message-latin.ttf` 渲染），
  字宽与 705 的 `phase_width` 表一致；英文列名所需的小写 `d`/`z`/`m` 从同款
  Noto Sans SC 补齐，并加粗到与大写字母相同的笔画亮度，所以显示为准确的
  `dB` / `Hz` / `Km`
- **发送列表**：标题头与守听列表保持同一布局，显示
  `TX LIST FT8/FT4 <页>/<总页> A/B QTH dB Hz Km`；每一行也显示时隙、旗标、
  QTH、dB、Hz、Km。本台发出的 CQ 以及本台对其它呼号的所有回复都用红色显示，
  报文里直接保留“回复给谁”；其它电台点名本台的回复用金色显示。
  最新记录在最上，最多保留 10 页（100 条）；每一次 CQ 和每一次回复都独立记录，
  不再对重复报文去重；在发送列表页旋转 MULTI 可选择行，到页边自动翻页。
  发送列表右侧 `BACK / 返回` 回到发射页，其下新增 `CLEAR / 清空` 可直接清空
  发送列表；中断或完成一次通联后，不再把对方后续重复报文继续追加到发送列表
- **QSO 通联日志**：每次手动或自动 QSO 完整走到最终 `73` 时，自动追加写入
  SD 卡 `C:\homebrew\<本台呼号><YYYYMMDD>.adi`，例如
  `C:\homebrew\N0CALL20261225.adi`；扩展名保持小写 `.adi`，每天一个独立文件。
  同一呼号当天多次通联只向当天文件末尾追加，次日自动创建新文件。
  格式为标准 ADIF 3.1.0（含 `ADIF_VER`、
  `PROGRAMID`、`EOH` 文件头，以及 `QSO_DATE`、`TIME_ON`、`MODE`、`FREQ`、
  `CALL`、`GRIDSQUARE`、`MY_GRIDSQUARE`、`STATION_CALLSIGN`、`RST_SENT`、
  `RST_RCVD`、`EOR` 标签），可直接导入常见业余无线电日志软件。
  首次使用会创建文件，以后和重启 App 后都显式 seek 到末尾追加，不覆盖旧记录。
  主界面点 `LOG / 日志` 打开查询列表：自动扫描 `\homebrew` 下所有
  `<呼号><YYYYMMDD>.adi` 日文件并按通联时间合并，最新在最上，显示时间、旗标、
  呼号、网格、
  发送/接收报告、kHz、Km、模式；最多载入最近 200 条，MULTI 可选行并跨页，
  中英文界面均支持
- 默认英文界面；设置页 `LANGUAGE` 切换中文后，整个 FT8 页面（标题、列名、
  右侧按键、菜单、按钮）和 QTH 国家名都使用中文。中文 QTH 使用 705 的
  Noto Sans SC 子集栅格化 16×15 字模（如 `美国`、`英格兰`），并做 2px
  基线校正对齐英文行的视觉中心；列表不再绘制行分隔线，CQ 过滤结果紧凑排列
- 点右下角 `MENU/菜单` 打开的设置页包含：`MY CALL`、`MY GRID`、`TX SLOT`、
  `TX TONE`、`LANGUAGE`、
  `CQ FILTER`、`FT MODE`、`DISTANCE`（已移除 `CLEAR LIST / 清空列表`）。
  `MY CALL` / `MY GRID`
  提供 4×9 字母数字键盘；`MY GRID` 的 4/6 位 Maidenhead 网格也用于计算 KM 列距离。
  `MY CALL` 启动时优先自动读取 7300 电台原生设置，也可在 App 内修改。设置页
  改为每页 6 项、每行 30 px 的大触控行距，标题显示当前页；旋转 MULTI 可逐行
  移动高亮，到页尾/页首自动翻到下一页/上一页
- **启动配置文件**：FT8 App 启动时读取 SD 卡 `\homebrew\FT8.CFG`，项目内模板为
  `sdcard/homebrew/FT8.CFG`。文件不存在时，App 会自动生成一份完整模板。可直接用
  电脑文本编辑器修改：`MY_CALL`（3-6 位呼号，留空沿用电台原厂呼号）、`MY_GRID`
  （4 或 6 位 Maidenhead 网格，留空则不设置）、`TX_SLOT`（`A` 或 `B`）、
  `TX_TONE`（`200`-`2800`）、`LANGUAGE`（`EN` 或 `ZH`）、`CQ_FILTER`
  （`ALL` 或 `CQ`）、`FT_MODE`（`FT8` 或 `FT4`）、`DISTANCE`（`ON` 或 `OFF`）。
  每行写一个 `KEY=VALUE`，`#` 或 `;` 开头的行为注释；文件使用 UTF-8/ASCII，无效项
  会被忽略。配置只在 App 启动时读取一次，修改后重新打开 FT8 App 生效；App 设置页
  里的临时修改不会自动回写配置文件
- 时隙进度和标题行 A/B 统一读取 1.43 RTC 影子（`fw_rtc_snapshot`），
  且只在 15s/7.5s 整点边界切换时隙。调度逻辑按 IC-705 接收端复刻：捕获过程中
  每完成一块 FFT 就用 `ftx_sync_range()` 增量搜索同步候选并累积堆；边界只收尾、
  快照瀑布图、交换候选 bank 并立即继续采集下一时隙；LDPC 在界面循环中按
  705 worker 预算分片执行（每片最多 8 个候选或约 90 ms），每片后让出 CPU，
  解出一条立即发布。双瀑布快照 + 三候选 bank 提供一格待解码队列：上一轮还没
  跑完时，新时隙先排队而不是在边界被截断。列表按每个时隙累积，最新在最前，
  最多 10 页（100 条），同文本且频率差 ≤15 Hz 的重复候选按 705 `decode_one()`
  规则去重。模拟器 RTC 未设置时回退到启动单调时钟
- 标题/列表区域由 App 临时全量接管输入并自行调用固件输入轮询，只把
  `y < 74` 的触摸交给原厂 UI，因此点击 LISTEN 不会命中后面的频谱
- FT8 可见期间动态替换 1.43 `main_idle_loop` 的 MULTI 消费入口：旋转 MULTI
  在守听列表、发送列表和设置菜单都能上下选择行、到页边自动翻页；按下 MULTI 时恢复原厂处理，
  打开 RF POWER / MIC GAIN / COMP / MONITOR 弹窗。弹窗打开期间 GR3 只裁剪到左侧
  374 px，右侧显示原厂功率弹窗，FT8 面板仍保留并持续刷新；按机身 EXIT 或点
  屏幕返回箭头关闭弹窗后都会恢复 480 px 全宽和列表 MULTI 选择
- 左侧半区触摸 = 选中/取消一行；在 `MENU/菜单 → FT MODE` 切换
  FT8 / FT4；机身 `EXIT` 退出
- 电台打开 MENU / FUNCTION / 模式选择 / 频率弹窗时，FT8 面板通过
  `hb_radio_overlay_active()` 检测并隐藏 GR3、释放输入接管；回到主屏自动恢复。
  面板隐藏期间解码、连续发射和自动通联继续运行，不会因为看菜单而停发
- **发射页面**：列表右侧 `CALL/REPLY` 打开 TX 页面，右侧按钮与标题行对齐，
  依次为 `SEND/CUT/STOP`、`AUTO`、`TX LIST`、`BACK`；原 `SLOT A/B`、`HZ -`、
  `HZ +` 三个按钮已移除，时隙和音调仍可在 `MENU` 中调整。未选中行时生成
  `CQ <MYCALL> <GRID>`；选中一条解码结果时按内容生成回复草稿（网格、
  `+/-xx`、`R+/-xx`、`RR73`、`73`）。打开草稿页绝不会自动按键发射；处于等待
  发射或正在发射时，第一个按钮切换为红色的 `STOP / 停止`（或 `CUT / 切断`）
- **手动连续呼叫与自动通联**：在发射页按 `SEND` 后，本台会按所选 A/B 时隙持续
  重发当前 CQ 或回复，不再发一轮就自动停；收到对方点名本台的回复后，自动转入
  `GRID → 报告 → R报告 → RR73 → 73`，发送 `RR73` 后继续守住目标直到收到对方
  `73`（或对方发 `RR73` 时本台发完 `73`）才结束。手动 `SEND` 与 AUTO 共用同一套
  完整通联状态机。`AUTO / 自动` 打开后，
  未选中目标时会守听新解码，优先点名给本台的报文，其次新 CQ；选中目标时锁定该台
  完成整段 QSO。自动模式不会因重发次数自动放弃，也不会自动把 `AUTO` 关掉；
  `AUTO` 开启期间 `SEND / 发送` 按钮禁用，防止手动发射与自动状态机争用；
  关闭 `AUTO / 自动` 才会退出自动循环。切换发送列表、设置页、机身 MENU 或原厂
  MULTI 功率弹窗都不会中断正在进行的发射；`CUT`、`EXIT`、切换模式/VFO/频率
  仍作为硬安全条件立即停发
- **发射安全互锁**：只有电台处于 **USB-D** 才允许 `SEND`；普通 USB、LSB、
  CW、AM、FM 等模式会显示 `USE USB-D` / `请切到 USB-D` 并拒绝发射。
  `SEND` 等到所选 A/B 时隙边界后，通过 7300 原生 TRANSMIT 键路径请求 PTT，
  约 500 ms 后把同一份 8 kHz FT8/FT4 PCM 同时写入两个原厂 `DR_AF` 6 样本环：
  监听/扬声器环（`0x203fbcc0`，13 槽）和 Voice-TX 发射环
  （`0x203fbd5e`，8 槽、预留 1 个空槽）。音频由 0.75 ms 的 SSIF 音频中断
  回填到高水位，每次只写入 6 个样本（0.75 ms），不会因界面主循环卡顿而断音；
  完整发送一个 12.64 s（FT8）或 5.04 s（FT4）时隙后自动释放。
- **随时停发**：`CUT`、机身 `EXIT`、关闭 `AUTO / 自动`、模式变化、VFO 切换或
  发射频率变化都会立即清空待发语音记录、停止音频并释放 PTT；普通
  MENU / FUNCTION / 频率弹窗隐藏面板，MULTI 功率弹窗保留左侧 FT8 面板，都不打断
  发射。退出应用最多等待 5 秒完成有界释放
- **时隙边界与解码同步**：QSO 发射在边界后保留最多 300 ms 的解码发布等待窗口；
  若对方的新回复在边界后才被解出，会立即取消上一条报文的重发，并在当前时隙
  320 ms 容忍窗口内改发新的 QSO 阶段，不再因为慢几十毫秒而整轮重发旧报文。
- **PTT 按键建立与重试**：合成 TRANSMIT 键只在扫描器真正看到 `0→1` 新边沿时才
  算已发送，发送前会先把残留的高电平影子位走完释放扫描；若 `FW_TX` 仍为低，
  会以 250 ms 间隔安全重试，最多等待 2 s，避免真机第二次回复时一次按键被扫描器
  吞掉后直接显示 `TX DENIED / 发射被拒绝`。
- **扫描器加速与迟到起音**：发射按键期间 App 会在一次输入服务里把“一轮只消费一个
  按键字节”的原厂扫描器主动推进到 TRANSMIT 字节，避免绘制/解码循环把第二次回复
  的 PTT 延迟几百毫秒；PTT 真正建立后按实际建链时间给 120 ms 稳定时间再起 8 kHz
  音频，只要仍在当前时隙的 1400 ms 容忍窗口内就继续发射，不再把迟到误判为
  `SLOT MISSED / 错过时隙`。
- TX 页面按钮：`SEND/CUT/STOP`、`AUTO`、`TX LIST`、`BACK`。
  设置页里的修改仍是本次运行的会话级设置；需要每次启动自动加载时，把默认值写入
  SD 卡 `\homebrew\FT8.CFG`
- **ALC 与发射音频链**：1.43 DSP 程序实际会读取 `P[0x4B]`，把 `DR_AF` 发射环
  的音频乘以 byte1/255；空闲值 `4B000000` 会让发射音频变成 0，原厂 Voice-TX
  播放时该值为 `4B008000`。本版在 FT8/FT4 发射期间沿原厂 Voice-TX 链路驱动
  `0x203de1c9 = 0x80`、`0x203df208 = 0x80`，并临时把状态镜像
  `0x203903f6` 保持为原厂 Voice-TX 的 `0x9000`，使 DSP 配置稳定输出
  `4B008000`；停止后恢复原状态。监听环 `0x203fbcc0` 同时收到相同 PCM，
  因此扬声器能听到 FT8/FT4 发射音，发射环 `0x203fbd5e` 则进入 DSP 发射链。
  只要电台处于 `USB-D`、`RF POWER` 正常且天线/假负载正确，50 W 设置下应能
  正常产生 ALC；无需修改 `USB MOD Level`

模拟器已验证：FT8/FT4 注入 `CQ TEST AB1CD JO43 @1500 Hz` 每时隙解出去重后的
1 条报文；捕获第 92 块时增量搜索已推进到 time offset 14 且候选堆已有 4 条，
首条结果在解码任务尚未结束时就已发布。设置页、`JO01` 网格输入、中文 QTH、
`JO43 → 7596 km` 距离及四类电台弹窗隐藏/恢复均通过。发射端到端测试已通过：
中文 TX 页、USB-D 拒绝电平互锁、等待时隙、原生 TRANSMIT PTT、TX R 槽非零
8 kHz 波形、完整 FT8 时隙自动释放、CUT、EXIT、调频中止、回复草稿及 RX 回归。
新一版回归覆盖：11 条结果/发送记录的实际页码 `1/2`、发送列表红/金双色且
重复 CQ 不再去重、发送列表与守听一致的完整标题/列、MULTI 在发送列表中选行并跨页、
选中守听行后 CALL→REPLY、按钮迁移到 CALL/REPLY 页且与标题对齐、手动 CQ
无限续发、自动/手动完整推进到最终 `73`、中断后不再持续记录对方报文、机身 MENU 与
原厂 MULTI 功率弹窗显示在最前且不打断 TX（MULTI 时左侧 FT8 面板保留）、监听环与
发射环持续保持高水位、对方 `RR73` 优先于合法网格格式被识别为 `73` 回复而不再误发
信号报告、DSP 命令在发射期间稳定为
`4B008000` 且结束后恢复 `4B000000`、两路 SSIF 发射峰值以及 FT8/FT4 RX 回归。
本版还验证了 MULTI 弹窗用屏幕返回箭头关闭后恢复 480 px 全宽，以及时隙边界后
50～120 ms 才发布对方 `-18` 时，本台不会重发 `OM44`，而是在同一时隙改发 `R-11`
并把发送列表最新一行更新为该报文；改发后的 `R-11` 进入 `TX_SOUND` 后持续
2 秒保持发射状态和 `FW_TX=1`，不会在一秒附近掉回 `TX DENIED`。同时额外通过了
强制迟到 PTT 回归：把原音频基准时间拨到过去后，App 仍会按实际建链时间对齐并进入
`TX_SOUND`，不会误报 `SLOT MISSED`。QSO 日志回归覆盖主界面 `LOG` 入口、
12 条预置记录解析、中英文表头、字段列、MULTI 跨页和 MENU/BACK 返回；SD 卡
端到端测试覆盖完整 QSO 后自动写入 `<呼号><YYYYMMDD>.adi`、同日重启后第二次
QSO 追加到同一文件、次日自动新建第二天的 `.adi` 文件，以及查询列表扫描多个
日文件并按时间合并排序。配置文件回归覆盖：缺少 `FT8.CFG` 时自动生成模板，以及
启动时正确加载 CALL、GRID、时隙、音调、语言、CQ 过滤、FT8/FT4 模式和距离开关。
界面回归还验证了主界面守听列表清理、发送列表清空、设置菜单 30 px 行距与 MULTI
跨页、菜单已移除 `CLEAR LIST`、AUTO 开启后 SEND 被禁用，以及 STOP/CUT 按钮
实际像素为红色。

## 组成

```
ic7300-cw-143/
  firmware/7300_143.dat        用户自备的原厂 1.43 固件（不随仓库分发）
  sdk/                         jeskko homebrew SDK 的 1.43 适配分支（MIT）
    include/hb/firmware.h      全部 1.43 地址
    include/hb/abi.h           HB_FW_143
    loader/build.py            1.43 的钩子点 + SD 菜单行补丁
    loader/loader.c            loader（fw_build=0x0143）
    runtime/*.c                运行时（fw_build 检查改为 1.43）
  app/
    cw-arm.c                   IC-705 CW 解码器（原样，未改）
    cw-audio-spectrum.h        IC-705 音频频谱（AUTO 跟音用，原样）
    resample/                  ICAP 的 12k→8k FIR 重采样器（原样）
    main.c                     7300 应用：音频→重采样→解码→显示/交互
  app-ft8/
    main.c                     FT8/FT4 解码/发射 + 705 式界面
    ftx_tx.c/.h                IC-705 式 FT8/FT4 8 kHz TX 波形器
    ftx_assets.c/.h            705 字模、中文界面/QTH 字模、旗标、国家前缀查表
    ft8_shim.c                 libc shim
  build/                       本地构建输出（不提交 Git）
  third_party/ft8_lib/         FT8/FT4 解码库（MIT）
  sdcard/homebrew/FT8.CFG      FT8 启动配置模板（复制到 SD 卡 \homebrew\FT8.CFG）
  LICENSES/                    第三方许可与上游声明
  tools/icom_fw/               容器解包/重打包（1.43 容器格式未变）
```

## 已经验证（QEMU 模拟器）

- 1.43 官方固件能在现有 `qemu-machine` 里启动到主屏（WSL 的 `scif.c` 已有 1.43 适配）
- `hb_loader_143.dat` 能启动，MENU → SET → SD Card → Homebrew Apps 出现
  `HOMEBREW APPS`，列出 SD 卡上的 `CW.BIN`
- 点 `CW` 启动应用 ⇒ 全屏 `CW DECODE`，注入 600 Hz / 20 WPM 音频（20 WPM 属于
  12k→8k 重采样后的 8 kHz 80 样本块）解出 `CQ TEST 123`
- 离线（PC）管线 12k WAV → 重采样 → 解码：`CQ TEST 123`，dot=6

## 界面：与 IC-705 的 CW 页面一致

布局、字号、颜色、坐标取自 705 的 `samples/cw-j140-lab.c`，并用 705 的
`docs/images/native-demos/cw-19.png` 逐像素测量校正：

- 上屏保留电台原厂主界面（705 的 CW 页只盖下半屏）；`hb_gfx_set_top(149)` 把
  GR3 层改到 y=149 起，`x=2 / 287 / 382 / 478` 分隔线与 y=149/164/237 横线
- 标题条：`CW DECODE`（s-14 居中 x=240, 基线 161）；右侧 `AUTO`（x=392）与
  `20 WPM`（x=449），s-11
- 绿色 RX 正文（RGB565 0x06c0，与 705 的 `0x00dc00ff` 一致）s-15，4 行基线
  y=182/198/214/230，x=8；满 4 行整行上滚（改写自 705 的 `rx_page_layout`）
- 波形窗 x=291..378（640 ms、80 组×64 样本）、频谱 `300-1250` x=387..473
  （20 bin Goertzel，`cw-audio-spectrum.h`）、瀑布 HIST=33 行
- 底部五个软键（x=2+k*96, y=241, 93×29）：`< 1 >`、`HOLD/CLR`、空、`TX MEM`
  （灰）、`SET`；按键渐变与 705 截图逐行一致
- 字体：用 7300 固件 chunk1 里与 705 同款的 `ICOMp_UD_Medium_JP`（同一 SHA-256）
  离线栅格化成 10/11/12/14/15/17 px 点阵字库 `app/font705.h`，字宽 1/64 像素单位，
  与 705 的 `receive_advance` 表完全一致（207 px / 101 px 校验通过）
- 对比 705 截图，各段文字的水平范围逐项一致

## 1.43 地址重定位依据

1.43 主程序仍以 `0x20005000` 为基址，大小与 1.42 一样是 3,738,392 字节。代码/数据被
分成了几段连续平移：

| 1.42 区间 | 1.43 偏移 |
|---|---|
| `0x20005000`–`0x2002c000` | 0 |
| `0x2002c000`–`0x20052000` | +0x24 |
| `0x20052000`–`0x2014e800` | +0x1c |
| `0x20185000`–`0x20360000`（表/字符串/注册表） | +0x20 |
| RAM（`0x2039xxxx` 起） | 不变 |

按这条规则改了：

| 项 | 1.42 | 1.43 |
|---|---|---|
| idle 钩子点 (`bl civ_tx_pump`) | `0x20052f64` | `0x20052f80` |
| input 钩子点 (`bl ui_input_poll_tick`) | `0x20052f24` | `0x20052f40` |
| audio 钩子点 (`bl ssif_rx0L_ring_push36`) | `0x200606d8` | `0x200606f4` |
| `fw_ssif_rx0L_ring_push36` | `0x2005fb28` | `0x2005fb44` |
| `fw_ui_input_poll_tick` | `0x2002fca8` | `0x2002fccc` |
| `fw_file_open/read/close` | `0x200bc5f4…` | `0x200bc610…` |
| `fw_dir_open/read/close` | `0x200bc2b4…` | `0x200bc2d0…` |
| `fw_operating_mode_change_dispatch` | `0x2005807c` | `0x20058098` |
| `FW_PLACEHOLDER_ACTION/QUERY` | `0x20041b48/4c` | `0x20041b6c/70` |
| SD 注册表（count 8） | `0x20199500` | `0x20199520` |
| SD 列表 | `0x201990bc` | `0x201990dc` |
| 目录基址 | `0x2018ed48` | `0x2018ed68` |
| 空位终点（新行/列表/标签落点） | `0x201998cc` | `0x201998ec` |
| settings registry | `0x201993e0` | `0x20199400` |
| screen descriptors | `0x2018fe24` | `0x2018fe44` |
| dialog items | `0x2018b8f0` | `0x2018b910` |
| message records | `0x2032c91c` | `0x2032c93c` |

RAM 变量（`fw_fp_regs 0x203dcab6`、`fw_tick_ms 0x20390a78`、`fw_current_screen
0x203de17f`、`fw_list_cursor 0x20390222`、`fw_saved_cursor 0x203de4cc`、
`fw_dialog_state 0x2039c584`）地址不变。

## 构建

依赖：Python 3.10+、`arm-none-eabi-gcc`/binutils。生成资源脚本还需要
Pillow、`cty.dat`、`dxcc_list.json`、`flag-icons` 和 IC-705 字体；已生成的
资产文件随源码提交，普通构建无需重新生成。将自己的原厂固件放到
`firmware/7300_143.dat`（该文件被 `.gitignore` 排除）后，在仓库根目录运行：

```sh
cd ic7300-cw-143
mkdir -p build
python3 sdk/loader/build.py firmware/7300_143.dat build/hb_loader_143.dat
python3 sdk/tools/build_app.py -o build/CW.BIN app/main.c app/resample/resample.c
python3 sdk/tools/build_ft8.py -o build/FT8.BIN
```

只有修改字模、国家表或旗标时才需要先设置生成脚本中说明的环境变量并重新运行
`gen_ft8_ui_assets.py` / `gen_ft8_assets.py`。

## 装到电台（与 ICAP 相同的方式）

1. 备份 SD 卡和电台设置。
2. 把 `build/hb_loader_143.dat` 改名成 `7300_999.dat` 之类的名字放进 SD 卡 `IC-7300/`
   目录，用 SET › SD Card › Firmware Update 刷一次 loader。
3. 把 `build/CW.BIN` 放进 SD 卡 `\homebrew\CW.BIN`。
4. MENU › SET › SD Card › Homebrew Apps。

FT8/FT4 另需把 `build/FT8.BIN` 和 `sdcard/homebrew/FT8.CFG` 放入 SD 卡
`\homebrew\`。详细步骤见 [INSTALL_真机.md](INSTALL_真机.md)。

## 风险

这是自制固件：真机风险自担。上游的 loader 本身只在模拟器验证过（1.42），
1.43 版也没有上过真机。

## 已知限制

- 音频块丢失（模拟器：`hb_audio_gaps()`，一次 10–30 秒的解码里约 400 块）
  由 SDK 的 `audio.c` 做线性插值补上，偶发插值样本会让个别字符变成 `~`。
- 默认 `FILTER FIX 600 Hz`（与 705 本台默认一致）。软键与 705 一致：`< 1 >` / `< 2 >` 翻页、
  `HOLD/CLR`（短按冻结，按住 1 s 清屏）、`ADJ` 调整页（THRESH / FILTER / SPEED）、
  `SET` 颜色页（FFT / 波形 / RX 文字，R/G/B，DEF 复位）、`EXIT` 退出；
  `FILTER` 默认 `FIX 600 Hz`。
- 输入是“部分接管”（loader 的 `input_grab = 2`）：上半屏触摸、主旋钮和除 `EXIT` 外的
  全部实体按键都还给电台，只有下半屏 CW 面板的触摸和 `EXIT` 归 App。这样在 CW 解码
  界面里仍可调频率、切模式、开 MENU/FUNCTION；按 `EXIT` 关掉 App。
- 电台打开自己的界面（MENU / FUNCTION / 模式选择 / BAND STACKING REGISTER / 弹窗 /
  设置页）时，CW/FT8 App 通过固件状态（`fw_touch_page`、`g_dialog_state`、
  `fw_current_screen`）检测到并自动隐藏面板、交还全部输入；回到主屏自动恢复。
  隐藏与关闭时用 `gr3_update(0x111)` 提交 VDC5 影子寄存器，这是真机与模拟器
  行为一致的必需条件。
- MANUAL 速度模式需要读取电台的 KEY SPEED 设置（705 的 `key_half_ms`），7300 这边
  还没接，MANUAL 暂时等同 AUTO（LOCK/AUTO 已生效）。
- 没有 705 的语音输出。
- 真机（1.43）上已跑通：上半屏 GR2 主界面 + 下半屏 CW 面板、触摸、EXIT 退出。
- FT8/FT4 发射必须先切到 **USB-D**，并自行确认天线、功率、频段和功放设置。
  手动 `SEND` 与 `AUTO` 都会持续/自动完成整段 QSO；`CUT`、`EXIT` 和模式/频率
  变化仍会硬停发。

## 许可证与上游来源

本项目原创代码采用 MIT License，见 [LICENSE](LICENSE)。不包含 Icom 原厂固件；
`sdk/`、`third_party/ft8_lib/`、从 IC-705 固件项目移植的代码和字体/图标等第三方
材料按各自原许可或声明使用，完整说明见 [NOTICE](NOTICE)、
[AUTHORS.md](AUTHORS.md) 和 `LICENSES/`。
