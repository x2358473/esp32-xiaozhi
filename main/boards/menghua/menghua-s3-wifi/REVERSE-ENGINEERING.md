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
| 17 | 逆向工具链（IDA + Ghidra 双开、MCP 后端） | 要再挖原厂 |
| 18 | 电源域：自锁、电量、休眠关机、顶栏图标、分层布局、assets | 改电源/UI |
| 19 | 三个按键的回调地址与语义 | 改按键行为 |
| 20 | 设置菜单、音量显示、唤醒应答、电池标定（2026-12-10） | **改这四块之前先看** |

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
| 电池电压区间 | `PowerManager(..., vmax, vmin)` 两个 int | **vmax=690 / vmin=541** | ctor 存 this+0x50=690、this+0x54=541。**注意：这两个值只喂给「<541 判 0%」这条走不到的分支，不决定百分比**——百分比看 **§18** 那张 6 点表（1950…2350 mV）。本节早先写的「表起始 541、步长 24、≥661→100%」是误读，已作废。 |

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

- 板级代码：`main/boards/menghua/menghua-s3-wifi/{config.h, config.json, menghua_s3_wifi.cc}`
- 电源域实现：`main/boards/menghua/menghua-s3-wifi/menghua_power.h`（原厂 `PowerManager` 等价物，见 §18）
- 逆向工具脚本：`main/boards/menghua/menghua-s3-wifi/tools/{dec.sh, mcp-serve.sh, mcp_ghidra_backend.py, mcp_ida_rpc.py}`（见 §17）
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
独立的 `opus_codec` 任务（栈 26624 B），`audio_input` 只给 4096 B。所以本板用 Kconfig 把
`audio_input` 抬到 16 KB、`audio_output` 抬到 4 KB：

```
CONFIG_AUDIO_LITE_INPUT_TASK_STACK_SIZE=16384    ← 本板 config.json 追加
CONFIG_AUDIO_LITE_OUTPUT_TASK_STACK_SIZE=4096
```

> 2026-12-10 修订：这两个数早期是**写死在** `audio_service.cc` 的非 AFE 分支里的（`2048*8`），
> 但那个 `#else` 是所有非 S3/P4/S31 平台共用的，等于给 esp32/c3/c5/c6 那 34 块板白加 14 KB
> 任务栈。现在改成 Kconfig（默认 4096 / 2048，谁需要谁放大），`bread-compact-esp32` 实测
> 仍是 4096/2048，本板是 16384/4096。

栈留 4 KB 会立刻 `***ERROR*** A stack overflow in task audio_input`，而且发生在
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

**修复**（`main/audio/audio_service.cc` 非 AFE 分支，2026-12-10 起改用 Kconfig）：

| 任务 | 原来 | 现在 |
|---|---|---|
| `audio_input` | `2048 * 2`（4 KB） | `CONFIG_AUDIO_LITE_INPUT_TASK_STACK_SIZE`，默认 4096，本板 16384 |
| `audio_output` | `2048`（2 KB） | `CONFIG_AUDIO_LITE_OUTPUT_TASK_STACK_SIZE`，默认 2048，本板 4096 |

代价约 18 KB SRAM（仅本板），实测启动后 `free sram: 177931`，够用。改成 Kconfig 的原因见
§10「任务栈」那条修订说明：写死在共用分支里会把这份开销强加给 34 块非 S3 小板。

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

---

## 17. 逆向工具链现状（2026-12-09 复检，IDA + Ghidra 双开）

上一节（§11）写的是「Ghidra headless 一把梭」。实际复检发现：**现在两个工具都能以 MCP 方式接到
DSH 里，互相对账最省时间**。本节记录本机实测可用的组合，别再重踩一遍。

### 17.1 本机装了哪些

| 组件 | 位置 / 版本 | 状态 |
|---|---|---|
| Ghidra | `/Applications/ghidra_12.2_PUBLIC`（Xtensa 处理器模块自带 `xtensa_le.sla`） | ✅ |
| GhidraMCP 扩展 | `~/Library/ghidra/ghidra_12.2_PUBLIC/Extensions/GhidraMCP`（jar 在 `lib/GhidraMCP.jar`） | ✅ 已装好 |
| ghidra-mcp 客户端 | `~/.dsh/ghidra-mcp-venv/bin/ghidra-mcp` (2.0.0, pyghidra) | ✅ DSH 的 `mcp-ghidra` 已接 |
| IDA Pro | `/Applications/IDA Professional 9.5.app`（含 idalib） | ✅ |
| ida-pro-mcp | 同一个 venv，`ida-pro-mcp` 1.4.0 | ✅ 插件已装到 `~/.idapro/plugins/mcp-plugin.py` |
| JDK | `/opt/homebrew/opt/openjdk@21`（Ghidra 12 要 21+） | ✅ 但不在 PATH 里，脚本里自己找 |

两个工具的定位（别搞混）：

- **Ghidra 有反编译**，Xtensa 直接吃，自动分析约 40 秒，`menghua-app.elf` 出 **10454** 个函数。
  读「音频链路 / 协议搬运 / 定时器」这类逻辑必须用它。
- **IDA 没有 Xtensa 的 Hex-Rays**（§11 已论证）。IDA 的价值是 **反汇编 + 交叉引用 + 栈帧**：
  核对 `call8` 前的 `a10..a15` 实参、看 `s32i.n` 的结构体落位、`X` 追断言串，
  比 Ghidra 的窗口 ABI 处理更靠得住（Ghidra 会给 `extraout_a3`）。函数数 **7809**。
  两边函数数不同是因为 Ghidra 把字面量池后面的代码块也切成了函数。

### 17.2 一键起后端（无 GUI）

```sh
cd main/boards/menghua/menghua-s3-wifi/tools
./mcp-serve.sh status          # 看 8080 / 13337
./mcp-serve.sh start           # 两个都起
./mcp-serve.sh start ghidra    # 只起 GhidraMCP 后端(8080)
./mcp-serve.sh start ida       # 只起 IDA RPC(13337)
./mcp-serve.sh stop
```

- `mcp_ghidra_backend.py`：pyghidra 载入 ELF → 分析 → `HeadlessBackend.start(program, 8080)`。
  工程落在 `~/ghidra-projects/menghua`，第二次起秒开（复用已分析的数据库）。
