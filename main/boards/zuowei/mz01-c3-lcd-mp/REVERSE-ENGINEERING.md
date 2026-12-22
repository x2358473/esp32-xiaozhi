# zuowei-c3-realtime-lcd-mp 固件逆向记录

## 1. 输入与工具

- 设备：`SKU=zuowei-c3-realtime-lcd-mp`，ESP32-C3 rev v0.4，8 MB Flash，MAC
  `b0:a6:04:57:bd:7c`。原生 USB-Serial/JTAG 枚举为 COM4，esptool 识别为 ESP32-C3 (QFN32)。
- 出厂固件：`xiaozhi 1.9.3`，ESP-IDF `v5.5.1-dirty`，编译时间 `Oct 15 2025 19:03:50`。
- 整片备份：`backups/zuowei-c3-realtime-lcd-mp/factory-1.9.3-full-8m.bin`，大小
  8,388,608 字节，SHA-256
  `e62e80e2dc20bb0dca054b9e56a5c5a81e7ef2ead6c788efa6fba7bcc505208c`。
- 备份后提取 ota_0@0x100000，重建为 ELF32 RISC-V（`e_machine=243`）文件
  `factory-app-1.9.3.elf`，上传到 `xz:/root/zuowei-re/`。Ghidra 自动识别
  `RISCV:LE:32:AndeStar_v5`，分析出 9433 个函数；IDA 9.5 用同一 ELF 做反汇编/交叉引用。
  本仓库原来的 `tools/rebuild_elf.py` 把机器类型写死为 Xtensa，不能用于本板；重建脚本
  是备份目录里的 `rebuild_elf_rv32.py`。

## 2. 出厂分区（整片备份 0x8000 实测）

| 分区 | 类型 | 偏移 | 大小 |
|---|---|---|---|
| nvs | data/nvs | 0x009000 | 16 KB |
| otadata | data/ota | 0x00D000 | 8 KB |
| phy_init | data/phy | 0x00F000 | 4 KB |
| model | data (0x82) | 0x010000 | 960 KB（仅 4 个非 FF 字节） |
| ota_0 | app/ota_0 | 0x100000 | 3584 KB（活动槽，序列 1） |
| ota_1 | app/ota_1 | 0x480000 | 3584 KB（空） |

这与仓库 `partitions/v2/8m.csv` 不同：上游布局 app 从 0x20000 开始，并在 0x600000
放 2 MB assets。首次刷上游布局需要更新 bootloader/分区表/otadata/app/assets，但应保留
0x9000–0xD000 的 NVS；整片出厂备份是回退路径。

## 3. 配置 getter 与板级构造

`BoardJsonCfg` 是 NVS 中 JSON 配置的封装。本机出厂 NVS 没有该配置，`0x4201c188`
返回 fallback vtable `0x3c1df79c`，所以实际硬件参数来自其默认 getter：

- `GetInt` @0x4201b9be，索引 0..13 默认值：
  `[9, 8, 7, 20, 10, 21, 4, 13, 1, 0, 3, 12, 2, 5]`
- `GetBool` @0x4201ba32：索引 0,1,2,3,6,9..14 为真；4,5,7,8 为假。
- `GetFloat` @0x4201ba5c：索引 0=680、1=557、5=240、6=240、8=270，其余走调用方默认值。
- 真实 NVS JSON 版本的解释函数在 `0x4201bc04`（Int）、`0x4201bdfc`（Bool）、
  `0x4201bff6`（Float）；JSON 树根键包括 button/audio_codec/battery/power/display/iot 等。

板级构造函数 `0x4202054e` 设置 vtable `0x3c1df7cc`，顺序为：

1. 从默认配置取三路按键与音频引脚；
2. `0x4201e3e4`：构造电池/充电监视对象（字段 +0x3c）；
3. `0x4201cad2`：GPIO13 配输出、上拉、拉高；构造 PowerSaveTimer（+0x38）；
4. `0x4201ce1c`：注册按键回调；
5. `0x4201e940`：初始化 SPI + ST7789 + 显示对象（+0x30），创建背光（+0x34）；
6. `0x4201ff30`：注册厂家 MCP 工具（屏幕角度、自动关机、闹钟、版本/升级）。

