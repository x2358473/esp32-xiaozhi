# 白日梦话 S3（menghua-s3-wifi）固件逆向 — 交接与结论

> 厂商 1.9.7 固件没有源码。这份文档记录**从二进制里挖出来的全部结论**，以及据此重建的
> xiaozhi 2.6.0 板级支持：引脚表、音频链路、VB6824 串口协议、两次崩溃的根因、按键语义、
> 构建烧写方式与验证指纹。目标读者是下一个接手这块板的人 —— 照第 16 节的日志指纹看，
> 就能判断当前固件对不对。

## 目录

| 节 | 内容 | 什么时候看 |
|---|---|---|
| 1 | 引脚表（最终产出） | 只要硬件参数 |
| 2-5 | 输入文件、锚点地址、IDA 操作步骤 | 想自己复现逆向 |
| 6-9 | 硬件约束、分析状态、参考 | 改硬件或查出处 |
| 10 | 构建、烧写、已知坑 | **每次出包前必看** |
| 11 | 工具链（Xtensa 没有 Hex-Rays，改 Ghidra） | 要反编译音频层 |
| 12 | 原厂音频链路（地址 → 仓库对应物、对象布局、任务分工） | 改音频代码 |
| 13 | VB6824 串口协议与 ringbuffer 证据 | 怀疑驱动/编解码不对 |
| 14 | 两个崩溃的根因、指纹、修复 | **遇到重启先看这节** |
| 15 | 按键、AEC、打断语义 | 改按键行为 |
| 16 | 实机验证清单 | 刷完固件自检 |

---


## 1. 最终产出（只要这一张表）

把下面这些值填好发回来即可：

**状态：已全部从 `menghua-app.elf` 提取完毕（IDA Pro 9.5，2026-12-09）。**
IDA 9.5 的 Xtensa Hex-Rays（F5）不可用，全程用「反汇编 + 交叉引用 + 断言串签名」完成。

| 项目 | 宏 / 构造参数 | 值 | 证据 |
|---|---|---|---|
| 显示 SPI SCLK | `DISPLAY_SCL` | **GPIO16** | `spi_bus_config_t.sclk_io_num`，板级构造 0x4202893B–0x42028967 |
| 显示 SPI MOSI | `DISPLAY_SDA` | **GPIO15** | 同上 `mosi_io_num`（`miso=-1`,`quadwp/hd=-1`） |
| 显示 DC | `DISPLAY_DC` | **GPIO17** | `esp_lcd_panel_io_spi_config_t.dc_gpio_num=0x11` |
| 显示 RST | `DISPLAY_RES` | **GPIO18** | `esp_lcd_panel_dev_config_t.reset_gpio_num=0x12` |
| 显示 CS | `DISPLAY_CS` | **GPIO21** | 同上 `cs_gpio_num=0x15`（并非 NC） |
| 显示宽度 | `DISPLAY_WIDTH` | **284** | `MenghuaSpiLcdDisplay` 构造实参 a13=0x11C |
| 显示高度 | `DISPLAY_HEIGHT` | **240** | 同 a14=0xF0 |
| offset_x / offset_y | `DISPLAY_OFFSET_X/Y` | **0 / 0** | 栈实参 sp+0 / sp+4 |
| mirror_x / mirror_y / swap_xy | `DISPLAY_MIRROR_X/Y`, `DISPLAY_SWAP_XY` | **true / false / true** | 实参 a14=1、a15=0、sp+?=1，且 `mirror(panel,1,0)` + `swap_xy(panel,1)` |
| 背光引脚 | `DISPLAY_BACKLIGHT_PIN` | **GPIO14** | `PwmBacklight::PwmBacklight(0xE, 0, 25000)` |
| 背光反相 | `DISPLAY_BACKLIGHT_OUTPUT_INVERT` | **false** | 同上第二参 0 |
| 按键 | `BOOT_BUTTON_GPIO` | **GPIO0** | `Button(0, false, 1000ms, 0, false)` @0x42023110 |
| VB6824 UART TX | `CODEC_TX_GPIO`（ESP32 发） | **GPIO9** | `VbAduioCodec(9,10)` → `uart_set_pin(1, 9, 10, -1, -1)` |
| VB6824 UART RX | `CODEC_RX_GPIO`（ESP32 收） | **GPIO10** | 同上；UART1，波特率 **2000000** |
| ML307 UART TX/RX | `ML307_TX_PIN` / `ML307_RX_PIN` | **GPIO44 / GPIO43** | `DualNetworkBoard(44,43,-1,0)` → `Ml307Board` → `AtModem` → `AtUart(tx,rx)` → UART2 |
| 电源管理 GPIO 1 | `PowerManager(gpio1, ...)` | **GPIO12** | `new PowerManager(0xC, 0xB, 690, 541, nullptr)`，`gpio_config(mode=INPUT)` |
| 电源管理 GPIO 2 | `PowerManager(..., gpio2, ...)` | **GPIO11** | 同上 |
| 电池 ADC 通道 | `PowerManager(..., adc_channel)` | **ADC_UNIT_2 / ADC2_CH0** | `gpio>10 ⇒ (unit=ADC2, ch=gpio-11)`；GPIO11→ch0 |
| 电池电压区间 | `PowerManager(..., vmin, vmax)` 两个 int | **vmin=541 / vmax=690**（mV） | ctor 存 this+0x54=541、this+0x50=690；`CheckBattery()` 6 点表起始 541，步长 ≈24，`≥661→100%` |

补充确认（不在上表但影响显示正确性，务必一并写入）：