- `mcp_ida_rpc.py`：idalib 载入 ELF → 把 `ida-pro-mcp` 插件的 JSON-RPC 服务跑在 13337。
  数据库落在 ELF 同目录（`menghua-app.elf.id0/.id1/.nam`），第二次 1 秒开。

### 17.3 四个必踩的坑（都已绕过，改脚本时别改回去）

1. **`JAVA_HOME` 不在 PATH**：pyghidra 报 `Java was not found in PATH or JAVA_HOME`。
   两个脚本和 `dec.sh` 都会自己去 `/opt/homebrew/opt/openjdk@21` 找。
2. **Ghidra 工程路径不能带点开头的目录**：`ProjectLocator` 直接抛
   `Path element starting with '.' is not permitted`，所以工程放 `~/ghidra-projects/...`，
   不能放 `~/.dsh/...`。
3. **idalib 里 `execute_sync` 会死锁**：插件的读写包装都走 `ida_kernwin.execute_sync`，
   而 idalib 没有消息泵。必须让 HTTP 服务跑在**主线程**（`httpd.serve_forever()`）而不是插件
   默认的辅助线程，否则每个请求都挂死。
4. **headless 下 `is_window_active()` 抛 `NotImplementedError`**：插件里 `except ImportError`
   接不住（PyQt5 在无 GUI 时抛的是 NotImplementedError），`disassemble_function` 直接 500。
   脚本里把 `mod.is_window_active` 打成 `lambda: False`。
   另外插件把 `allow_reuse_address` 关了，杀进程后重启会 `Address already in use`，脚本里开回来。

### 17.4 IDA RPC 的手工调用（不经 MCP 时）

```sh
curl -s -X POST http://127.0.0.1:13337/mcp -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":1,"method":"get_metadata","params":[]}'

curl -s -X POST http://127.0.0.1:13337/mcp -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":2,"method":"disassemble_function","params":["0x42033994"]}'

curl -s -X POST http://127.0.0.1:13337/mcp -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":3,"method":"list_functions","params":[0,5]}'
```

`disassemble_*` 能用，`decompile_*` 在 Xtensa 上必然失败 —— 不是配置问题。

### 17.5 两边对账的用法

同一个函数在两个工具里各看一遍，结论才敢写进 `config.h`。例：`0x42033994`
（`VbAduioCodec::Initialize`，§13 的 ringbuffer 证据来源）：

- Ghidra：直接读出 `xRingbufferCreate(400, 0)`、`xRingbufferCreate(5760, 2)`、
  `FUN_420332a4(0x207, &{1}, 1)`、`__send_task` 的优先级 9。
- IDA：`disassemble_function` 拿栈帧 + 指令，核对 `movi.n a3, 0x1680` 这类立即数，
  确认 Ghidra 的常量不是自己推的。

结论：**Ghidra 出假设，IDA 出证据**。

---

## 18. 电源域：自锁、电量、休眠与关机（2026-12-09 补挖）

§1 只把 `PowerManager` 的构造实参抄了出来，电源域的**行为**一直没落地。这次用 Ghidra 反编译
板级构造 `0x4202872C` 往外挖，挖出三件原厂有、我们之前完全没做的事。

### 18.1 GPIO13 = 电源自锁（这是最要紧的一条）

板级构造最前面三步（`0x420287B7`–`0x420287E5`，IDA 逐条对过）：

```
memcpy(&cfg, 0x3c5b6510, 0x18);   // gpio_config_t{ pin_bit_mask=1<<13, mode=OUTPUT(2),
                                  //                 pull_up=ENABLE, pull_down=DISABLE, intr=0 }
gpio_config(&cfg);                // 0x421158e0 的调用点，函数本体确认就是 gpio_set_level 同族实现
gpio_set_level(0xD /*13*/, 1);    // 拉高 = 保持供电
```

关机时反过来拉低（`power_shutdown_timer` 回调 `0x42027520`，见 18.4）。
我们的固件之前**从没碰过 GPIO13**，等于把自锁交给硬件默认值；现在按原厂顺序先配输出再拉高。
如果哪天出现「拔掉按键就掉电」或「用一会儿自己断电」，先回来查这一脚。

### 18.2 电量：ADC2 + 6 点表（顺手更正 §1 的一条错结论）

`PowerManager::PowerManager` @`0x4202813C`（IDA 反汇编，Ghidra 在这段丢了控制流）：

| 事实 | 值 | 出处 |
|---|---|---|
| ADC 单元 / 通道 | `ADC_UNIT_2` / `ADC_CHANNEL_0`（GPIO11，`gpio>10 ⇒ ch = gpio-11`） | `adc_oneshot_new_unit` / `config_channel` 实参 |
| 衰减 / 位宽 | **12 dB / 12 bit** | 栈上 `adc_oneshot_chan_cfg_t{atten=3, bitwidth=0xC}` |
| 校 准 | **曲线拟合，成功才用 mV**（`+0x5C` 标志、`+0x60` 句柄） | `adc_cali_create_scheme_curve_fitting` 分支 |
| 平均窗口 | **3 个样本** | `+0x44 = 3` |
| 刷新节奏 | **1 s** 定时器；窗口满后每 **60** 次才重算一次 | `esp_timer_start_periodic(1e6)`、`+0x40 = 0x3C` |
| 充电检测 | `gpio_get_level(GPIO12)`，**高电平 = 充电中**，变化时回调上层 | `0x420280E0` 首条指令 + `+0x24` |

> **⚠ 2026-12-09 更正：下表所在函数是死代码，从未执行过，详见 §18.6。以下两段仅作反汇编记录保留。**

**百分比表**（`0x3c5b64e8`，6 组 `{u16 mV, u16 percent}`，`ReadBatteryAd` @`0x42027E6C` 里
先 `memcpy` 到栈再逐段线性插值）：

| mV（`adc_cali_raw_to_voltage` 输出） | 1950 | 2030 | 2110 | 2190 | 2270 | 2350 |
|---|---|---|---|---|---|---|
| 电量 % | 0 | 20 | 40 | 60 | 80 | 100 |

