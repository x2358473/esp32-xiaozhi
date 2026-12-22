# 产品链接

[微雪电子 ESP32-S3-Touch-LCD-1.54](https://www.waveshare.net/shop/ESP32-S3-Touch-LCD-1.54.htm)
[微雪电子 ESP32-S3-LCD-1.54](https://www.waveshare.net/shop/ESP32-S3-LCD-1.54.htm)

# 编译配置命令

**克隆工程**

```bash
git clone https://github.com/78/xiaozhi-esp32.git
```

**进入工程**

```bash
cd xiaozhi-esp32
```

**使用脚本编译（推荐，会自动带好板卡参数）**

```bash
python scripts/build.py waveshare/esp32-s3-touch-lcd-1.54 --language zh-CN
```

**或手动配置编译目标为 ESP32S3**

```bash
idf.py set-target esp32s3
idf.py menuconfig     # Xiaozhi Assistant -> Board Type -> Waveshare ESP32-S3-Touch-LCD-1.54
idf.py build flash monitor
```

# 服务端

本板卡不覆盖 `CONFIG_OTA_URL`，使用 `main/Kconfig.projbuild` 的官方默认地址 `https://api.tenclass.net/xiaozhi/ota/`。
设备 NVS 里已保存的 `wifi/ota_url` 优先级更高，之前写过自定义地址的旧设备需清空 NVS 或在配网页清空自定义 OTA URL，才会走官方默认地址。

---

# 本 fork 追加的功能

硬件是 ESP32-S3R8（8 MB PSRAM）+ **16 MB Flash**（默认分区表就是 `partitions/v2/16m.csv`，无需改配置），
1.54 寸 240×240 电容触摸 IPS（CST816）。

## 硬件引脚

| 功能 | 引脚 |
| --- | --- |
| I2S MCLK / WS / BCLK / DIN / DOUT | 8 / 10 / 9 / 11 / 12 |
| 功放 PA | 7 |
| Codec I2C SDA / SCL | 42 / 41 |
| 屏幕 SPI CS / MOSI / CLK / DC / RST | 21 / 39 / 38 / 45 / 40（mode 3） |
| 触摸 INT / RST | 48 / 47（I2C 与 codec 共用） |
| 背光 | 46 |
| 电池使能 / 电池 ADC / 充电检测 | 2 / 1 / 3 |
| PWR / VOL+ / VOL− | 5 / 4 / 0（VOL− 与 BOOT strapping 复用） |

## 触摸 UI（`touch_display.{h,cc}`，`TouchLcdDisplay : SpiLcdDisplay`）

CST816 由上游的 `esp_lcd_touch_new_i2c_cst816s` + `lvgl_port_add_touch` 采集，手势逻辑全部在这一层：

| 手势 | 面板关闭时 | 面板打开时 |
| --- | --- | --- |
| 单击 | 切换对话状态（`ToggleChatState`） | 忽略 |
| 下滑 | 打开设置面板 | 忽略（关闭请上滑） |
| 上滑 | **刻意忽略**（点击已经能切对话，避免重复） | 关闭设置面板 |
| 左右滑（≥40 px 且横向占主导） | 切换明/暗主题 | 忽略 |

- 点击判定在 indev 层做：位移 < 15 px、时长 < 700 ms 才算单击。
- 设置页打开时，**上滑（上移 ≥ 40 px 且竖向占主导）优先于控件命中区**：无论从滑条、按钮还是空白处起手都能关闭面板；下滑仍忽略。被识别为滑动的那次松手会停掉 LVGL 的 `SHORT_CLICKED` / `CLICKED` 派发，避免上滑从「关机」键起手时触发关机。左右拖滑条仍归控件。
- 页面关闭时，按下点落在控件上的情况不存在；打开时短点仍由控件处理（音量/亮度滑条、AEC、按钮行有 12 px 容差）。
- 设置面板：音量 / 亮度 / 息屏 / 自动关机四条滑条，AEC 按钮，配网 / 关机按钮。顶部「设 置」标题已删除；四行 40 px 滑条 + 40 px 按钮行 + 6 px 行距（上下内边距各 6 px）共 236 px，正好放进 240 px 面板。
  - 音量只在**松手**时应用一次（`AudioCodec::SetOutputVolume` 每次都写 NVS，不能连续调用）；
  - 亮度实时生效，松手时写 NVS `display/brightness`。
  - 滑条为 110×14（自动关机行为 84×14，给四字标签留空间）、旋钮 22×22 圆角、`ext_click_area` 16，并且**整行都可点可拖**：LVGL 9.5 的 slider
    做了「只认旋钮」的高级命中测试（`lv_slider.c` 的 `LV_EVENT_HIT_TEST`），点轨道根本不会进 widget，
    所以由行对象接管 `PRESSING` / `RELEASED`：确认横向拖动（≥ 15 px）后才按触摸点 x 改值，短点轨道在松手时取值，
    竖向上滑不会改值。
  - 「自动关机」滑条范围 0–30 分钟（0 显示 `OFF`，缺省 5 分钟），松手写 NVS `display/auto_off_min`，从下一次熄屏起生效。

## 小屏消息区（`CONFIG_DISPLAY_COMPACT_CHAT_BAND`）

240×240 上默认的单行循环滚动几乎没法读，所以这块板同时打开：

- `CONFIG_USE_MULTILINE_CHAT_MESSAGE=y`（上游开关，换行显示）
- `CONFIG_DISPLAY_COMPACT_CHAT_BAND=y`（**本 fork 新增**，见 `main/Kconfig.projbuild`）：
  - 表情框移到状态栏下方（`text_font->line_height + spacing(6)` = 40 px，状态栏占 4..32）；
  - 消息带上限高 `line_height * 5 + spacing(4) * 2` = 156 px（内容区正好 140 px = 5 行整），
    超出后竖向滚动，只有真的溢出时才滚到底，短消息时把偏移归零（否则会「削头」）；
- 表情素材从 `noto-color-emoji_64` 换成 `noto-color-emoji_32`（`main/CMakeLists.txt` 里本板那行）。

这两个开关默认都是 `n`，上游其它板卡零影响。

## 按键

| 按键 | 动作 |
| --- | --- |
| PWR（GPIO5）单击 | 切换对话状态 |
| PWR 长按（≥2 s） | 关机（拉低 `BATTERY_EN_PIN`，软锁存断电） |
| PWR 双击 | 背光 0 ↔ 50 切换 |
| PWR 三击 | 进 WiFi 配网 |
| VOL+（GPIO4）单击 / 长按 | 音量 +10（上限 100）/ 直接 100 |
| VOL−（GPIO0）单击 / 长按 | 音量 −10 / 静音 |
| VOL− 双击 | 切换 AEC（仅空闲时生效） |

## 省电

- `PowerSaveTimer(-1, 60, -1)`：60 秒无活动后熄屏。熄屏时背光归零、LCD 面板 `DISP OFF`、暂停 LVGL 显示刷新并跳过状态栏 UI 更新（电池/充电轮询保留），触摸唤醒后恢复并整屏刷新。
- `CONFIG_PM_ENABLE=y` + `esp_pm_configure`：两档固定频率——亮屏 240/240 MHz，熄屏 160/160 MHz（`min == max`，不做动态调频）；`light_sleep_enable = false`，不关麦、不关唤醒词。
- 自动关机：设置页「自动关机」滑条设置（`display/auto_off_min`，0–30 分钟，0 = `OFF`，缺省 5 分钟），从**熄屏那一刻**起算；到期且仍在放电、设备空闲、没有媒体播放/对话/音频通道占用时，拉低 `BATTERY_EN_PIN` 关机。充电时定时器停用。

## 已知问题

1. **双击亮度恢复的 bug**：`esp32-s3-touch-lcd-1.54.cc` 里 `brightness_last = 0; if (brightness_last == 0) ... else ...`，
   else 分支是死代码，「恢复上次亮度」永远不生效（一直是 0 ↔ 50）。
2. **充电检测没有去抖**：CHRG 直接读电平，插拔瞬间可能抖一下。
3. **电量只有 6 档**：`power_manager.h` 按 3.52 / 3.64 / 3.76 / 3.88 / 4.00 V 阈值返回 1/20/40/60/80/100，
   状态栏也只能画图标（`battery_label_` 用的是图标字体）。想把右上角改成数字需要新增
   `DISPLAY_BATTERY_PERCENT` 之类开关，目前**没做**。
4. 触摸目前只驱动本文件的设置面板与手势，`main/display/` 里没有其它控件响应触摸。