| 项目 | 值 | 证据 |
|---|---|---|
| LCD SPI 时钟 | **40 MHz**（`0x2625A00`） | `io_config.pclk_hz`，字面量 `dword_4200212C` |
| SPI 模式 | **0**（MODE0） | `io_config.spi_mode = 0` |
| trans_queue_depth / cmd / param bits | **10 / 8 / 8** | 同上结构体 |
| 颜色反转 | **true** | `esp_lcd_panel_invert_color(panel, 1)` |
| 像素格式 | **16 bpp (RGB565)** | `bits_per_pixel = 0x10` |
| panel 操作顺序 | `reset → init → invert_color(1) → swap_xy(1) → mirror(1,0)` | 0x420286A4–0x420286D6 |
| `max_transfer_sz` | **22720**（= 284×40×2） | `dword_42002168` |
| 背光 PWM 频率 | **25 kHz** | `dword_42001FD4 = 25000` |
| 额外按键 | **GPIO2 / GPIO4** 各一个 `Button`（疑为音量±，未验证功能） | 板级构造连建 3 个 `Button`（this+0x30/0xB8/0x140） |
| 默认网络类型 | **0（WiFi）** | `DualNetworkBoard(..., default_net_type=0)` |

填充示例（改这一处即可复用已建好的板目录）：

```c
// main/boards/menghua/menghua-s3-wifi/config.h
#define DISPLAY_SCL GPIO_NUM_16
#define DISPLAY_SDA GPIO_NUM_15
...
```


---

## 2. 输入文件

| 文件 | 说明 |
|---|---|
| `backups/menghua-s3-wifi/app-ota0-0x100000-7M.bin` | 从设备读出的 ota_0 分区原始镜像（7,340,032 字节），固件版本 1.9.7 |
| 需自行生成 `.elf` | 用下方脚本从上面的 bin 生成，供 IDA 直接按地址加载 |

生成 ELF（在任意有 Python 的机器上，无需第三方库）：

```bash
python main/boards/menghua/menghua-s3-wifi/tools/rebuild_elf.py \
    backups/menghua-s3-wifi/app-ota0-0x100000-7M.bin \
    menghua-app.elf
```

生成结果（已实测）：

```
entry = 0x40379a44
  seg0 .drom0        file_off=0x00000020 vma=0x3c1e0020 len=0x4ecb30
  seg1 .dram0.data   file_off=0x004ecb58 vma=0x3fca4500 len=0x000034c0
  seg2 .irom0.text   file_off=0x004f0020 vma=0x42000020 len=0x001dcd6c
  seg3 .dram0.bss    file_off=0x006ccd94 vma=0x3fca79c0 len=0x00002954
  seg4 .iram0.text   file_off=0x006cf6f0 vma=0x40378000 len=0x0001c458
  seg5 .rtc          file_off=0x006ebb50 vma=0x50000000 len=0x00000020
```

---

## 3. 已确认的事实（不需要再查）

来自固件字符串与实测：

- 芯片 **ESP32-S3**，16 MB Flash，8 MB 八线 PSRAM，40 MHz 晶振
- 固件基于 **ESP-IDF v5.5.2**，项目名 `xiaozhi`，版本 `1.9.7`
- 显示：**ST7789**，走 **SPI3_HOST**（镜像内可直接看到断言文本
  `esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io)`）
- 显示类为 `MenghuaSpiLcdDisplay`，继承自标准 `SpiLcdDisplay`
  （构造签名 = `panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y, swap_xy`）
- 音频：**VB6824** 语音芯片（UART 控制 + I2S 数据），类名 `VbAduioCodec`（原文拼写如此）
- 网络：`DualNetworkBoard`（WiFi + ML307/EC801E 4G）
- 电源：自定义 `PowerManager(gpio, gpio, int, int, adc_oneshot_unit_handle_t)`，
  ADC 用曲线拟合校准 + 温度传感器
- 分区表：v1 风格，`nvs/otadata/phy_init/model(960K)/ota_0(7M)/ota_1(7M)`，无 assets 分区
- 厂商源码目录名：`firmware/00-menghua-s3/{menghua-s3.cc, menghua_display.cc, power_manager.h}`
- 上游同源代码（可对照）：https://github.com/SmartArduino/DOIT_AI （PROJECT_VER 1.8.2，
  含 `components/vb6824` 与 `main/audio/codecs/vb6824_audio_codec.{h,cc}`）

---

## 4. 锚点地址表（IDA 里直接跳转）

字符串地址（都在 `.drom0`，即 0x3c1e0020 起）：

| 地址 | 内容 | 用途 |
|---|---|---|
| `0x3c1ead40` | `esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io)` | **显示初始化函数的断言文本**，跳它找 InitializeDisplay |
| `0x3c1eadcc` | `esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel)` | 同上 |
| `0x3c1eae08` | `spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO)` | **SPI 总线初始化**，引脚就在这附近的 `buscfg` 赋值里 |
| `0x3c1eada4` | `./firmware/00-menghua-s3/menghua-s3.cc` | 板级主文件（引脚定义处） |
| `0x3c1eb328` | `./firmware/00-menghua-s3/menghua_display.cc` | 显示封装 |
| `0x3c1eaa50` | `./firmware/00-menghua-s3/power_manager.h` | 电源管理 |
| `0x3c1eab80` | `PowerManager::PowerManager(gpio_num_t, gpio_num_t, int, int, adc_oneshot_unit_handle_t)` | 电源构造签名（参数即引脚） |
| `0x3c1e9d74` | `PwmBacklight::PwmBacklight(gpio_num_t, bool, uint32_t)` | 背光 |
| `0x3c1eb294` | `MenghuaSpiLcdDisplay::MenghuaSpiLcdDisplay(...)` | 显示类构造 |
| `0x3c1eb253` | `Turning display on` | `MenghuaDisplay` 的日志，用于定位显示类成员函数 |
| `0x3c1eb367` | `Initialize LVGL library` | 同上 |
| `0x3c1eb3c7` | `Adding LCD display` | 同上 |
| `0x3c1e838a` | `menghua-s3-wifi` | 板名（MCP JSON 里，可能被通用代码引用） |

已定位的执行代码线索：

| 地址 | 含义 |
|---|---|
| `0x420195c3` | **极可能位于 `power_manager.h` 内的函数**（该指令 l32r 到字面量 0x42002040，其值是基址 0x3c1eaa28，配合 `+0x28` 偏移即 `0x3c1eaa50` = power_manager.h）。从这里出发找 `PowerManager` 构造可拿到两个 GPIO 与 ADC 通道。 |