**更正**：§1 早先写「vmin=541、vmax=690，6 点表起始 541、步长 ≈24、≥661→100%」是误读。
541/690 确实被构造存进 `+0x54`/`+0x50`，但 `ReadBatteryAd` 只拿它们做了一个
`(690-541)/6 ≈ 24` 的死计算和一条「< 541 判 0%」的分支 —— 正常电池电压（1950–2350 mV）
根本走不到那条分支。真正决定百分比的是上表。

### 18.3 实现（`menghua_power.h`，header-only）

`MenghuaPowerMonitor(充电检测脚, ADC 单元, 通道)`：1 s 定时采样 → 3 点平均 →
按上表插值 → `level()` / `charging()` / `pin_millivolts()`。板级 `GetBatteryLevel()` 已重写，
`lvgl_display` 会周期性把它画进状态栏（低电还有弹窗）。

每 60 s 打一条日志，直接就是实机标定数据：

```
I (…) MenghuaPower: battery 76%, 2181 mV (avg of 3, raw 2705), charging=0
```

**实机要确认的三件事**：① `mV` 是否落在 1950–2350（落在就说明表对；若整体偏移，按这条日志
挪表即可，不用改代码结构）；② 插拔充电器时 `charging` 是否 1↔0 翻转；③ 状态栏电量图标是否出现。

### 18.4 休眠与关机

| 机制 | 原厂行为 | 我们的实现 |
|---|---|---|
| 空闲休眠 | `PowerSaveTimer(-1, 0x12C=300)`，回调全注册，`SetEnabled(true)`（构造 `0x4202885E`，IDA 实参 `a12=300, a13=-1`） | `PowerSaveTimer(-1, 300, 7200)` |
| 休眠动作 | 未直接读到（被内联），按 repo 惯例做：屏幕省电 + 背光降到 10 | `Display::SetPowerSaveMode` + `Backlight::SetBrightness(10)` |
| 关机 | `power_shutdown_timer` 1 s 周期（`+0x20C` 计数）：**未充电 7200 s** 或**充电中 1800 s** → `gpio_set_level(13, 0)` 断自锁 | `PowerSaveTimer(-1, 300, 7200)` 的 `OnShutdownRequest` → 拉低 GPIO13 |
| 计时复位 | `+0x20C` 计数在别处清零（按键/唤醒） | 单击/双击/三击、VB6824 唤醒词回调里都调 `WakeUp()` |
| 充电时 | 走 1800 s 那条（比未充电更短，像是"充满就断电"） | 简化：充电中**禁**休眠/关机（`SetEnabled(false)`） |

7200 的出处：`DAT_42001fc8 = 0x1C1F = 7199`（判 `计数 <= 7199` 就返回，所以实际是第 7200 秒关机）；
1800 是立即数 `0x708`。

### 18.5 还没做的

- 原厂 `PowerManager` 每 1 s 周期定时器（`+0x20C` 之外那个）读的是电池，我们用自己的 1 s 定时器等价替代，没做 60 s 降频优化。
- 充电中 1800 s 关机这条没实现（`PowerSaveTimer` 只吃一档），要的话得自己起定时器，先看实机需不需要。
- GPIO2 / GPIO4 两个按键仍然没有语义（§1 记的"疑为音量±"未验证），下一步挖 `0x42028845` 之后的 `Button` 回调注册点。

---

## 19. 三个按键到底干了什么（`InitializeButtons()` @0x4202833C）

§1 记的「GPIO2/GPIO4 疑为音量±」这次结清了，而且比猜的细。

### 19.1 怎么定位的

板级构造 `0x4202872C` 里连建三个 `Button`（`this+0x30` / `+0xB8` / `+0x140`，每个 0x88 字节），
紧接着调用 `FUN_4202833C(this)` —— 这个函数里一共 16 次回调注册（6 + 5 + 5），
每次都是「构造一个捕获 `this` 的 `std::function` → 调 setter」。setter 的身份可以精确确定：

| setter | 写入 `Button` 的偏移 | 注册给 iot_button 的事件号 | 语义 |
|---|---|---|---|
| `0x4202329C` | `+0x08` | **0** = `BUTTON_PRESS_DOWN` | `OnPressDown` |
| `0x42023314` | `+0x18` | **1** = `BUTTON_PRESS_UP` | `OnPressUp` |
| `0x4202338C` | `+0x28` | **7** = `BUTTON_LONG_PRESS_START` | `OnLongPress` |
| `0x42023404` | `+0x38` | **4** = `BUTTON_SINGLE_CLICK` | `OnClick` |
| `0x42023480` | `+0x48` | 5 = `BUTTON_DOUBLE_CLICK`（按偏移推，未逐条验） | `OnDoubleClick` |
| `0x42023500(..., 3)` | 回调表 | 6 = `BUTTON_MULTIPLE_CLICK`，次数=3 | `OnMultipleClick(cb, 3)` |

### 19.2 回调体（每个 lambda 的首地址都能在 `.irom0.text` 里对到）

**GPIO0（BOOT）**

| 触发 | lambda | 行为 |
|---|---|---|
| 按下 | `0x420278B0` | `board+0x1C8 = 1`；通知第 3 组事件 3 |
| 抬起 | `0x42027880` | `board+0x1C8 = 0`；通知第 3 组事件 4 |
| 单击 | `0x4202799C` | 重置关机计数 `+0x20C = 0`；通知；动 display 定时器；`FUN_4202C420()` |
| 双击 | `0x42027BAC` | 同单击路径（另一处分支） |
| 长按 | `0x420278E0` | 日志 **"long press boot"**；`+0x20C = 0`；通知第 3 组事件 2 |
| 三连击 | `0x42027730` | 日志 **"3 click"**；`+0x20C = 0`；动 display；`FUN_4202C420()`；`*(board+0x20)==0` 时调 `*(*(board+0x1C))` 的虚函数槽 `+0x50` |

**GPIO2 = 音量 +**

| 触发 | lambda | 行为 |
|---|---|---|
| 按下 | `0x42029370` | `+0x1C9 = 1`；`esp_timer_get_time()` → `+0x1D0`（按下时刻，int64）；通知第 2 组事件 3；`FUN_42029284(board)` |
| 抬起 | `0x42027CD4` | `+0x1C9 = 0`；通知第 2 组事件 4；**若 `+0x1E8 ≠ 0` 走录音回放测试**（见 19.4） |
| 单击 | `0x42029AC4` | `+0x20C = 0`；通知事件 1；`FUN_42029828(board, 1)` → **音量 +10** |
| 长按 | `0x42027924` | `+0x20C = 0`；**`SetOutputVolume(100)`**；提示 **「最大音量」**；通知事件 2 |
| 双击 | `0x42027854` | `+0x20C = 0`；通知事件 1 |

