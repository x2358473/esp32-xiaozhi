#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>
#include <esp_adc/adc_oneshot.h>

#define AUDIO_INPUT_SAMPLE_RATE 16000
#define AUDIO_OUTPUT_SAMPLE_RATE 16000

// 以下常量全部由原厂固件（menghua-app.elf）反汇编确认，见 REVERSE-ENGINEERING.md §1。

#define BOOT_BUTTON_GPIO GPIO_NUM_0

// 音量键：原厂板级构造里另外建了两个 Button（GPIO2 / GPIO4），语义从
// InitializeButtons() @0x4202833C 的回调里挖出来（见 §19）：
//   GPIO2 单击 音量 +10 / 长按 跳到最大并提示「最大音量」
//   GPIO4 单击 音量 -10 / 长按 静音并提示「已静音」
#define VOLUME_UP_BUTTON_GPIO GPIO_NUM_2
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_4
#define VOLUME_STEP 10

// 显示：ST7789 @ SPI3_HOST，物理 240x284，swap_xy 后 284x240。
#define DISPLAY_SDA GPIO_NUM_15  // spi_bus_config_t.mosi_io_num
#define DISPLAY_SCL GPIO_NUM_16  // spi_bus_config_t.sclk_io_num（miso 未接）
#define DISPLAY_RES GPIO_NUM_18  // esp_lcd_panel_dev_config_t.reset_gpio_num
#define DISPLAY_DC GPIO_NUM_17   // esp_lcd_panel_io_spi_config_t.dc_gpio_num
#define DISPLAY_CS GPIO_NUM_21   // esp_lcd_panel_io_spi_config_t.cs_gpio_num

#define DISPLAY_WIDTH 284
#define DISPLAY_HEIGHT 240
#define DISPLAY_SWAP_XY true
#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y false
// 顶栏内缩：284×240 的地址窗口本身是对的（打一圈 2px 边框验证过，四条边都落在玻璃上），
// 但外壳边框 + 圆角会把最外圈约 2–4 px 压掉。基类顶栏铺满 284、pad 只有 4，于是 WiFi 图标
// 落在 x=8/y=4，正好进了这条死带 —— 这就是「WiFi 和电池从来没出现过」的真正原因（§18.7）。
// 实测左右 34、顶部 10 时两个图标完整可见。
#define DISPLAY_VISIBLE_MARGIN 34
// 字幕区：最多 4 行、超出在带内滚动；底部再留 14 px，别把白字压到边框上（边框处白字
// 会照出保护膜的反光）。
#define DISPLAY_CHAT_LINES 4
#define DISPLAY_BOTTOM_BAR_PAD_BOTTOM 14
// 表情框：固定 64×64 并把字形居中，这样情绪切换成图片时尺寸也不会跳。
#define DISPLAY_EMOJI_BOX 64
// 顶栏/状态栏内容离上沿的距离（原来是 4，白字几乎贴着边框）。
#define DISPLAY_TOP_BAR_PAD_TOP 16
#define DISPLAY_OFFSET_X 0
#define DISPLAY_OFFSET_Y 0

#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_14  // PwmBacklight::PwmBacklight(14, false, 25000)
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

// 第二阶段（音频/网络/电源）用到的已确认常量：

// VB6824 语音芯片：UART1，2 Mbps，uart_set_pin(1, tx, rx, -1, -1)
#define AUDIO_CODEC_UART_TX_PIN GPIO_NUM_9
#define AUDIO_CODEC_UART_RX_PIN GPIO_NUM_10

// ML307/EC801E 4G 模组：UART2，tx/rx 落在 U0TXD/U0RXD 焊盘上（原厂即如此，
// 因此原厂固件的 UART0 控制台不可用，日志走 USB-Serial-JTAG）。
#define MODEM_UART_TX_PIN GPIO_NUM_44
#define MODEM_UART_RX_PIN GPIO_NUM_43
#define MODEM_DTR_PIN GPIO_NUM_NC

// 电源域（2026-12-09 补挖，证据见 REVERSE-ENGINEERING.md §18）
//
// 电源自锁：板级构造里先 gpio_config(引脚13, 输出) 再 gpio_set_level(13, 1)；
// 关机定时器到点后把它拉 0。原厂就是这么"软关机"的，我们的固件之前没碰这个脚。
#define POWER_HOLD_PIN GPIO_NUM_13