**已确认的关键函数地址（2026-12-09 补充）：**

| 地址 | 含义 |
|---|---|
| `0x4202872C` | `MenghuaS3::MenghuaS3()` 板级构造函数（内联了 SPI / LCD / Backlight / PowerManager / codec） |
| `0x42028610` | `MenghuaS3::InitializeLcdDisplay()`（`__FILE__` = `./firmware/00-menghua-s3/menghua-s3.cc`） |
| `0x4202893B`–`0x42028967` | 板级构造里的 `spi_bus_config_t` 赋值 + `spi_bus_initialize(SPI3_HOST,…)` |
| `0x42028628`–`0x420286D6` | `esp_lcd_panel_io_spi_config_t` / `esp_lcd_panel_dev_config_t` 赋值 + panel 操作序列 |
| `0x4202870E` | `MenghuaSpiLcdDisplay` 构造调用（width/height/mirror/swap 实参在这里） |
| `0x4202AC0C` | `MenghuaSpiLcdDisplay::MenghuaSpiLcdDisplay(...)` |
| `0x4202AA14` | `SpiLcdDisplay::SpiLcdDisplay(...)`（width@+4, height@+8, panel_io@+0x6C, panel@+0x70） |
| `0x42020A28` | `PwmBacklight::PwmBacklight(gpio_num_t, bool, uint32_t)` |
| `0x4202813C` | `PowerManager::PowerManager(gpio_num_t, gpio_num_t, int, int, adc_oneshot_unit_handle_t)` |
| `0x42027E6C` | `PowerManager::CheckBattery()`（ADC 读取 + mV 均值 + 6 点表 → 百分比） |
| `0x42023110` | `Button::Button(gpio_num_t, bool, uint16_t, uint16_t, bool)`（gpio 存 this+0） |
| `0x42032414` | `VbAduioCodec` 构造（外包，转发 tx/rx） |
| `0x42033468` | `VbAduioCodec` 内层 ctor：`uart_param_config` + `uart_set_pin(1, tx, rx, -1, -1)` + `uart_driver_install` + 建 `__uart_task` |
| `0x4202373C` | `DualNetworkBoard(ml307_tx_pin, ml307_rx_pin, ml307_dtr_pin, default_net_type)` |
| `0x420235EC` | `DualNetworkBoard::InitializeCurrentBoard()`（`network_type_==1` → ML307，否则 WiFi） |
| `0x4202391C` | `Ml307Board(tx, rx, dtr)` |
| `0x42034C74` | `AtModem(tx, rx, dtr, …)`（AT+CGMR 探测 EC801E/NT26K） |
| `0x42051424` | `AtUart(tx, rx, dtr)`（`uart_num` 硬编码 2） |
| `0x42051508` | `AtUart::Initialize()`（`uart_set_pin(uart_num_, this+0, this+4, -1, -1)`） |
| `0x4209BB68` / `0x4209BBC8` / `0x4209BDA0` / `0x4209BD3C` / `0x4209BCD4` / `0x4209B9B8` / `0x4209C524` | `esp_lcd_panel_reset` / `init` / `invert_color` / `swap_xy` / `mirror` / `new_panel_st7789` / `new_panel_io_spi` 的 IDF 包装 |

板级对象字段布局（供继续排查用）：
3 个 `Button` 占 `+0x30 / +0xB8 / +0x140`（每个 0x88 字节），显示对象 `+0x1F0`，
`PowerManager*` `+0x1F4`，`AudioCodec*`（VB6824）`+0x204`。


字面量池（`.irom0.text` 开头 0x42002000–0x42002400）里存放着上述 `__FILE__`
指针，例如：

```
0x42002040 -> 0x3c1eaa28 (+0x28 = power_manager.h)
0x42002044 -> 0x3c1eaa50 (power_manager.h)
0x42002138 -> 0x3c1eada4 (menghua-s3.cc)
0x4200234c -> 0x3c1eb328 (menghua_display.cc)
```

---

## 5. IDA 操作步骤

1. **加载**：`File → Open`，选生成的 `menghua-app.elf`。
   - Processor 选 **Xtensa**、**Little endian**、32-bit（IDA 7.6+ 内置 Xtensa）。
   - 我们的 ELF 自带 `PT_LOAD` 和 section，段地址会自动落在
     `0x3c1e0020` / `0x3fca4500` / `0x42000020` / `0x40378000` / `0x50000000`。
   - 若 IDA 拒绝按 ELF 加载，退路：`Binary file` 载入后手工建段，
     文件偏移与 VMA 的对应关系见上面的段表。
2. **分析**：等自动分析跑完（`.irom0.text` 约 1.95 MB，Xtensa 分析会花几分钟）。
3. **定位显示初始化**：
   - `G` 跳到 `0x3c1ead40`（`esp_lcd_new_panel_io_spi(...)` 断言文本），按 `X` 看交叉引用 →
     命中的那个函数就是 `InitializeDisplay()`。
   - 在同函数里看 `esp_lcd_panel_io_spi_config_t` 的栈变量赋值：
     `cs_gpio_num`、`dc_gpio_num`、`spi_mode`、`pclk_hz`、`lcd_cmd_bits`、`lcd_param_bits`。
   - 再看 `esp_lcd_panel_dev_config_t`：`reset_gpio_num`、`rgb_ele_order`、`bits_per_pixel`。
   - 最后看 `MenghuaSpiLcdDisplay` 构造的实参：width / height / offset_x / offset_y /
     mirror_x / mirror_y / swap_xy。
4. **定位 SPI 总线引脚**：`G` 到 `0x3c1eae08`（`spi_bus_initialize(SPI3_HOST, ...)`）按 `X`，
   在 `spi_bus_config_t` 赋值里取 `mosi_io_num`、`sclk_io_num`
   （`miso`/`quadwp`/`quadhd` 一般是 `-1`）。
