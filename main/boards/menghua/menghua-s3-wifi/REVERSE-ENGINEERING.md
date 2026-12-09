# 白日梦话 S3（menghua-s3-wifi）固件逆向 — IDA 交接说明

> 目的：从厂商 1.9.7 固件里取出**板级硬件引脚表**，用于在 xiaozhi 2.6.0 上重建本板支持。
> 本文档由构建机上的初步分析整理而成；剩余工作需在有 IDA Pro 的机器上完成。

---

## 1. 最终产出（只要这一张表）

把下面这些值填好发回来即可：

| 项目 | 宏 / 构造参数 | 值 |
|---|---|---|
| 显示 SPI SCLK | `DISPLAY_SCL` | ? |
| 显示 SPI MOSI | `DISPLAY_SDA` | ? |
| 显示 DC | `DISPLAY_DC` | ? |
| 显示 RST | `DISPLAY_RES` | ? |
| 显示 CS | `DISPLAY_CS`（可能是 `GPIO_NUM_NC`） | ? |
| 显示宽度 | `DISPLAY_WIDTH` | ? |
| 显示高度 | `DISPLAY_HEIGHT` | ? |
| offset_x / offset_y | `DISPLAY_OFFSET_X/Y` | ? |
| mirror_x / mirror_y / swap_xy | `DISPLAY_MIRROR_X/Y`, `DISPLAY_SWAP_XY` | ? |
| 背光引脚 | `DISPLAY_BACKLIGHT_PIN` | ? |
| 背光反相 | `DISPLAY_BACKLIGHT_OUTPUT_INVERT` | ? |
| 按键 | `BOOT_BUTTON_GPIO` | ? |
| VB6824 UART TX | `CODEC_TX_GPIO`（ESP32 发） | ? |
| VB6824 UART RX | `CODEC_RX_GPIO`（ESP32 收） | ? |
| ML307 UART TX/RX | `ML307_TX_PIN` / `ML307_RX_PIN` | ? |
| 电源管理 GPIO 1 | `PowerManager(gpio1, ...)` | ? |
| 电源管理 GPIO 2 | `PowerManager(..., gpio2, ...)` | ? |
| 电池 ADC 通道 | `PowerManager(..., adc_channel)` | ? |
| 电池电压区间 | `PowerManager(..., vmin, vmax)` 两个 int | ? |

填充示例（改这一处即可复用已建好的板目录）：

```c
// main/boards/menghua/menghua-s3-wifi/config.h
#define DISPLAY_SCL GPIO_NUM_xx
#define DISPLAY_SDA GPIO_NUM_xx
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

### IDA 小技巧

- Xtensa 的常量多为 `movi a?, <imm>`；把小端立即数当十进制看，值就是 GPIO 号。
- `GPIO_NUM_NC` 编译后是 **-1**（`0xffffffff`），不是 0。
- 反编译视图（F5）对 Xtensa 支持较好，能直接把 `buscfg.mosi_io_num = 41;` 之类还原出来。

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

## 7. 当前分析状态与卡点

**已完成**：段表还原、字符串与锚点定位、ELF 重建脚本、`PowerManager` 所在函数定位
（`0x420195c3`）、VB6824 在 IDF 6.1 上的编译链接验证（见
`backups/menghua-s3-wifi/VB6824-IDF6-验证记录.md`）。

**卡点**：构建机上没有可用的 Xtensa 反汇编器——
- `apt` 的 radare2 只有 5.5.0，**不带 xtensa 插件**（报 `asm.arch: cannot find (xtensa)`，回退成 x86 解码，结果不可用）
- 想从源码编译新版 radare2，但构建机到 GitHub 的 `git clone` / `curl` 被重置（`Recv failure: Connection reset by peer`）
- GNU `xtensa-esp32s3-elf-objdump` 可用且解码正确，但**线性扫描在字面量池处会失步**，
  整段反汇编不可靠；且它没有交叉引用能力
- 自己写的 L32R 扫描器（`tools/l32r_scan.py`）能命中「字面量直接等于目标」的情况，
  但编译器把常量合并为「基址 + addi」时只能部分覆盖

**这正是建议改用 IDA 的原因**：IDA 是递归下降 + 完整交叉引用，且原生支持 Xtensa，
上述问题都不存在。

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