**GPIO4 = 音量 −**

| 触发 | lambda | 行为 |
|---|---|---|
| 按下 | `0x42029330` | `+0x1CA = 1`；时间戳 → `+0x1D8`；通知第 1 组事件 3；`FUN_42029284(board)` |
| 抬起 | `0x42027824` | `+0x1CA = 0`；通知第 1 组事件 4 |
| 单击 | `0x420299FC` | `+0x20C = 0`；通知事件 1；`FUN_42029828(board, 0)` → **音量 −10** |
| 长按 | `0x42027AA0` | `+0x20C = 0`；**`SetOutputVolume(0)`**（静音）；提示 **「已静音」** |
| 双击 | `0x420277F8` | `+0x20C = 0`；通知事件 1 |

`FUN_42029828(board, up)` 就是音量加减的实现：取 `board+0x204`（AudioCodec）的虚函数拿到 codec，
读 `codec+0x20`（`output_volume_`），`up` 时 `min(v+10, 100)`，否则往下减，再走 codec 虚函数槽 `+8`
（`SetOutputVolume`），最后用 `board+0x1EC`（display）把新音量打到界面上。

### 19.3 字符串证据（都在 `.drom0` 0x3c1ea910 附近，ASCII/UTF-8 原样）

```
0x3c1ea8d0  "I (%lu) %s: 3 click"                ← GPIO0 三连击
0x3c1ea8f0  "I (%lu) %s: long press boot"        ← GPIO0 长按
0x3c1ea91c  "最大音量"                            ← GPIO2 长按
0x3c1ea928  "已静音"                              ← GPIO4 长按
0x3c1ea930  "I (%lu) %s: 结束录音，然后播放"       ← GPIO2 抬起后的录音回放
0x3c1ea968  "RecordeTester"
0x3c1ea8c8  "mengyu-s3"                          ← 日志 tag（不是 menghua，原厂 tag 就叫这个）
```

### 19.4 两条隐藏行为

1. **所有按键都会重置空闲关机计数**：每个 lambda 的第一条（或前几条）指令都是
   `s32i 0, board, 0x20C` —— 也就是 §18.4 那个 `power_shutdown_timer` 的秒计数。
   所以原厂「2 小时不动就断电」是真·无操作 2 小时，按键/唤醒都会续命。
   我们的移植已经在每个回调里调 `PowerSaveTimer::WakeUp()`，等价。
2. **GPIO2 抬起还有一条录音回放调试路径**：`+0x1E8 ≠ 0` 时打印「结束录音，然后播放」，
   并把 `+0x?` 里的 128 字节缓冲拷到 `RecordeTester` 对象，起一个叫 `recode_test_play` 的任务，
   失败时打 `try to stop recorde`。`+0x1E8` 是哪个流程置的还没追（怀疑是 MCP/调试指令），
   普通使用不会触发。

### 19.5 还没解出来的（留给下次）

- 那组「通知」的落点：`FUN_4203093C()` 返回一个全局对象，`+0`/`+4`/`+0x14` 三个槽各挂一个
  函数指针（GPIO4→`+0`、GPIO2→`+4`、GPIO0→`+0x14`），调用前用 `FUN_4208FDF8(5000)` 上锁、
  之后 `FUN_4208FE40` 解锁；事件值 `1`=点击 / `2`=长按 / `3`=按下 / `4`=抬起。
  槽里到底是谁还没定（`0x4203093C` 依次读 `0x4200288c/90/94/98` 四个全局，找不到唯一写入点）。
- GPIO0 单击/三连击最终落到 `Application` 的哪个动作（`FUN_4202C420` 只是个 `return *DAT != 0` 的判定）。

### 19.6 本仓库的落地

`config.h` 加了 `VOLUME_UP_BUTTON_GPIO`(GPIO2) / `VOLUME_DOWN_BUTTON_GPIO`(GPIO4) / `VOLUME_STEP=10`，
板级 `InitializeButtons()` 里按上表实现：

- GPIO2：单击 `+10`；长按 `SetOutputVolume(100)` + 聊天区提示「最大音量」
- GPIO4：单击 `-10`；长按 `SetOutputVolume(0)`（本 repo 里 volume==0 就是静音，状态栏会出静音图标）+ 提示「已静音」
- 两个键的每次触发都调 `WakeUp()` 重置空闲计时，对齐原厂 `+0x20C = 0`

### 18.6 重大更正：原厂的电池读取是**死代码**

实机刷上带 `MenghuaPowerMonitor` 的固件后，读到的是 `772 mV（raw 877）`，而按 §18.2 的原厂 6 点表
（1950…2350）永远是 0%。回去逐条对 `PowerManager` 构造 `0x4202813C` 的机器码，发现原因：

```
420281bc: nsau  a9, a4          ; a4 = gpio2 (11)
420281bf: movi  a8, 20
420281c1: srli  a9, a9, 5
420281c4: salt  a8, a8, a4      ; a8 = 20 + gpio
420281c7: or    a3, a9, a8
420281ca: bnez  a3, 0x42028339  ; ← 恒成立
...
42028339: retw.n                ; 构造函数就此返回
```

`a3 = (nsau(gpio)>>5) | (20 + gpio)`，对任何 `gpio`（含 `-1`，此时为 19）都非 0，所以
**`0x420281CA` 之后的所有代码永远不执行**：`adc_oneshot_new_unit`、`adc_oneshot_config_channel`、
`adc_cali_create_scheme_curve_fitting`、`esp_timer_create(CheckBattery)`、`esp_timer_start_periodic`
—— 全部是死代码。旁证：Ghidra 里 `CheckBattery`（`0x420280E0`）的直接交叉引用数为 **0**
（唯一引用来自死代码里 `l32r` 取的可调用地址）。

**结论**：
1. 原厂固件**从来没有真正读过电池**，`+0x34` 停在构造函数里写死的 **100**，
   所以原厂 UI 的电量恒为满格（或干脆不显示）。