5. **定位按键/背光/电源**：
   - `0x3c1e9d74`（`PwmBacklight::PwmBacklight`）按 `X` → 背光引脚 + 反相 + 频率。
   - `0x3c1eab80`（`PowerManager::PowerManager`）按 `X` → 两个 GPIO、两个电压阈值。
   - `0x420195c3` 起所在函数向上看其调用者 → 电源/AADC 通道。
   - 按键：板级构造函数里 `Button` 成员的初始化，通常会看到 `movi a2, <pin>` 后调 `Button` 构造。
6. **定位 VB6824 UART**：在 `menghua-s3.cc` 对应函数里找 `VbAduioCodec` 构造调用
   （签名 `VbAduioCodec(tx, rx)`）→ 实参即 `CODEC_TX_GPIO` / `CODEC_RX_GPIO`。
   若 1.9.7 改成了别的封装，退而在 `uart_set_pin(uart_num, tx, rx, ...)` 调用点里找。
7. **取 ML307 UART**：找 `DualNetworkBoard(ML307_TX_PIN, ML307_RX_PIN, ...)` 构造实参。

### IDA 小技巧（2026-12-09 实测修订）

- Xtensa 的常量多为 `movi a?, <imm>`；把小端立即数当十进制看，值就是 GPIO 号。
- `GPIO_NUM_NC` 编译后是 **-1**（`0xffffffff`），不是 0。
- **IDA 9.5 没有 Xtensa 的 Hex-Rays**：`ida_hexrays.init_hexrays_plugin()` 返回 False，
  `decompile()` 返回 None。别在 F5 上浪费时间，用下面的组合替代：
  1. 断言串即函数签名。`MenghuaSpiLcdDisplay::MenghuaSpiLcdDisplay(...)`、
     `esp_lcd_new_panel_io_spi(...)`、`uart_set_pin(...)` 这类 `ESP_ERROR_CHECK` 包装下的
     断言文本**带完整形参名和个数**，等于白送参数含义。用字符串的交叉引用定位调用点。
  2. 栈上结构体靠 `s32i.n aX, a1, <off>` 逐个落位，配合 IDF 头文件的字段偏移换算
     （注意 IDA 的 `sp + 0xA0 + var_XX` 里 `var_XX = -XX`，实际偏移 = `0xA0 - XX`）。
  3. `idc.generate_disasm_line(ea, 0)` 会自动把 `l32r` 字面量解析成 `; 0x2625A00`、
     `; "字符串"`、`; -> off_XXXX`，比 `objdump` 好用得多。
  4. 参数传递按 Xtensa 窗口 ABI：`call8` 之后 callee 的 `a2..a7` = caller 的 `a10..a15`，
     第 7 个及以后参数在 caller 的 `sp+0`、`sp+4`…。
- 踩坑：`ida_xref.get_first_dref_to` 命中的常是**字面量池条目本身**（`off_XXXX`），
  需要再取一次 dref 才拿到真正使用它的代码地址。

---

## 6. 硬件约束（给值时必须避开）

ESP32-S3 上这些引脚**不能**用作显示/背光/按键输出：

| 引脚 | 用途 | 说明 |
|---|---|---|
| 19 / 20 | USB D- / D+ | 已被踩过一次：把 20 当背光 PWM，USB 直接失联，只能手动进下载模式恢复 |
| 43 / 44 | UART0 TX/RX（控制台） | 占用后串口日志全丢 |
| 26–37 | Flash / 八线 PSRAM | 板上是 8 MB octal PSRAM，绝对不可用 |
| 0 / 45 / 46 | Strapping | 可用但会影响启动模式，需谨慎 |

板级代码里已经加了编译期断言拦 19/20/43/44（`menghua_s3_wifi.cc`）。

---

## 7. 分析状态（已解除卡点）

**已完成**：段表还原、字符串与锚点定位、ELF 重建脚本、`PowerManager` 所在函数定位、
**§1 引脚表全部提取完毕**（IDA Pro 9.5 + `rebuild_elf.py` 生成的 ELF，按 ELF 直接加载，
自动分析出 7809 函数 / 5361 符号，`proc = XTENSA`）。

**原卡点及结论**：当时构建机上没有可用的 Xtensa 反汇编器——
- `apt` 的 radare2 5.5.0 不带 xtensa 插件（回退成 x86 解码）
- 从源码编译 radare2 时到 GitHub 的 `git clone` / `curl` 被重置
- `xtensa-esp32s3-elf-objdump` 线性扫描在字面量池处失步，且无交叉引用
- 自写的 `tools/l32r_scan.py` 只能覆盖「字面量直接等于目标」的情况

**结论：改用 IDA 后全部解决**（递归下降 + 完整交叉引用 + 原生 Xtensa），
且不需要 Hex-Rays：断言串签名 + 栈结构体落位 + 窗口 ABI 足够还原所有实参
（方法见 §5「IDA 小技巧」）。此卡点作废。

---

## 8. 做完之后如何使用

1. 把第 1 节那张表填好（或直接给 `config.h` 片段）。
2. 我按表更新 `config.h`，编译后刷 ota_0 验证：屏幕是否点亮、按键、音频、电量。
3. 注意：本机 ota_0 现在是原厂 1.9.7，全片备份在
   `backups/menghua-s3-wifi/menghua-s3-wifi-full-16MB-20261208.bin`，随时可回滚。

---

## 9. 参考

- 板级代码（本仓库，已建好骨架、编译通过，仅缺引脚）：
  `main/boards/menghua/menghua-s3-wifi/{config.h, config.json, menghua_s3_wifi.cc}`
- 上游同源代码：https://github.com/SmartArduino/DOIT_AI
  （`main/boards/doit-ai-01-kit-lcd`、`doit-ai-02-kit-lcd` 为 VB6824 + 240×240 ST7789 参考板）
- VB6824 在 IDF 6.1 的适配记录：`backups/menghua-s3-wifi/VB6824-IDF6-验证记录.md`
- 设备备份与恢复说明：`backups/menghua-s3-wifi/README.md`

---

## 10. 构建、烧写与已踩过的坑（2026-12-09 实机验证）

### 构建命令（两个参数不能省）

