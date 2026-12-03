#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

/*
    格子派 AI-2E（ESP32-S3R8 + ES8311/ES7210 + 4G 预留）

    硬件要点：
    - 音频：ES8311(DAC) + ES7210(ADC) 双芯片，BoxAudioCodec 全双工，PA=IO46 高有效
    - 屏幕：ST7789 SPI 240x240，背光 IO9（当前整机不接屏，固件走 NoDisplay）
    - 充电：LGS4056，CHRG=IO8，DONE=IO19
    - 4G：板上无模块，IO17 保持低电平断电
    - 按键：仅 BOOT(IO0) 与 RESET(EN) 两个实体键；IO18/IO2 为预留焊盘
*/

#include <driver/gpio.h>

// 与服务端 TTS 的 24kHz 对齐：输出不再需要 24k->16k 降采样，音质更好且省一次重采样。
// BoxAudioCodec 要求输入输出采样率相等；AFE 仍固定 16k，由 AudioService 的
// input_resampler 负责 24k->16k。
#define AUDIO_INPUT_SAMPLE_RATE 24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_40
#define AUDIO_I2S_GPIO_WS GPIO_NUM_45
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_39
#define AUDIO_I2S_GPIO_DIN GPIO_NUM_21
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_48

#define AUDIO_CODEC_PA_PIN GPIO_NUM_46
#define AUDIO_CODEC_I2C_SDA_PIN GPIO_NUM_38
#define AUDIO_CODEC_I2C_SCL_PIN GPIO_NUM_47
#define AUDIO_CODEC_ES8311_ADDR ES8311_CODEC_DEFAULT_ADDR
#define AUDIO_CODEC_ES7210_ADDR ES7210_CODEC_DEFAULT_ADDR

#define BUILTIN_LED_GPIO GPIO_NUM_13
#define MODULE_4G_POWER_GPIO GPIO_NUM_17
#define BOOT_BUTTON_GPIO GPIO_NUM_0
#define BOOT_BUTTON_2_GPIO GPIO_NUM_2
#define VOLUME_UP_BUTTON_GPIO GPIO_NUM_18
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_NC

// 依据原理图：IO8=LGS4056_CHRG，IO19=LGS4056_DONE；厂商原值 41/14 实测为悬空（模板遗留），勿改回
#define CHARGING_GPIO GPIO_NUM_8
#define DONE_GPIO GPIO_NUM_19

#define RESET_NVS_BUTTON_GPIO GPIO_NUM_NC
#define RESET_FACTORY_BUTTON_GPIO GPIO_NUM_NC

#define BATTERY_ADC_PIN GPIO_NUM_3

#define DISPLAY_SPI_SCK_PIN GPIO_NUM_4
#define DISPLAY_SPI_MOSI_PIN GPIO_NUM_5
#define DISPLAY_DC_PIN GPIO_NUM_6
#define DISPLAY_SPI_CS_PIN GPIO_NUM_7
#define DISPLAY_RES GPIO_NUM_15
#define DISPLAY_BLK GPIO_NUM_9
#define DISPLAY_WIDTH 240
#define DISPLAY_HEIGHT 240
#define DISPLAY_SWAP_XY false
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_OFFSET_X 0
#define DISPLAY_OFFSET_Y 0
#define DISPLAY_BACKLIGHT_PIN DISPLAY_BLK
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

#define Module_4G_RX_PIN GPIO_NUM_42
#define Module_4G_TX_PIN GPIO_NUM_1
#define Module_4G_DTR_PIN GPIO_NUM_NC

#define EARPHONE_CK_PIN GPIO_NUM_16

// 在线故事云服务（部署方法见 /opt/xiaozhi/story-cloud-deploy.md）
// base 为服务地址，不含结尾斜杠；留空则 MCP 工具会提示先配置。
// key 建议留空，首次用语音指令配置：调用 self.story.setup 写入 NVS。
#define STORY_SERVICE_BASE "http://192.168.22.153:8080"
#define STORY_API_KEY "sc_R5Qk_R3MPr9qWc2USPgAGIcarQQ4KQqnWGVo2ELkJ5s"

#endif // _BOARD_CONFIG_H_