2. §18.2 那张 6 点表、`vmax=690 / vmin=541`、以及据此推的「原厂口径 ≈ 我们 mV × 2.5」
   **统统作废**——它们是没跑过的代码，不构成任何标定依据。本文件 §18.2 里 ÷2.5 的换算已撤销。
3. 原厂真正跑过的只有两件：**GPIO13 电源自锁**（§18.1，构造里在死分支之前）和
   **1 s 周期的 `power_shutdown_timer`**（板级构造里建的，`0x420289C6` 起，§18.4）。

**因此电量必须自己标定**。现在的实现（`config.h`）：

```c
#define BATTERY_LEVEL_CALIBRATED 0   // 0 = 还没标定：不弹低电提示，只显示参考百分比
#define BATTERY_MV_EMPTY 700         // 0%   对应的引脚 mV
#define BATTERY_MV_FULL  900         // 100% 对应的引脚 mV
```

标定步骤（二选一）：

1. 万用表量电池正负极电压 `Vbat`，同时看日志里的引脚 mV：分压比 `k = Vbat / mV`；
   再按 1S 锂电 3.4 V(0%) / 4.2 V(100%) 换算成两个锚点，填进去、把 `BATTERY_LEVEL_CALIBRATED` 置 1。
2. 没有万用表就记两个点：充满电时的 mV（=`BATTERY_MV_FULL`）、设备快要自动关机时的 mV
   （=`BATTERY_MV_EMPTY`）。

实机当前读数（2026-12-09，USB 供电、充电口未接）：

```
I (1227) MenghuaPower: first sample: 778 mV (raw 884) -> 39%, charging=0
I (4227) MenghuaPower: sample[3]: 772 mV (raw 877), charging=0
```

读数在 772–778 mV、raw 877–884 之间稳定（不是悬空脚那种乱跳），说明 ADC 通路是通的；
若分压比是 1/5，对应电池 ≈ 3.86 V（约半电）。**这只是推测，标定前不要当真。**

### 18.7 顶栏图标（WiFi / 电池）为什么一直不显示，以及黑色主题

这一节记录一次完整的排错：结论是**面板/驱动程序/LVGL 全都没问题，图标画在了外壳边框盖住的
那条死带里**。写在这里是为了避免以后重复走同样的冤枉路。

#### 18.7.1 官方项目是怎么画这两个图标的

`main/display/lcd_display.cc` 只负责建 label，**真正的内容更新在
`main/display/lvgl_display/lvgl_display.cc::LvglDisplay::UpdateStatusBar()`**：

- 调用时机：`main/application.cc` 主循环每收到一次 `MAIN_EVENT_CLOCK_TICK`（1 s）调一次
  `display->UpdateStatusBar()`；`Application::StartNetwork()` 之后还会补一次
  `UpdateStatusBar(true)`。
- 电池：`board.GetBatteryLevel(level, charging, discharging)` 返回 true 才画；
  `charging` → `MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_BOLT`，否则按 8 档
  `FRAME_0/1/2/3/4/5/6/FULL` 取值（`level<=0→0`，`>=100→7`，其余 `1+(level-1)*6/99`）。
- 网络：每 10 次 tick 算一次，`board.GetNetworkStateIcon()` 返回非空才画。
  `WifiBoard` 的实现（`boards/common/wifi_board.cc:246`）：配网模式 → `WIFI`；
  未连上 → `WIFI_OFF`；RSSI ≥ -65 → `WIFI`，≥ -75 → `WIFI_2_BAR`，否则 `WIFI_1_BAR`。
- 写入方式：`lv_label_set_text(network_label_/battery_label_, icon)`，两个 label 的字体是
  `BUILTIN_ICON_FONT`（本板 = `font_material_symbols_16_4`），颜色取
  `lvgl_theme->text_color()`；有 `battery_icon_ / network_icon_` 两个指针缓存，值没变就不重写。
- **`LcdDisplay` 没有重写 `UpdateStatusBar()`**，所以不要去 `lcd_display.cc` 里找更新逻辑。

本板这两条链都是通的：`MenghuaS3Wifi : public WifiBoard` 拿到了
`WifiBoard::GetNetworkStateIcon()`，并且重写了 `GetBatteryLevel()`。

#### 18.7.2 当时观测到的现象（都来自实机，不是推测）

在 `LvglDisplay::UpdateStatusBar()` 里临时加探针（`MGDIAG`），一次就把 LVGL 侧问清了：

```
W (757) MGDIAG: batt len=3 hex=[ef 89 95] cp=U+F255 font=0x3fcebbf0 lineh=16 | glyph=1 box=16x8 | objw=16 objh=16 | txtcolor=000000 opa=255
W (757) MGDIAG: net  len=3 hex=[ee 98 be] cp=U+E63E font=0x3fcebbf0 lineh=16 | glyph=1 box=17x12 | objw=16 objh=16 | txtcolor=000000 opa=255
```

即：**文本已写入**（U+F255 = 满电、U+E63E = WiFi）、**字体就是图标字体**、`lv_font_get_glyph_dsc`
`glyph=1`（字形存在）、`opa=255`、对象 16×16。字体文件 `font_material_symbols_16_4.c` 的生成参数里
`-r` 范围同时包含 `0xe63e`（WiFi）和 `0xf24f-0xf257`（电池），也印证这一点。
→ **LVGL 侧一切正确，问题在“这些像素有没有落到玻璃上”。**

#### 18.7.3 有效的测量方法（值得复用）

1. **必须建在 `lv_layer_top()` 上，而且必须在 `SetupUI()` 之后。**
   早期把色块建在板级构造里（`SetupUI()` 之前），随后 `SetupUI()` 创建的全屏 `container_`
   把它们整个盖住，所以“色块从来没出现”——这是方法错误，不是显示错误。
   做法：`esp_timer_start_once(..., 5000ms)` 之后再建。
2. 色块用**纯色 + 大间隔**（20×20，x = 0/24/132/240/264，y=100），这样手机照片里可以直接
   按颜色分离像素、做拟合。
3. 拿照片做**仿射拟合**（5 个已知 LVGL x + 同一行 y），得到
   `photo_x = 3.994·lvgl_x + 59.5`（5 个点残差 < 2 px）。这条式子证明 **284 列全部上了玻璃，
   水平方向没有裁切**——光凭眼睛看“左边的图标不见了”很容易误判成水平裁切。