```sh
python3 scripts/build.py menghua/menghua-s3-wifi --name menghua-s3-wifi \
    --language zh-CN --wake-word disabled
```

- `--language zh-CN`：`config.json` 里没有 `language` 键，`build.py` 会退回 `en-US`，
  sdkconfig 会变成 `CONFIG_LANGUAGE_EN_US=y`，界面文案英文、中文字形缺失。
- `--wake-word disabled`：唤醒在 VB6824 芯片里做，ESP32 侧不需要 WakeNet。不加的话
  `build.py` 会按语言默认塞 `CONFIG_SR_WN_WN9_HIESP`/`CONFIG_USE_AFE_WAKE_WORD=y`，
  白占 flash 和 RAM（加了之后 `srmodels.bin` 只有 4 字节）。
- IDF 侧需要 `export IDF_SKIP_CHECK_SUBMODULES=1`，否则 `components/bt/controller/lib_esp32c3_family`
  会让 `git submodule update --init` 直接 fatal。

### 烧写（分段写，跳过 0x9000）

`partitions/v1/16m.csv` 下 `nvs` 在 `0x9000`，**不要写这一段**，否则丢掉已配网的 WiFi 凭据：

```sh
esptool --chip esp32s3 -p /dev/cu.usbmodem212201 -b 921600 write-flash \
  0x0 bootloader.bin 0x8000 partition-table.bin 0xd000 ota_data_initial.bin \
  0x10000 srmodels.bin 0x100000 xiaozhi.bin
```

### 任务栈：解码落在 `audio_input` 上

本仓库的 `Vb6824AudioCodec::Read()` 里直接做 `esp_opus_dec_decode`，而原厂把解码放在
独立的 `opus_codec` 任务（栈 26624 B），`audio_input` 只给 4096 B。所以
`main/audio/audio_service.cc` 的非 AFE 分支已把 `audio_input` 抬到 `2048*8`（16 KB）、
`audio_output` 抬到 `2048*2`（4 KB）。改成 4 KB 会立刻
`***ERROR*** A stack overflow in task audio_input`，而且发生在
`AudioCodec: Set input enable to true` 之后、`decoded N frames` 之前 —— 这是个很好认的指纹。

### 按键与唤醒词

- BOOT(GPIO0)：单击切对话（启动态进配网）；**双击切 AEC**（服务端 AEC ↔ 关闭，
  `Application::SetAecMode`）；**三击进 WiFi 配网**（`EnterWifiConfigMode`）。
  本板 `CONFIG_USE_DEVICE_AEC=n`，device-side AEC 是空转，只能在两档之间切。
- 唤醒词是 VB6824 模组固件里的，主机只能读（`0x0207` → `0x0280`，实测回「你好喵喵」）。
  驱动 `main/vendor/vb6824/vb6824.c` 只有 getter，要换词只能刷 VB6824 自己的固件
  （`VB6824_CMD_RECV_OTA=0x0105`、`vb6824_is_support_ota()`）。

---

## 11. 工具链：Xtensa 没有 Hex-Rays，用 Ghidra

引脚阶段用的是 IDA Pro 9.5，读汇编 + 交叉引用 + 断言串签名就够了。但到了**音频服务**这一层，
满屏 `l32i.n/addx8/callx8` 的窗口 ABI，不反编译根本看不出链路。结论很明确：

- **IDA 侧没有任何 Xtensa 反编译器**。9.5 的插件目录只有 `hexx64.dylib`（x86/x64）；
  Hex-Rays 覆盖 x86/x64、ARM、ARM64、PPC、MIPS、RISC-V 等，Xtensa 从来不在列表里，
  也没有可装的第三方插件。`ida_hexrays.init_hexrays_plugin()` 返回 False 就是这个原因。
- **Ghidra 的反编译器和架构解耦**。`~/Applications/ghidra_12.1.4_PUBLIC/Ghidra/Processors/Xtensa/`
  自带 `xtensa_le.sla`，反编译器直接能吃。自动分析这份 7.2 MB 固件约 32 秒。

仓库里带了两件可复用工具（`main/boards/menghua/menghua-s3-wifi/tools/`）：

```sh
# 一次反编译多个地址（会自带分析，约 40 秒）
tools/dec.sh main/boards/menghua/menghua-app.elf 0x4200c96c 0x42032414 0x42033994

# 等价的手写命令
~/Applications/ghidra_12.1.4_PUBLIC/support/analyzeHeadless /tmp/ghidra_xt proj \
  -import <elf> -processor "Xtensa:LE:32:default" \
  -scriptPath tools -postScript Dec2.java 0xADDR [0xADDR ...] -deleteProject
```

- `tools/Dec2.java`：按地址批量 `decompileFunction`，输出以 `### ARG <addr> -> <func> @ <entry>` 分隔。
- `tools/dec.sh`：把上面的命令封成一行，`GHIDRA` 环境变量可覆盖安装路径。
- 经验：**先把地址喂进去看名字，再决定要不要信**。这次有个教训——
  `0x42033A94` 看着像 VB6824 的 UART 任务，反编译后才发现是 AT 指令解析（日志串是 `CGSN`/`COPS`），
  是 ML307 模组那条线。凭 xref 猜函数身份，十次里错三次。

### Ghidra 的坑（这份固件实测）

1. **窗口 ABI 处理不完美**：会出现 `extraout_a3`、`(*(code*)PTR_FUN_...)` 这种野生间接调用。
   寄存器窗口的入参可能被算丢，需要回汇编用 `call8` 前的 `mov a10..a15` 核对。
2. **结构体一律 `undefined4` 数组**：`AudioService` 的成员偏移（0x44/0x48/0x54/0x404/0x514…）
   是自己按 IDF 头文件和析构顺序对出来的，反编译不会给你字段名。
3. **常量会 inline 展开**：`xRingbufferCreate(400, 0)` 这种能直接看到数字，这是最值钱的地方
   （见下面 VB6824 的 ringbuffer 证据）。
4. `get_func_name(addr)` 在 IDA 里对函数中段地址返回 None，要用 `ida_funcs.get_func(addr).start_ea`
   或直接 `get_func_name(start)`。

