#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// 以下常量全部由原厂固件（menghua-app.elf）反汇编确认，见 REVERSE-ENGINEERING.md §1。

#define BOOT_BUTTON_GPIO        GPIO_NUM_0

// 显示：ST7789 @ SPI3_HOST，物理 240x284，swap_xy 后 284x240。
#define DISPLAY_SDA GPIO_NUM_15   // spi_bus_config_t.mosi_io_num
#define DISPLAY_SCL GPIO_NUM_16   // spi_bus_config_t.sclk_io_num（miso 未接）
#define DISPLAY_RES GPIO_NUM_18   // esp_lcd_panel_dev_config_t.reset_gpio_num
#define DISPLAY_DC  GPIO_NUM_17   // esp_lcd_panel_io_spi_config_t.dc_gpio_num
#define DISPLAY_CS  GPIO_NUM_21   // esp_lcd_panel_io_spi_config_t.cs_gpio_num

#define DISPLAY_WIDTH   284
#define DISPLAY_HEIGHT  240
#define DISPLAY_SWAP_XY  true
#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y false
#define DISPLAY_OFFSET_X  0
#define DISPLAY_OFFSET_Y  0

#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_14   // PwmBacklight::PwmBacklight(14, false, 25000)
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

// 第二阶段（音频/网络/电源）用到的已确认常量：

// VB6824 语音芯片：UART1，2 Mbps，uart_set_pin(1, tx, rx, -1, -1)
#define AUDIO_CODEC_UART_TX_PIN GPIO_NUM_9
#define AUDIO_CODEC_UART_RX_PIN GPIO_NUM_10

// ML307/EC801E 4G 模组：UART2，tx/rx 落在 U0TXD/U0RXD 焊盘上（原厂即如此，
// 因此原厂固件的 UART0 控制台不可用，日志走 USB-Serial-JTAG）。
#define MODEM_UART_TX_PIN GPIO_NUM_44
#define MODEM_UART_RX_PIN GPIO_NUM_43
#define MODEM_DTR_PIN     GPIO_NUM_NC

// PowerManager(gpio1, gpio2, vmax_mv, vmin_mv, adc_handle)
//   gpio1 = 充电检测输入；gpio2 = 电池 ADC（GPIO11 > 10 ⇒ ADC_UNIT_2 / ADC2_CH0）
//   vmax/vmin 为 adc_cali_raw_to_voltage() 输出的 mV（约电池电压 1/6 分压点）
#define BATTERY_CHARGING_DETECT_PIN GPIO_NUM_12
#define BATTERY_ADC_PIN             GPIO_NUM_11
#define BATTERY_VMAX_MV             690
#define BATTERY_VMIN_MV             541

#endif  // _BOARD_CONFIG_H_