4. 再打一圈 2 px 边框 = LVGL `(0,0)-(283,239)`：四条边都在，但**只有底边贴着边壳，另外三条要
   斜着看才看得见** → 说明 `284×240` 地址窗口是对的，只是**外壳/圆角把最外圈约 2–4 px 压掉了**。

#### 18.7.4 结论与修法

- 根因：基类 `top_bar_` 铺满 `LV_HOR_RES`，`pad_left = spacing(4) = 4`，于是 WiFi 图标落在
  `x=8..23 / y=4..19`；电池在 `x=260..275`。这两个位置正好在**边框/圆角盖住的死带**里。
  （顶栏另外还有 `pad_top = spacing(2) = 4`，把图标又往上顶了一格。）
- 修法（`menghua_s3_wifi.cc` 里的 `MenghuaLcdDisplay : public SpiLcdDisplay`，只覆盖本板）：
  ```c
  void SetupUI() override {
      current_theme_ = LvglThemeManager::GetInstance().GetTheme("dark");  // 见 18.8
      SpiLcdDisplay::SetupUI();
      lv_obj_set_style_pad_left(top_bar_,  DISPLAY_VISIBLE_MARGIN,  0);   // 34
      lv_obj_set_style_pad_right(top_bar_, DISPLAY_VISIBLE_MARGIN,  0);
      lv_obj_set_style_pad_top(top_bar_,   DISPLAY_TOP_BAR_PAD_TOP, 0);   // 10
  }
  ```
  实测：两个图标完整可见。**注意 `SetupUI()` 是在建 UI 时直接读 `current_theme_`，所以主题
  必须在调基类之前改；之后调 `SetTheme()` 只能改已存在的对象，来不及。**

#### 18.7.5 走错过的方向（别再走）

- **“首次全屏 flush 丢了”**：为了验证曾每 2 s `lv_obj_invalidate(lv_screen_active())` 强制整屏
  重画，现象毫无变化 → flush 通路是好的，此路不通。（`esp_lcd_panel_draw_bitmap` 是按脏矩形
  发的，时钟每分钟那一小块能上屏，就说明通道没问题。）
- **“字体缺字形”**：断言前先查 `font_material_symbols_16_4.c` 生成参数里的 `-r` 范围，
  别猜。终端打印私用区字形（U+E63E/U+F255）会显示成空白，看起来像“字符串是空的”，
  要用 `hex=[..]` 打字节。
- **`lv_display_set_offset()`**：`esp_lvgl_port` 的 flush 直接用 `area->x1/y1`，
  **不读 `disp->offset_x/y`**，所以这条路无效；真要平移得用 `esp_lcd_panel_set_gap()`。
- **`esp_lcd_panel_set_gap()` 也没用上**：它把参数直接加到 CASET/RASET 起始地址
  （`esp_lcd_panel_st7789.c:209`，不在 swap 里做交换），本板 `swap_xy=1` 时语义是反的，
  而且实测地址窗口本来就对，不需要。
- **不要用“原厂也是白底/黑底”倒推可见区**：原厂底色（黑）与裁切无关，两件事别混在一起。

### 18.8 默认黑色主题

原厂是黑底。白底在这个机器上会把保护膜的双折射彩虹点全部照出来（用户实测），
所以本板固定用 `dark` 主题：`LvglThemeManager::GetInstance().GetTheme("dark")`，
背景 `0x000000`、文字/图标 `0xFFFFFF`。实现见 §18.7.4，写在 `MenghuaLcdDisplay::SetupUI()`
里，早于基类 `SetupUI()`。

> 备注：`LcdDisplay` 构造里本来会从 NVS 读 `Settings("display")` 的 `"theme"`（默认 `"light"`），
> 本板这一行覆盖把它盖掉，属于板级行为，不改进公共代码。

### 18.9 界面分层：顶栏 / 中间表情 / 底部四行字幕

参照 `main/boards/waveshare/esp32-s3-touch-lcd-1.54`（240×240）那套布局。**它的实现不在板级
代码里，而是两个 Kconfig 开关**，由板子的 `config.json` 追加：

```json
"CONFIG_USE_MULTILINE_CHAT_MESSAGE=y",
"CONFIG_DISPLAY_COMPACT_CHAT_BAND=y"
```

- `USE_MULTILINE_CHAT_MESSAGE`：`bottom_bar_` 改成「按内容自适应高度、从底部往上长」，
  `chat_message_label_` 用 `LV_LABEL_LONG_WRAP` 多行显示（否则是单行循环滚动）。
- `DISPLAY_COMPACT_CHAT_BAND`：`emoji_box_` 从整屏居中改到顶栏下面，`bottom_bar_` 加上
  `max_height`（`line_height*5 + pad*2`）并允许内部竖向滚动，长回复在带内滚动而不是往上顶。

本板两个开关都开了（否则拿不到「溢出时自动滚到最新一行」那段逻辑），但**它的三个默认值都不
合本机**，所以在 `MenghuaLcdDisplay::SetupUI()` 里覆盖：

| 项 | 1.54 默认 | 本板 | 原因 |
|---|---|---|---|
| 表情位置 | `TOP_MID, line_height+spacing(6)` 贴顶栏 | 顶栏下沿与字幕带上沿的**正中** | 284×240 上贴顶栏显得头重 |
| 字幕上限 | 5 行 | **4 行** | 用户要四行 |
| 底部留白 | 0（贴死底边） | **14 px** | 白字贴边会照出保护膜反光 |

实机自检（临时探针打完即删）确认的几何：

```
top_bar      (0,0)-(283,35)     284x36     # pad_top=16，图标 16 高
status_label (36,16)-(248,38)  213x23      # 时钟与图标同一基线
emoji_box    (110,49)-(173,112) 64x64      # 字形 30x30 居中
bottom_bar   (0,126)-(283,239)  284x114    # 4 行封顶 = 4*23 + 8 + 14
chat_label   (34,111)-(249,225) 216x115    # 被带裁到 4 行，已滚到最新行
```