---

## 12. 原厂音频链路（地址 → 本仓库对应物）

固件里没有 AFE、没有 `esp_afe`/`MODEL_LOADER`/`srmodel`/`esp_sr` 任何一个字符串（`strings` 全量扫过，
命中数为 0）。整条链路是「芯片负责唤醒和 AEC，ESP32 只做 Opus 编解码 + 协议搬运」。

| 地址 | 函数（按行为命名） | 本仓库对应物 |
|---|---|---|
| `0x4200C840` | `~AudioService()`：析构 `+0x44` AudioProcessor、`+0x48` wake_word、`+0x514` 定时器 | `AudioService::~AudioService` |
| `0x4200C96C` | `Start()`：建 3 个任务 + 起 1 s 周期定时器 | `AudioService::Start` |
| `0x4200CC88` | `SetDecodeSampleRate(int,int)`：采样率/帧长不匹配才重开解码器并 Reset 重采样器 | `AudioService` 里的 `OpusDecoderWrapper` 初始化 |
| `0x4200CDA0` | `EnableWakeWordDetection(bool)`：`+0x48` 对象的 `Initialize/Start/Stop` | `AudioService::EnableWakeWordDetection` |
| `0x4200CE14` | `EnableDeviceAec(bool)`：`+0x44` 的 `Initialize(codec,60)` / `EnableAec(bool)` | `AudioService::EnableDeviceAec` |
| `0x4200D8A8` | `ReadAudioData(vector&, sample_rate, samples)`：`*this` 就是 codec 指针 | `AudioService::ReadAudioData` |
| `0x4200E0CC` | 推解码队列 | `AudioService::PushPacketToDecodeQueue` |
| `0x4200E1C0` | 解码任务主体，唯一调用 `SetDecodeSampleRate` 的地方（`0x4200E43D`） | `AudioService::OpusCodecTask`（解码侧） |
| `0x4200F0D8` | `AudioInputTask`：等 event bit，按位走唤醒/处理分支 | `AudioService::AudioInputTask` |
| `0x4200F020` | 输入侧「取 960 样本」路径（`0x3c0` = 60 ms @16 kHz） | 同上 |
| `0x4200F324` | `ParseData`：扫 `OggS`/`OpusHead`/`OpusTags` | `AudioService::ParseData` |
| `0x4200C280` | 推编码队列 | `AudioService::PushTaskToEncodeQueue` |
| `0x42032414` | `VbAduioCodec::VbAduioCodec(tx,rx)`：基类 AudioCodec → `+0x10/+0x14 = 16000` | `Vb6824AudioCodec` |
| `0x42033994` | `VbAduioCodec::Initialize(tx,rx)`：UART + 两个 ringbuffer + `0x0207` + 200 ms 定时器 + 发送任务 | `vb6824_init()` |
| `0x42033468` | UART 安装：`uart_driver_install`、2 Mbps 8N1、`uart_set_pin(1,tx,rx,-1,-1)`、建接收任务 | 同 `vb6824.c` |
| `0x42033898` | 注册语音指令回调 | `vb6824_register_voice_command_cb` |
| `0x42033A94` | **不是**音频任务，是 ML307 的 AT 解析（`CGSN`/`COPS`） | — |

### 对象布局（反汇编推出来的，写代码时有用）

`AudioService`（无虚函数，`*this` 即首成员）：

| 偏移 | 含义 |
|---|---|
| `+0x00` | `audio_codec_`（`ReadAudioData` 里 `*this` 直接当 codec 用） |
| `+0x44` | `audio_processor_`（48 字节对象，2 个析构回调在 +0x14/+0x24） |
| `+0x48` | `wake_word_` |
| `+0x54` | `opus_decoder_` |
| `+0x58` | `resampler_` |
| `+0x404` | event group |
| `+0x408 / +0x40c / +0x410` | `audio_input` / `audio_output` / `opus_codec` 任务句柄 |
| `+0x514` | `audio_power_timer`（1 s 周期） |

`VbAduioCodec`：`+0x10/+0x14` 是 in/out 采样率（构造时写死 16000），`+0x08 = 0x46`、
`+0x09 = 0x3c`（帧长 60 ms），`+0x06 = 1`（单声道）。

### 任务分工（这是后面爆栈的根因）

| 任务 | 栈 | 优先级 | 干什么 |
|---|---|---|---|
| `audio_input` | **4096 B** | 8 | 从 rx ringbuffer 取 40 字节 Opus，**不解码**，直接进解码队列 |
| `audio_output` | 2048 B | 4 | 写 PCM 到 tx ringbuffer |
| `opus_codec` | **26624 B** | 2 | **解码 + 重编码都在这里** |

core id 用的是 `DAT_420005d8 = 0x7FFFFFFF`（`tskNO_AFFINITY`），定时器周期 `DAT_42000808 = 1000000`。

### 数据流（原厂 == 现在）

```
上行：VB6824 麦克风 → 40B Opus/20ms → UART1 → rx ringbuffer(400B) → audio_input
      → 解码 320 样本 → 拼 60ms/960 样本 → opus_codec 任务重编码 → 协议发送队列

下行：协议 Opus（服务端给 24 kHz）→ opus_codec 解码 → 重采样到 16 kHz
      → 320B PCM/10ms → tx ringbuffer(5760B) → __send_task → UART1 → VB6824 播放
```

- 编码帧长 **60 ms**、960 样本（`+0x09=0x3c`，`0x3c0=960`）。本仓库对应
  `main/audio/audio_service.h:40 #define OPUS_FRAME_DURATION_MS 60`，一致。
- `SetDecodeSampleRate` 只在「协议给的采样率/帧长和当前解码器不一样」时才重开，
  16 kHz→16 kHz 那条路被短路，不重采样。所以固件里那串 `24000` 是
  `OpusEncoderWrapper`/`OpusDecoderWrapper` 的**默认构造值**（写入对象 `+0x74`），
  不是实际工作采样率，别被它误导。
