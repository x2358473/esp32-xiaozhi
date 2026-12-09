# 白日梦话 S3（menghua-s3-wifi）固件逆向 — IDA 交接说明

> 目的：从厂商 1.9.7 固件里取出**板级硬件引脚表**，用于在 xiaozhi 2.6.0 上重建本板支持。
> 本文档由构建机上的初步分析整理而成；剩余工作需在有 IDA Pro 的机器上完成。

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