## 4. 硬件参数（均为上述默认配置或反汇编实参）

| 功能 | 参数 |
|---|---|
| 屏幕 | ST7789, SPI2_HOST；MOSI=GPIO1, SCLK=GPIO3, CS=GPIO12, DC=GPIO0, RST=GPIO2 |
| 屏幕时序 | 240×240；io spi_mode=3, pclk=60 MHz, trans_queue_depth=10；RGB 元素序；16 bpp |
| 屏幕方向 | 出厂配置默认：swap_xy=false, mirror_x=false, mirror_y=false, invert_color=true；配置角度参数 270。`ZwLcdDisplayMp` 使用 `sw_rotate=0` 的硬件旋转，并将逻辑角度映射为 `LV_DISPLAY_ROTATION_90` 与 offset(80,0) |
| 背光 | GPIO5，invert=false，25 kHz（`0x42018ec4`） |
| 音频 | VB6824 外部语音引擎；UART TX=GPIO20, RX=GPIO10；16 kHz 单声道；Opus 16k/20ms 输入、PCM 输出 |
| 电源保持 | GPIO13 输出、上拉、拉高；电源键长按回调 `0x4201c6d6` 直接写 0 |
| 充电检测 | GPIO21 输入；`0x420d4118` 读高电平=1 为充电中 |
| 电池 ADC | ADC1 channel 4（GPIO4）；12 dB、12 bit、Curve Fitting；3 点平均；约 1 s 采样；每 60 次重算 |
| 电池曲线 | voltage_min=557、voltage_max=680（默认 getter 的 int 转换），6 段点线性插值；≤557→0%，≥680→100% |

### 4.1 音频

`VbAduioCodec` 构造 `0x420214ec` 设置输入/输出 16000 Hz，并调用 `0x4202271c(tx=20,rx=10)`。
其行为与仓库已有 `main/vendor/vb6824/vb6824.c` 相符；本地参考仓库 DOIT_AI 中的
`libs/idf5.5/libesp32c3.a` 可链接本板。原仓库的 `libesp32s3.a` 是 Xtensa 对象，C3 不能用。
新增库放在 `main/vendor/vb6824/libesp32c3.a`，仅在选中本板时链接，并补充 `esp_ringbuf` 依赖。

### 4.2 按键（`0x4201ce1c` 注册）

| GPIO | 事件 | 回调/行为 |
|---|---|---|
| 9 | 单击 | `0x420209f0`：处理 OTA 模式后调用 `Application::ToggleChatState`；启动态用于配网 |
| 9 | 长按 3 s | `0x4201c6d6`：GPIO13 写 0，释放电源自锁 |
| 9 | 连击完成 | `0x4201cc9e`：连击 >=3 等分支进入配网/升级；本适配暂只保留单击/长按 |
| 8 | 音量+ | `0x4201fab6` 与组合键状态机；长按 `0x4201cd8a` 把音量设到 100 |
| 7 | 音量− | `0x4201fd84` 与组合键状态机；长按 `0x4201cdd4` 静音到 0 |
| 8+7 | 同时按下 | 两者按下/抬起状态（+0x48/+0x4C/+0x50）组合后 `0x4201db38` 切换 realtime 开关 |

出厂 Button 构造为 `Button(gpio, active_high=false, long_press_time=3000)`（音量键长按
阈值在注册处会按各自实现处理）。当前适配实现单击 ±10、长按 100/0、电源单击切对话、
启动态配网、长按断电；双键按下/抬起状态也可切换 realtime。实际按键效果需实物复核。

### 4.3 2026-12-22 实机显示修正

重新核对原厂 `0x4201e940`、`0x4201e534`、`0x4201d548` 后确认：原厂 AngleMap 本身
不是软件像素旋转。显示配置 flags=0x9，只开 `buff_dma` 与 `swap_bytes`，`sw_rotate`
位为 0。默认基础角度 270°生成 `[270,0,90,180]` 的映射表，默认逻辑角度 0 最终调用
`lv_display_set_rotation(display, LV_DISPLAY_ROTATION_90)` 和
`lv_display_set_offset(display, 80, 0)`，由 ST7789 硬件扫描方向完成旋转，offset 把
240×240 窗口居中到 240×320 GRAM。