- `ParseData` 那条 Ogg 解析是给「上传唤醒词音频」用的旁路，和 MQTT/WebSocket 主链路无关。

---

## 13. VB6824 串口协议（反汇编 + 驱动对照，两边对上了）

### 帧格式

```
0xAA 0x55 | len(2, 大端) | cmd(2, 大端) | payload(len) | sum8(payload)
```

与仓库 `main/vendor/vb6824/vb6824.c` 的 `__frame_send()`（`vb6824.c:60-66`）、
`__frame_parse()` 完全一致 —— 仓库里这份驱动就是原厂固件用的那份源码，可以直接信。

### 命令表

| 方向 | 命令 | 值 | 说明 |
|---|---|---|---|
| 主机→芯片 | `SEND_PCM` | `0x2081` | 下行音频（本 variant 是 PCM，不是 Opus） |
| 主机→芯片 | `SEND_VOLUM` | `0x0203` | 音量 |
| 主机→芯片 | `SEND_GET_WAKEUP_WORD` | `0x0207` | 取唤醒词，**只在初始化发一次**（载荷 `{1}`） |
| 主机→芯片 | `SEND_DEEP_SLEEP` | `0x0208` | 深睡；发过一次后所有下行帧被静音丢弃 |
| 芯片→主机 | `RECV_CTL` | `0x0180` | 控制事件（实测也带唤醒词） |
| 芯片→主机 | `RECV_WAKEUP_WORD` | `0x0280` | 唤醒词回帧 |
| 芯片→主机 | `RECV_PCM` | `0x2080` | 上行音频 |
| 芯片→主机 | `RECV_OTA` | `0x0105` | OTA 通道 |

实测两条：

```
I (438)  vb6824: VB6824_CMD_SEND_GET_WAKEUP_WORD: 0280, len: 12 :你好喵喵
I (22648) vb6824: vb6824 recv cmd: 0180, len: 12 :你好喵喵
```

`len=12` 正是 UTF-8 四个汉字。**唤醒词在 VB6824 模组固件里**，主机只有 getter
（`vb6824.h` 里 `vb6824_get_wakeup_word()`，没有 setter），要换只能走 `0x0105` 刷模组固件。

### ringbuffer 尺寸决定了编译哪个 variant（决定性证据）

`VbAduioCodec::Initialize`（`0x42033994`）里两次 `xRingbufferCreate`：

| 调用 | 常数值 | 反推 |
|---|---|---|
| `xRingbufferCreate(**400**, 0)` | 400 = 40 × 10 | 上行 40 B/20 ms |
| `xRingbufferCreate(**0x1680 = 5760**, 2)` | 5760 = 1920 × 3 | 下行 320 B/10 ms |

对照 `main/vendor/vb6824/vb6824.c:20-38` 的三组宏：

```c
#if CONFIG_VB6824_TYPE_OPUS_16K_20MS        // RECV 40, SEND 40,  收 400, 发 1920*3
#elif CONFIG_VB6824_TYPE_OPUS_16K_20MS_PCM_16K   // RECV 40, SEND 320, 收 400, 发 1920*3
#else                                        // RECV 512, SEND 320, 收 1920*3, 发 1920*3
#endif
```

原厂现场就是 **`OPUS_16K_20MS_PCM_16K`**：上行 Opus、下行 PCM。仓库
`main/CMakeLists.txt:1297` 早就写了 `CONFIG_VB6824_TYPE_OPUS_16K_20MS_PCM_16K=1`，完全一致。
顺带一个反证：默认分支里 `vb6824.c:413`、`vb6824.c:486` 的
`xRingbufferReceiveUpTo(g_rx_ringbuffer, &item_size, 0, size)` 中 `size` 在该作用域根本不存在，
默认分支编不过 —— 所以原厂必然用的是两个 OPUS 分支之一。

### 200 ms 定时器不是轮询音频

`esp_timer "vb_check"` 周期 200 ms，作用是**等 hello/唤醒词回帧**（`s_wait_vb_hello`、
`s_wait_fresh_wakeup_word` 两个标志），失败就重发 `0x0207`。音频走的是 ringbuffer + 事件，
跟这个定时器无关。

---

## 14. 两个崩溃：根因、指纹、修复

### 崩溃一：AFE 引擎被塞进没有 AFE 的板子

**现象**：开机后随机会崩，先看到 `Feed()` 里虚表指针是垃圾值，接着 `esp_timer` 链表插入崩，
重启位置飘忽。

**根因**：`main/audio/audio_service.cc` 选引擎的条件只看芯片型号：

```c
#if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31
    audio_engine_ = std::make_unique<AfeAudioEngine>();
#else
    audio_engine_ = std::make_unique<LiteAudioEngine>();
#endif
```

本板 `CONFIG_USE_AUDIO_PROCESSOR=n`（`config.json` 的 `sdkconfig_append`），AFE 的内部实现
被条件编译裁掉了，但对象照样 `make_unique`、照样 `Initialize()`/`Feed()`。`AfeAudioEngine::
Initialize` 在 `models_list == nullptr` 时会去 `esp_srmodel_init("model")`，
没有 model 分区就是一个废句柄，之后的 `Feed()` 在野指针上跑。

全仓库只有本板把 `USE_AUDIO_PROCESSOR` 设成 n，所以只有本板中招。

**修复**（三处同条件，必须一起改）：

```c
// audio_service.cc
#if CONFIG_USE_AUDIO_PROCESSOR && \
    (CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31)
#define USE_AFE_AUDIO_ENGINE 1
#endif
```