// PowerManager(gpio1, gpio2, vmax, vmin, adc_handle) @0x4202813C
//   gpio1 = GPIO12 充电检测输入，**高电平 = 正在充电**
//   gpio2 = GPIO11 电池 ADC；gpio > 10 ⇒ ADC_UNIT_2、channel = gpio - 11 = 0
//   ADC 配置：12 dB 衰减 + 12 bit + 曲线拟合校准（校准成功才用 mV，否则退原始码）
//   百分比不用 vmax/vmin，而用 6 点表（引脚 mV）：1950→0 / 2030→20 / 2110→40 /
//   2190→60 / 2270→80 / 2350→100（**原厂校准口径**）。本板实测同一路电压用 12 dB +
//   curve-fitting 只读到 779 mV，与原厂 1950 差 ≈2.5 倍，故 menghua_power.h 里的表是
//   原厂值 ÷2.5 换算后的结果（780→0 … 940→100）
//   vmax=690 / vmin=541 只出现在「低于 541 判 0%」这条走不到的分支里，留着备查
#define BATTERY_CHARGING_DETECT_PIN GPIO_NUM_12
#define BATTERY_ADC_PIN GPIO_NUM_11
#define BATTERY_ADC_UNIT ADC_UNIT_2
#define BATTERY_ADC_CHANNEL ADC_CHANNEL_0
#define BATTERY_VMAX_MV 690
#define BATTERY_VMIN_MV 541
// 原厂语义是「高电平 = 充电中」（0x420280E0）。2026-12-10 实测：插着 USB 读到 chg=0
// （即 GPIO12=0），但同一时刻电池仍是满的读数、拔线后设备直接断电 —— 说明"插着 USB"
// 并不等于"在充电"，无法据此判定极性。**保持原厂语义不变**，等确认充电是否真的发生
// （插墙充 1 小时后再看电池电压）再决定要不要改成 1。
#define BATTERY_CHARGING_ACTIVE_LOW 0

// 重要：原厂 PowerManager 的电池读取整段是**死代码**（0x420281CA 那条 bnez 恒成立，
// 直接 retw，ADC/校准/定时器全没跑），所以原厂固件从来没真读过电池，电量恒为 100%。
// 见 REVERSE-ENGINEERING.md §18.6。
//
// 2026-12-10 实机标定（12 dB + curve fitting 之后的引脚 mV）。这台机器的供电结构：
//   底部磁吸只给 VCC/GND（充电用），USB 是主板上独立的 SH1.0 调试口，两路分开。
//   ADC 分压点在**系统电源轨**上，不是独立的电池采样脚，所以：
//     USB 插着 → 读到的是 VBUS；用电池 → 读到的是电池电压。
//
// 实测两组数据：
//   USB 插着  ：822~823 mV（raw 935~937）  → VBUS 5.00 V / 0.822 V ⇒ 分压比 6.08
//   电池开机  ：676~691 mV（raw 764~783）  → 676/6.08 = 4.11 V、690/6.08 = 4.20 V
// 两者自洽（5.000 V 恰好反推 6.08，电池读数落在满电区间），故分压比取 6.08。
//
// 结论：电池一直是满的。之前"电量 0%、图标空的"是因为锚点用了 700/900 mV，
// 对应 4.26~5.47 V，实物永远够不着。现在的锚点按 6.08 换算：
//   0%   = 3.40 V / 6.08 ≈ 562 mV
//   100% = 4.20 V / 6.08 ≈ 694 mV
// 中途的非线性由 menghua_power.h 里的曲线表处理。
// 插 USB 时读数会顶到 5 V（≈822 mV），会被夹到 100% —— 那是调试态，忽略即可。
#define BATTERY_LEVEL_CALIBRATED 1
#define BATTERY_MV_EMPTY 562  // 0%   引脚 mV（= 3.40 V / 6.08）
#define BATTERY_MV_FULL 694   // 100% 引脚 mV（= 4.20 V / 6.08）

// 省电/关机节奏（原厂 board 构造 @0x4202872C + power_shutdown_timer @0x42027520）：
//   PowerSaveTimer(-1, 300)          空闲 300 s 进休眠
//   power_shutdown_timer 1 s 周期    未充电连续 7200 s、或充电中连续 1800 s → 拉低 GPIO13 关机
#define POWER_SAVE_SLEEP_SECONDS 300
#define POWER_SAVE_SHUTDOWN_SECONDS 7200

// 设置菜单（menghua_menu.h）。
// 开关：音量+ 与音量− 同时按住（组合键），再按一次退出；30 s 无操作自动退出。
// 菜单内：BOOT 单击切到下一项，音量+/- 单击调值、长按跳到端点。
// 四项都写已有的存储键，靠现成机制生效，不改公共代码：
//   亮度     display/brightness   → Backlight::RestoreBrightness() 开机读
//   息屏     wifi/sleep_dim_min   → PowerSaveTimer::ApplySettings() 每秒轮询
//   自动关机 wifi/sleep_off_min   → 同上
//   AEC 默认 menghua/aec_default  → 板级构造里 SetAecMode()
#define MENU_BRIGHTNESS_MIN 1
#define MENU_BRIGHTNESS_MAX 100
#define MENU_BRIGHTNESS_STEP 5
#define MENU_SLEEP_MIN 1
#define MENU_SLEEP_MAX 30
#define MENU_SHUTDOWN_MIN 10
#define MENU_SHUTDOWN_MAX 120
#define MENU_SHUTDOWN_STEP 10
#define MENU_IDLE_CLOSE_SECONDS 30
// NVS 键名上限 15 字符；namespace 同理。
#define MENU_NVS_NAMESPACE "menghua"
#define MENU_NVS_AEC_DEFAULT "aec_default"
// 组合键判定：两键按下时间差上限，以及判定成立后抑制单击/长按的时间窗
#define MENU_COMBO_WINDOW_MS 400
#define MENU_COMBO_SUPPRESS_MS 800

#endif  // _BOARD_CONFIG_H_
