#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define BOOT_BUTTON_GPIO        GPIO_NUM_0

// 注意：本机固件经逆向确认使用 SPI3_HOST + ST7789。
// 以下引脚取自 zhengchen-1.54tft-ml307（同为 SPI3 + 240x240 ST7789），为第一组候选；
// 若屏幕不亮，改 DISPLAY_* 与 DISPLAY_BACKLIGHT_PIN 重试其它候选组。
// 背光不能用 GPIO20：ESP32-S3 上 GPIO19/20 是 USB D-/D+，驱动它会直接干掉 USB 枚举。
#define DISPLAY_SDA GPIO_NUM_41
#define DISPLAY_SCL GPIO_NUM_42
#define DISPLAY_RES GPIO_NUM_45
#define DISPLAY_DC  GPIO_NUM_40
#define DISPLAY_CS  GPIO_NUM_21

#define DISPLAY_WIDTH   240
#define DISPLAY_HEIGHT  240
#define DISPLAY_SWAP_XY  false
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_OFFSET_X  0
#define DISPLAY_OFFSET_Y  0

#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_4
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

#endif  // _BOARD_CONFIG_H_