1. 引擎选择 → `USE_AFE_AUDIO_ENGINE`（`audio_service.cc:82` 附近）；
2. 头文件选择 → 同条件；
3. 两处 `static_cast<LiteAudioEngine*>` → `#if !USE_AFE_AUDIO_ENGINE`；
4. **`main/CMakeLists.txt:1035` 的源文件选择也要同步**，否则 S3 上只编
   `afe_audio_engine.cc`，改用 Lite 后链接直接报：

   ```
   undefined reference to `_ZN15LiteAudioEngineC1Ev'
   undefined reference to `_ZN15LiteAudioEngine24ReleaseWakeWordResourcesEv'
   undefined reference to `_ZN15LiteAudioEngine24RestoreWakeWordResourcesEv'
   ```

**验证指纹**：`I (3608) LiteAudioEngine: Initialized, WakeNet: no`。
看到这行才说明引擎真的换过来了。

### 崩溃二：`audio_input` 栈溢出（4 KB 装不下 Opus 解码）

**现象**：一进聆听就重启，日志停在：

```
I (463298) AudioCodec: Set input enable to true
***ERROR*** A stack overflow in task audio_input has been detected.
Backtrace: ... |<-CORRUPTED
rst:0xc (RTC_SW_CPU_RST)
```

**根因**：本仓库把 Opus 解码放在 codec 的 `Read()` 里
（`main/audio/codecs/vb6824_audio_codec.cc:101-148`，`esp_opus_dec_decode` 在调用方任务栈上跑），
而 `AudioService::Start()` 的非 AFE 分支给 `audio_input` 只有 `2048*2`。
注意 **ESP-IDF 的 `xTaskCreate` 栈参数单位是字节**，写成 `2048*2` 看着像"2048 字"，
实际是 4 KB，`esp_opus_dec_decode` 一进来就爆。

原厂之所以敢给 4096 B，是因为它把解码挪到了 26624 B 的 `opus_codec` 任务（见 §12）。我们这边
解码落在 `audio_input` 上，栈必须自己加。

**修复**（`main/audio/audio_service.cc` 非 AFE 分支）：

| 任务 | 原来 | 现在 |
|---|---|---|
| `audio_input` | `2048 * 2`（4 KB） | `2048 * 8`（16 KB） |
| `audio_output` | `2048`（2 KB） | `2048 * 2`（4 KB，含 24k→16k 重采样） |

代价约 18 KB SRAM，实测启动后 `free sram: 177931`，够用。

**指纹**：崩溃前一定是 `Set input enable to true` 紧跟 `stack overflow`，
且**没有**任何 `decoded N frames`。修好后的正常日志是 `Vb6824Codec: decoded 100 frames, last 40 bytes -> 320 samples`。

### 排除掉的假线索（花了不少时间，别再走一遍）

| 假说 | 为什么错 |
|---|---|
| rx ringbuffer 太小导致丢帧崩 | 400 B = 40×10 正好，与原厂一致 |
| 编错了 PCM variant（下行该发 Opus） | 原厂现场就是 `OPUS_16K_20MS_PCM_16K`，PCM 是对的 |
| `Write()` 少了 Opus 编码 | 同上一行：芯片不吃 Opus，下行就是裸 PCM |
| codec 采样率被设成 24 kHz | `Vb6824AudioCodec` 构造里写死 16000，`Read`/`Write` 都对 |
| `GetWakeWordOpus()` 卡住唤醒流程 | 没有 WakeNet 时 `EncodeWakeWord()` 是空操作，`GetWakeWordOpus` 直接返回 false |
| `0x0207` 重试定时器在轮询音频 | 它只等 hello/唤醒词回帧（§13 末） |

---

## 15. 按键、AEC 与「不能打断」

原厂手感：**双击 BOOT 切 AEC，三击进配网**。本仓库落地方式：

- `Button::OnMultipleClick(callback, click_count)` 走 iot_button 的 `BUTTON_MULTIPLE_CLICK`。
  **但原实现只有一个 `on_multiple_click_` 槽位**，注册第二种连击次数会覆盖前一个
  （`chd/esp32s3-eye`、`chd/esp32s3-box` 各注册了两处，实际只有后注册的生效）。
  已改成按 `clicks` 各存一份（`main/boards/common/button.h:33-36`、`button.cc:109-128`）。
- 本板用法（`menghua_s3_wifi.cc` 的 `InitializeButtons()`）：
  单击切对话 / **双击 `SetAecMode(kAecOnServerSide ↔ kAecOff)`** / **三击 `EnterWifiConfigMode()`**。
- 本板 `CONFIG_USE_DEVICE_AEC=n`，`kAecOnDeviceSide` 那条分支是空转，
  所以只能在「服务端 AEC」和「关」两档之间切。
- `SetAecMode` 会主动关闭当前音频通道（`main/application.cc:1491-1493`），
  下一次唤醒按新模式重连 —— 这就是为什么切完 AEC 要重新说唤醒词。
- 「能不能打断」取决于 `GetDefaultListeningMode()`（`application.cc:1327`）：
  AEC 开着 → `kListeningModeRealtime`（可打断）；AEC 关 → `kListeningModeAutoStop`。

---

## 16. 实机验证清单（照着看日志就能判断对不对）

| 检查项 | 期望日志 |
|---|---|
| 引擎正确 | `LiteAudioEngine: Initialized, WakeNet: no` |
| 芯片在线 | `vb6824: VB6824_CMD_SEND_GET_WAKEUP_WORD: 0280, len: 12 :你好喵喵` |
| 唤醒 | `vb6824 recv cmd: 0180, len: 12 :你好喵喵` → `State: idle -> connecting` |
| 上行解码 | `Vb6824Codec: decoded 100 frames, last 40 bytes -> 320 samples` |
| 服务端 ASR | `Application: >> 讲个故事。` |
| 下行播放 | `AudioCodec: Set output enable to true` + `Application: << ...` |
| 打断 | `Application: Abort speaking` → `State: speaking -> listening` |
| 无崩溃 | 全程没有 `stack overflow` / `Guru Meditation` |

2026-12-09 实测（`--language zh-CN --wake-word disabled` 构建）：

```
I (3748)  LiteAudioEngine: Initialized, WakeNet: no
I (22648) vb6824 recv cmd: 0180, len: 12 :你好喵喵
I (44818) Application: >> 再换一个。
I (45268) Application: << 好，再换一个！
```

`listening ↔ speaking` 连续多轮切换、`decoded 1100 frames`、零崩溃 —— 通过。
中文界面显示正常、双击切 AEC、三击进配网均已人工确认。