**一个坑**：底边留白**不能**用 `lv_obj_align(bottom_bar_, BOTTOM_MID, 0, -N)` 表达——多行模式下
`LcdDisplay::SetChatMessage()` 每次都会把 `bottom_bar_` 重新贴到 `BOTTOM_MID, 0, 0`，偏移会被
抹掉。留白只能在 `bottom_bar_` 内部用 `pad_bottom` 表达（随重排一起走）。同理字幕左右留白用
`pad_left/right` + `chat_message_label_` 的宽度（`width_ - 2*DISPLAY_VISIBLE_MARGIN`）。

### 18.10 彩色表情：assets 分区与默认资源包

现象：中间的表情是**黑白线条**（Material Symbols 字形），不是 QQ/微信那种彩色表情。

原因不是字体也不是主题，而是**没有 assets 分区**：`LcdDisplay::SetEmotion()` 先查
`current_theme_->emoji_collection()`，取到图片就用彩色 PNG（`emoji_image_`）；取不到才退回
字形（`emoji_label_` + `noto emoji`/`material symbols` 字体）。而 `emoji_collection` 是
`Assets::LvglStrategy::Apply()` 解析 assets 分区里的 `index.json` 装上去的；分区不存在时
`Application::CheckAssetsVersion()` 直接返回，日志只有一行
`W Application: Assets partition is disabled for board menghua-s3-wifi`。

补法（三个地方，缺一不可）：

1. **分区表**：`partitions/v1/16m_assets.csv`（新增，前六段与 `16m.csv` 完全一致，只在末尾加
   `assets, data, spiffs, 0xD00000, 2M`）。`ota_0/ota_1` 偏移没动，OTA 兼容性不受影响。
2. **资源包**：`DEFAULT_EMOJI_COLLECTION` 在 `main/CMakeLists.txt` 的
   `CONFIG_BOARD_TYPE_MENGHUA_S3_WIFI` 分支里设为 `noto-color-emoji_64`（与
   `DISPLAY_EMOJI_BOX=64` 对齐）。`CONFIG_FLASH_DEFAULT_ASSETS` 本来就是默认（非 emote 模式），
   分区存在后构建会自动：
   - 由 `scripts/build_default_assets.py` 打出 `build/generated_assets.bin`（~960 KB：20 个
     彩色表情 PNG + `font_noto_sans_common_16_4`（868 KB，带逐字推送）+ `index.json`）；
   - `esptool_py_flash_to_partition(flash "assets" ...)` 自动把它写进 `assets` 分区。
3. **板级 config.json**：`CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions/v1/16m_assets.csv"`。

手动刷写（本项目一直跳 0x9000 保 WiFi 凭据）要带上分区表和资源包：

```sh
esptool --chip esp32s3 -p /dev/cu.usbmodem23101 -b 921600 \
  write-flash 0x8000 build/partition_table/partition-table.bin \
             0x100000 build/xiaozhi.bin \
             0xd00000 build/generated_assets.bin
```

实机确认：

```
I (537) Assets: The assets map size is 960 KB (partition 2048 KB)
I (657) Assets: Refreshing display theme...
W (707) EmojiCollection: Emoji not found: robot_2      ← 集合里只有 20 个 QQ 风格表情，没有 robot_2
probe emo: uses_image=1 img_hidden=0 img=(110,47)-(173,107)
```

`Emoji not found: robot_2` 是**预期**的：`Application::CheckAssetsVersion()` 本来就写了回退——
`SetEmotion("robot_2")` 失败就 `SetEmotion("neutral")`，而 `neutral.png` 在包里。

**副作用（重要）**：`assets.Apply()` 会先用 `SetTextFont()` 把文本字体换成
`font_noto_sans_common_16_4`，它的 `line_height` 是 **25**（原 `font_noto_sans_basic_16_4` 是 23）。
所以 §18.9 那套「4 行封顶」的几何必须在字体换过之后**再算一遍**，否则带高还是按 23 算的。
实现上把几何抽成 `ApplyBoardLayout()`，在 `SetupUI()` 和 `SetEmojiCollection()` 里各调一次
（后者正好是 `Assets::Apply()` 在挂完字体和表情集合后回调的接口），幂等、不依赖定时器。

---

## 20. 设置菜单、音量显示、唤醒应答、电池标定（2026-12-10 实机验证）

这一轮全部在真机上跑过，结论按「改之前要知道什么」组织。

### 20.1 设置菜单（`menghua_menu.h`）

四项：亮度、息屏时间、自动关机、AEC 默认。**全部写仓库已有的存储键，靠现成机制生效**，
公共代码一行没动：

| 项 | 范围/档位 | 存储键 | 生效机制 |
|---|---|---|---|
| 亮度设置 | 1–100，±5 | `display/brightness` | `SetBrightness()` 即时；开机 `RestoreBrightness()` |
| 息屏时间 | 1–30 分钟，±1 | `wifi/sleep_dim_min` | `PowerSaveTimer::ApplySettings()` 每秒轮询，1 s 内生效 |
| 自动关机 | 10–120 分钟，±10 | `wifi/sleep_off_min` | 同上 |
| AEC 默认 | 开(服务端)/关 | `menghua/aec_default` | 板级构造 `ApplyAecDefault()` → `SetAecMode()` |

键位（**BOOT 的原语义完全没动**）：

| 场景 | BOOT(GPIO0) | 音量+(GPIO2) | 音量−(GPIO4) | 组合键 |
|---|---|---|---|---|
| 正常态 | 单击切对话 · 双击切 AEC · 三击配网 | 单击 +10 · 长按 100 | 单击 −10 · 长按静音 | **开菜单** |
| 菜单内 | **单击 下一项** | 单击 值+ · 长按 到最大 | 单击 值− · 长按 到最小 | **关菜单** |

退出还有两条兜底：30 s 无操作自动退出；`GetDeviceState() != kDeviceStateIdle` 时自动退出
（服务端断线重连会把状态改走）。

**组合键怎么做的**：`Button` 只有 `OnPressDown/OnPressUp`，板级自己配对——
任一键按下时若另一键已按住且间隔 ≤ 400 ms（`MENU_COMBO_WINDOW_MS`）判定成立。
三个必须处理的副作用：

1. 成立后要抑制两键各自的**单击**（否则松手时会再调一次音量）——用时间戳窗 `MENU_COMBO_SUPPRESS_MS`；
2. 按住不放期间也要抑制**长按**（1 s 后 `LONG_PRESS_START` 照样会来），所以判定里带了 `combo_latched_`；
3. 两键都松开时再压一个窗口，因为 `SINGLE_CLICK` 在松开之后才派发。

