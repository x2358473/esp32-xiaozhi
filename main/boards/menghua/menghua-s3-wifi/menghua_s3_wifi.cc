#include <driver/spi_common.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>

#include "application.h"
#include "backlight.h"
#include "button.h"
#include "codecs/vb6824_audio_codec.h"
#include "config.h"
#include "display/lcd_display.h"
#include "wifi_board.h"

#define TAG "MenghuaS3Wifi"

// 防止再次踩坑：ESP32-S3 上 GPIO19/20 是 USB D-/D+，GPIO43/44 是 UART0 控制台。
// 把其中任何一个配成显示/背光输出，都会让串口和 USB 下载通道失效（曾因此丢失 COM 口）。
// 注：原厂固件把 43/44 给了 ML307 模组（UART2），所以原厂 UART0 控制台本来就不可用，
// 日志走 USB-Serial-JTAG；本板不要在别处再复用 43/44。
#define MENGHUA_PIN_FORBIDDEN(p) \
    ((p) == 19 || (p) == 20 || (p) == 43 || (p) == 44)
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_SDA), "DISPLAY_SDA must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_SCL), "DISPLAY_SCL must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_RES), "DISPLAY_RES must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_DC), "DISPLAY_DC must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_CS), "DISPLAY_CS must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_BACKLIGHT_PIN), "DISPLAY_BACKLIGHT_PIN must not be a USB/console pin");

// 白日梦话 S3（menghua-s3-wifi）板级定义。
// 显示：ST7789 @ SPI3，引脚/几何/时序均取自原厂固件反汇编（见 REVERSE-ENGINEERING.md §1）。
// 音频：VB6824 语音芯片，UART1（GPIO9 TX / GPIO10 RX，2 Mbps），PCM 16 kHz 单声道；
// 麦克风/喇叭接在 VB6824 上，ESP32 侧不占用 I2S。
class MenghuaS3Wifi : public WifiBoard {
private:
    Button boot_button_;
    SpiLcdDisplay* display_ = nullptr;

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SDA;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SCL;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeDisplay() {
        ESP_LOGI(TAG, "Install panel IO");
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS;
        io_config.dc_gpio_num = DISPLAY_DC;
        io_config.spi_mode = 0;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        ESP_LOGI(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RES;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));

        display_ = new SpiLcdDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                     DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                     DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
        // 对齐原厂固件手感：双击切 AEC，三击进 WiFi 配网。
        // 本板 CONFIG_USE_DEVICE_AEC=n，device-side AEC 是空转，所以只能在
        // 服务端 AEC 和关闭之间切换（SetAecMode 会主动关掉当前音频通道）。
        boot_button_.OnMultipleClick([]() {
            auto& app = Application::GetInstance();
            app.SetAecMode(app.GetAecMode() == kAecOff ? kAecOnServerSide : kAecOff);
        }, 2);
        boot_button_.OnMultipleClick([this]() {
            EnterWifiConfigMode();
        }, 3);
    }

public:
    MenghuaS3Wifi() : boot_button_(BOOT_BUTTON_GPIO) {
        InitializeSpi();
        InitializeDisplay();
        InitializeButtons();
        GetBacklight()->SetBrightness(100);

        // VB6824 自己完成离线唤醒，唤醒词经 UART 上报；这里转交给应用层。
        auto* codec = static_cast<Vb6824AudioCodec*>(GetAudioCodec());
        codec->OnWakeUp([](std::string word) {
            Application::GetInstance().WakeWordInvoke(word);
        });
    }

    virtual AudioCodec* GetAudioCodec() override {
        static Vb6824AudioCodec audio_codec(AUDIO_CODEC_UART_TX_PIN, AUDIO_CODEC_UART_RX_PIN);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override { return display_; }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }
};

DECLARE_BOARD(MenghuaS3Wifi);