适配过程先后踩过两次坑：直接写 `swap_xy+mirror_y` 但漏了 offset(80,0)，导致刷新窗口
落到错误区域并出现部分雪花；改为软件旋转后用了 `LV_DISPLAY_ROTATION_270`（顺时针
90°，与所需逆时针 90°相差 180°），方向倒置且额外占用约 9.6 KB SRAM。最终
`SpiLcdDisplay` 增加默认 `LV_DISPLAY_ROTATION_0` 的参数，本板用硬件
`LV_DISPLAY_ROTATION_90` + offset(80,0)，与其他板兼容。

表情方面，`noto-color-emoji_64` 资产没有 `robot_2`，板级映射到 `neutral`。C3 无 PSRAM，
LVGL 图像缓存为 0，运行时 LodePNG 解码 PNG 需要临时缓冲并有内存不足风险；最终把资产内
21 张 64×61 彩色表情预解码成 RGB565A8 静态位图，由板级 `SetEmotion` 直接设置，
保留机器人到 neutral 的回退映射。板级同时参考白日梦话实现暗色三段布局与顶栏
“音量 N”1.5 秒提示。构建 d 启动日志确认静态表情 64×61，空闲
`free sram: 35132 minimal sram: 15976`，进入 `idle`。

## 5. 当前适配与验证

- 新板目录：`main/boards/zuowei/mz01-c3-lcd-mp/`，type 使用出厂 SKU
  `zuowei-c3-realtime-lcd-mp`，target `esp32c3`。
- 注册：`main/Kconfig.projbuild` 的 `BOARD_TYPE_ZUOWEI_C3_REALTIME_LCD_MP`，
  `main/CMakeLists.txt` 设 BOARD_DIR、内置字体、VB6824 源文件与 C3 库链接；
  并在 main 的 PRIV_REQUIRES 增加 `esp_ringbuf`（IDF 6.1 头文件
  `freertos/ringbuf.h` 来自该组件）。
- 构建（xz）：`python3 scripts/build.py zuowei/mz01-c3-lcd-mp --name zuowei-c3-realtime-lcd-mp --language zh-CN --wake-word disabled`
  需 `IDF_SKIP_CHECK_SUBMODULES=1`，ESP-IDF `v6.1-dirty`。成功产物 app 2.1 MB、assets 949 KB。
- 实机刷写（COM4，esptool v5.7.0，921600）：bootloader 0x0、partition 0x8000、
  otadata 0xD000、app 0x20000、assets 0x600000；所有块 Hash verified。未写 NVS。
- 启动日志确认：`App version: 2.6.0`、`SKU=zuowei-c3-realtime-lcd-mp`、
  `Running partition: ota_0`，VB6824 codec 初始化，Wi-Fi 获取 IP，OTA 检查完成，
  `StateMachine: idle`；约持续运行 20 s 未见重启。电池 monitor 读到 100%、约 693 mV、
  充电中。日志保存在 `backups/zuowei-c3-realtime-lcd-mp/build-20261222/`。
- 仍需实机人工确认：屏幕显示方向/颜色、音频实际收发和唤醒词、按键手感/音量、长按断电。
  注意 IDF6.1 启动时告警 GPIO12/13 与内部 Flash 相关引脚冲突，但设备从 ota_0 正常启动并
  运行，未对 eFuse 写入任何值（包括 VDD_SPI 配置）。

## 6. 尚未复刻的出厂功能

出厂 1.9.3 还带 `self.screen.set_angle/get_angle`、`self.low_power.set_auto_poweroff/get_auto_poweroff`、
`self.alarm.*`、`self.get_current_version/get_new_version/upgrade` 及低电提醒等自定义功能。
本适配使用上游 2.6.0 自带的 MCP 工具集（设备状态、音量、亮度、主题、系统信息等），未修改
公共协议或服务器；如要完全复刻厂家功能，需要继续在板级实现对应工具并验证服务端兼容性。