**UI**：`lv_layer_top()` 上一块圆角面板（284×240 里 264×224，radius 18，border 2 白，bg 黑），
四行文本用主题文本字体（assets 加载后是 `font_noto_sans_common_16_4`），选中行外套一个
圆角选择框（宽 = 文本宽 + 16，高 30，radius 10）。所有 LVGL 调用都在 `DisplayLockGuard` 里。

### 20.2 顶栏音量显示

原厂是在调音量时**把顶栏时间临时换成音量数值**，本板照做，实现在
`MenghuaLcdDisplay::UpdateStatusBar()` 的覆盖里：

- `ShowVolumeHint(v)` 立刻写 `status_label_`，并记一个 1.5 s 的截止时间；
- 覆盖的 `UpdateStatusBar()` 在窗口内先跑基类（电池/网络图标照更新），再把时间位改成 `音量 N`；
- 窗口结束后把 `last_displayed_clock_min_` 置 -1 再调一次基类，强制立刻重画时间——
  这个成员是 `LvglDisplay` 的 protected，子类能碰，否则时间要等下一分钟才回来；
- **只在 `kDeviceStateIdle` 生效**，其它状态下顶栏是「连接中/说话中」，不能被覆盖。

### 20.3 唤醒后服务端应答（为什么之前只有「咚」）

`ContinueWakeWordInvoke()` 里那条分支原来是 `#if CONFIG_SEND_WAKE_WORD_DATA`，而这个符号
`depends on USE_AFE_WAKE_WORD || USE_CUSTOM_WAKE_WORD`。本板唤醒在 VB6824 里做，两者都是 n，
于是**从来不向服务端发 `listen/detect`**，只播本地 popup（「咚」），服务端自然不会开口。

修法（不改语义、只放宽条件）：新增 `CONFIG_WAKE_WORD_IN_CODEC`（本板 y），
把那儿改成 `#if CONFIG_SEND_WAKE_WORD_DATA || CONFIG_WAKE_WORD_IN_CODEC`。
芯片内唤醒没有本地录制的唤醒词音频，`PopWakeWordPacket()` 恒空，所以只发文本：

```
{"session_id":"...","type":"listen","state":"detect","text":"你好喵喵"}
```

实机确认：唤醒后服务端会正常应答。

### 20.4 电池标定：分压比 6.08，1100 mAh

**这台机器的供电结构**（拆机确认）：底部磁吸只引出 VCC/GND（充电），USB 是主板上独立的
SH1.0 调试口，两路分开；电池是 **103035 / 1100 mAh** 软包。ADC（GPIO11 / ADC2_CH0）的分压点
在**系统电源轨**上，不是独立的电池采样脚，所以插着 USB 时读到的是 VBUS。

实测（12 dB + curve fitting 之后的引脚 mV）：

| 状态 | 引脚 mV | raw | 反推电压 |
|---|---|---|---|
| USB 插着 | 797~823 | 905~937 | 4.85~5.00 V（= VBUS） |
| 电池（充满） | 690 | 781 | 4.20 V |
| 电池（用了一会儿） | 676 | 764 | 4.11 V |

`5.00 / 0.822 = 6.08`，`4.20 / 0.690 = 6.09` —— 两个方向独立算出同一个分压比，故取 **6.08**。

**结论：之前「电量 0%、图标空的」是锚点错，不是硬件问题。** 旧锚点 `700/900 mV` 对应
4.26~5.47 V，实物永远够不着。现在 `menghua_power.h` 用一张曲线表（线性会把 3.8 V 那一段算歪）：

| 引脚 mV | 562 | 579 | 595 | 612 | 628 | 645 | 661 | 694 |
|---|---|---|---|---|---|---|---|---|
| 电量 | 0% | 5% | 12% | 25% | 40% | 60% | 75% | 100% |
| 电池电压 | 3.40 | 3.52 | 3.62 | 3.72 | 3.82 | 3.92 | 4.02 | 4.22 V |

**充电检测（GPIO12）极性实测是「高 = 充电」**，`BATTERY_CHARGING_ACTIVE_LOW` 保持 0：
底座充电 → 闪电图标；拔线用电池 → 普通电量图标；插 USB → 普通满格（读数被 VBUS 顶到 100%，
调试态，日常看不到）。

> 电量图标在**插着 USB** 时一定显示满格，因为分压挂在系统电源轨上，物理上分不出电池还剩多少。
> 这是硬件接法决定的，不是 bug。

### 20.5 音量键"无效"的排查结论（记下来别再走一遍）

现象：修改后用户报「音量键完全无效、组合键也无效」。实际全部正常，只是**没有视觉反馈**。

证据（串口，按键时逐条）：

```
KEYS vol+/gpio2 level 1 -> 0        ← 空闲 1、按下 0，低有效 + 内部上拉，与原厂一致
vol+ press / vol+ release           ← iot_button 回调正常派发
volume -> 30 … 70                   ← 命令真的发出去了
combo detected (gap 9~64 ms)        ← 组合键判定成立
MenghuaMenu: menu opened / closed   ← 菜单确实开了又关
```

**教训**：音量这种"改了但看不见"的功能，光凭用户描述无法判断是按键没触发还是没显示。
下次先加一条 `volume -> N` 的日志，再谈"无效"。

### 20.6 `Button` 的多连击改造已回退

`5b00057b` 曾把 `on_multiple_click_` 单槽改成按 clicks 分别存回调，理由是「chd 两块板各注册了
两处、只有后注册的生效」。**这个理由不成立**：全仓库 `OnMultipleClick(` 每块板只调用一次
（chd 那几行里多出来的是 `ESP_LOGD` 日志，不是注册）；而且原厂的 `Button` 也是单槽
（`FUN_421c32ac` 只调 `btn+0x58` 一个 `std::function`，完全不看 clicks），双击走的是
**事件 5 `BUTTON_DOUBLE_CLICK`**，三连击走事件 6 + clicks=3，两者本来就分槽。

现在已回退成原样，本板双击用 `OnDoubleClick`、三连击用 `OnMultipleClick(..., 3)`。
