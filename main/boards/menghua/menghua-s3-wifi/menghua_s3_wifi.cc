#include <driver/gpio.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>

#include "application.h"
#include "backlight.h"
#include "button.h"
#include "codecs/vb6824_audio_codec.h"
#include "config.h"
#include "display/lcd_display.h"
#include "lvgl_theme.h"
#include "menghua_power.h"
#include "power_save_timer.h"
#include "wifi_board.h"

#define TAG "MenghuaS3Wifi"

// 防止再次踩坑：ESP32-S3 上 GPIO19/20 是 USB D-/D+，GPIO43/44 是 UART0 控制台。
// 把其中任何一个配成显示/背光输出，都会让串口和 USB 下载通道失效（曾因此丢失 COM 口）。
// 注：原厂固件把 43/44 给了 ML307 模组（UART2），所以原厂 UART0 控制台本来就不可用，
// 日志走 USB-Serial-JTAG；本板不要在别处再复用 43/44。
#define MENGHUA_PIN_FORBIDDEN(p) ((p) == 19 || (p) == 20 || (p) == 43 || (p) == 44)
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_SDA), "DISPLAY_SDA must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_SCL), "DISPLAY_SCL must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_RES), "DISPLAY_RES must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_DC), "DISPLAY_DC must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_CS), "DISPLAY_CS must not be a USB/console pin");
static_assert(!MENGHUA_PIN_FORBIDDEN(DISPLAY_BACKLIGHT_PIN),
              "DISPLAY_BACKLIGHT_PIN must not be a USB/console pin");

// 白日梦话 S3（menghua-s3-wifi）板级定义。
// 显示：ST7789 @ SPI3，引脚/几何/时序均取自原厂固件反汇编（见 REVERSE-ENGINEERING.md §1）。
// 音频：VB6824 语音芯片，UART1（GPIO9 TX / GPIO10 RX，2 Mbps），PCM 16 kHz 单声道；
// 麦克风/喇叭接在 VB6824 上，ESP32 侧不占用 I2S。
// 电源：GPIO13 自锁 + GPIO12 充电检测 + GPIO11 电池 ADC，见 §18。
// 顶栏内缩：面板 284×240 的地址窗口是对的（打一圈 2px 边框验证过，四条边都落在玻璃上），
// 但**外壳边框 + 圆角把最外圈约 2–4 px 压掉**，所以贴边画的内容会被吃掉。基类顶栏铺满
// LV_HOR_RES，第一个图标落在 x=8 / y=4，正好进了这条死带 —— 这就是"WiFi 和电池从来没有
// 出现过"的真正原因（不是 flush、不是字体、不是主题）。这里左右各内缩 DISPLAY_VISIBLE_MARGIN、
// 顶部再压 DISPLAY_TOP_BAR_PAD_TOP，实测两个图标完整可见。
class MenghuaLcdDisplay : public SpiLcdDisplay {
public:
    MenghuaLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width,
                      int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y,
                      bool swap_xy)
        : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y,
                        swap_xy) {}

    void SetupUI() override {
        // 原厂是黑底：白底太亮，会把保护膜上的彩虹点全部照出来。所以在建 UI 之前先把
        // 主题切成 dark（SetupUI 直接读 current_theme_，之后再 SetTheme 已经晚了）。
        current_theme_ = LvglThemeManager::GetInstance().GetTheme("dark");
        SpiLcdDisplay::SetupUI();
        ApplyBoardLayout();
    }

    // assets 分区挂上以后，assets.Apply() 会先换文本字体（basic → common，逐字推送），
    // 再把彩色表情集合挂到主题上，最后调这个接口。字体一换 line_height 可能变，所以几何
    // 要按新字体再算一遍，否则字幕的 4 行封顶还是旧数字。
    void SetEmojiCollection(std::shared_ptr<EmojiCollection> collection) override {
        Display::SetEmojiCollection(collection);
        ApplyBoardLayout();
    }

private:
    // 顶栏 / 表情 / 字幕三段的几何，SetupUI 与资源加载后各算一次（幂等）。
    void ApplyBoardLayout() {
        DisplayLockGuard lock(this);
        auto* theme = static_cast<LvglTheme*>(current_theme_);
        const lv_font_t* text_font = theme->text_font()->font();
        const int pad = theme->spacing(4);  // = 8

        // 顶栏 + 状态栏一起往下收：白字贴边会照出保护膜的反光（§18.7 死带同理）。
        if (top_bar_ != nullptr) {
            lv_obj_set_style_pad_left(top_bar_, DISPLAY_VISIBLE_MARGIN, 0);
            lv_obj_set_style_pad_right(top_bar_, DISPLAY_VISIBLE_MARGIN, 0);
            lv_obj_set_style_pad_top(top_bar_, DISPLAY_TOP_BAR_PAD_TOP, 0);
        }
        if (status_bar_ != nullptr) {
            lv_obj_set_style_pad_top(status_bar_, DISPLAY_TOP_BAR_PAD_TOP, 0);
        }
        lv_obj_update_layout(lv_screen_active());
        const int top_bar_h = (top_bar_ != nullptr) ? lv_obj_get_height(top_bar_) : 0;

        // 字幕：4 行封顶、带内滚动、离底边留白。基类在多行模式下每次 SetChatMessage 都会
        // 把 bottom_bar_ 重新贴到 BOTTOM_MID(0,0)，所以底边留白只能用 pad_bottom 表达
        // （留白在对象内部，重排也带得走），不能用 align 的 y 偏移。
        const int band_h =
            text_font->line_height * DISPLAY_CHAT_LINES + pad + DISPLAY_BOTTOM_BAR_PAD_BOTTOM;
        if (bottom_bar_ != nullptr) {
            lv_obj_set_style_max_height(bottom_bar_, band_h, 0);
            lv_obj_set_style_pad_left(bottom_bar_, DISPLAY_VISIBLE_MARGIN, 0);
            lv_obj_set_style_pad_right(bottom_bar_, DISPLAY_VISIBLE_MARGIN, 0);
            lv_obj_set_style_pad_top(bottom_bar_, pad, 0);
            lv_obj_set_style_pad_bottom(bottom_bar_, DISPLAY_BOTTOM_BAR_PAD_BOTTOM, 0);
            lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_scroll_dir(bottom_bar_, LV_DIR_VER);
            if (chat_message_label_ != nullptr) {
                lv_obj_set_width(chat_message_label_, width_ - 2 * DISPLAY_VISIBLE_MARGIN);
                lv_obj_align(chat_message_label_, LV_ALIGN_TOP_MID, 0, 0);
            }
        }

        // 表情：在「顶栏下沿」与「字幕区上沿」之间居中（不是整屏中心），这样字幕写到
        // 四行也不会盖住它。基类的 compact 模式会把它贴到顶栏下面，这里覆盖掉。
        // 框固定成 DISPLAY_EMOJI_BOX，彩色表情图正好是这个尺寸；切成字形时靠 lv_obj_center 居中。
        if (emoji_box_ != nullptr) {
            const int free_top = top_bar_h;
            const int free_bottom = height_ - band_h;
            const int center_y = (free_top + free_bottom) / 2;
            lv_obj_set_size(emoji_box_, DISPLAY_EMOJI_BOX, DISPLAY_EMOJI_BOX);
            if (emoji_label_ != nullptr) {
                lv_obj_center(emoji_label_);
            }
            if (emoji_image_ != nullptr) {
                lv_obj_center(emoji_image_);
            }
            lv_obj_align(emoji_box_, LV_ALIGN_TOP_MID, 0, center_y - DISPLAY_EMOJI_BOX / 2);
        }
        lv_obj_update_layout(lv_screen_active());
    }
};

class MenghuaS3Wifi : public WifiBoard {
private:
    Button boot_button_;
    Button volume_up_button_;
    Button volume_down_button_;
    MenghuaLcdDisplay* display_ = nullptr;
    MenghuaPowerMonitor* power_ = nullptr;
    PowerSaveTimer* power_save_timer_ = nullptr;
    bool last_discharging_ = false;

    // 原厂 board 构造最先做的事：把 GPIO13 配成输出并拉高（电源自锁），
    // 关机时拉低即断电（power_shutdown_timer @0x42027520 就是这么干的）。
    // 顺序不能挪到显示/音频之后：某些批次硬件靠这根线维持供电。
    static void InitializePowerHold() {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << POWER_HOLD_PIN;
        io.mode = GPIO_MODE_OUTPUT;
        io.pull_up_en = GPIO_PULLUP_ENABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io));
        ESP_ERROR_CHECK(gpio_set_level(POWER_HOLD_PIN, 1));
    }

    void InitializePower() {
        // GPIO11 > 10 ⇒ 原厂固件用 ADC_UNIT_2 + channel 0（gpio - 11），不是 ADC1。
        power_ = new MenghuaPowerMonitor(BATTERY_CHARGING_DETECT_PIN, BATTERY_ADC_UNIT,
                                         BATTERY_ADC_CHANNEL);
    }

    // 原厂节奏：空闲 300 s 进休眠；未充电连续 7200 s 关机（充电中 1800 s 关机，
    // PowerSaveTimer 只能表达一档，这里取未充电那档，充电中不睡）。
    void InitializePowerSaveTimer() {
        power_save_timer_ =
            new PowerSaveTimer(-1, POWER_SAVE_SLEEP_SECONDS, POWER_SAVE_SHUTDOWN_SECONDS);
        power_save_timer_->OnEnterSleepMode([this]() {
            ESP_LOGI(TAG, "Enter sleep mode");
            GetDisplay()->SetPowerSaveMode(true);
            GetBacklight()->SetBrightness(10);
        });
        power_save_timer_->OnExitSleepMode([this]() {
            ESP_LOGI(TAG, "Exit sleep mode");
            GetDisplay()->SetPowerSaveMode(false);
            GetBacklight()->RestoreBrightness();
        });
        power_save_timer_->OnShutdownRequest([]() {
            ESP_LOGI(TAG, "Idle timeout, releasing power hold");
            gpio_set_level(POWER_HOLD_PIN, 0);
        });
        // 先按「放电中」使能；真正的开关跟着 GetBatteryLevel() 的充电状态走
        // （和 minsi-k08-dual 同一套做法：插电就停表，拔电就重置一轮）。
        power_save_timer_->SetEnabled(true);
    }

    void WakeUpPowerTimer() {
        if (power_save_timer_ != nullptr) {
            power_save_timer_->WakeUp();
        }
    }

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

        display_ = new MenghuaLcdDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                         DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                         DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    // 音量键：原厂单击 ±10、长按跳到 100 / 静音，并且每次按键都重置空闲关机计数
    // （原厂回调第一条指令就是 board+0x20C = 0，见 §19）。
    void AdjustVolume(int delta) {
        auto* codec = GetAudioCodec();
        if (codec == nullptr) {
            return;
        }
        int volume = codec->output_volume() + delta;
        if (volume < 0) {
            volume = 0;
        } else if (volume > 100) {
            volume = 100;
        }
        codec->SetOutputVolume(volume);
    }

    void SetVolumeWithHint(int volume, const char* hint) {
        auto* codec = GetAudioCodec();
        if (codec != nullptr) {
            codec->SetOutputVolume(volume);
        }
        // 原厂把提示打到聊天区（display 对象在 +0x1F0），这里用同一层接口。
        auto* display = GetDisplay();
        if (display != nullptr && hint != nullptr) {
            display->SetChatMessage("system", hint);
        }
    }

    // 按键全部对齐原厂反汇编（§19）：GPIO0 单击切对话/配网、双击切 AEC、三击配网；
    // GPIO2 音量 +（单击 ±10、长按 100）；GPIO4 音量 -（单击 -10、长按静音）。
    // 原厂每个回调第一条指令都是把 board+0x20C（空闲关机计数）清零，这里用 WakeUpPowerTimer()
    // 等价。
    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            WakeUpPowerTimer();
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
        boot_button_.OnMultipleClick(
            [this]() {
                WakeUpPowerTimer();
                auto& app = Application::GetInstance();
                app.SetAecMode(app.GetAecMode() == kAecOff ? kAecOnServerSide : kAecOff);
            },
            2);
        boot_button_.OnMultipleClick(
            [this]() {
                WakeUpPowerTimer();
                EnterWifiConfigMode();
            },
            3);

        // GPIO2：单击 +10，长按跳到最大
        volume_up_button_.OnClick([this]() {
            WakeUpPowerTimer();
            AdjustVolume(VOLUME_STEP);
        });
        volume_up_button_.OnLongPress([this]() {
            WakeUpPowerTimer();
            SetVolumeWithHint(100, "最大音量");
        });

        // GPIO4：单击 -10，长按静音（repo 里 volume==0 即静音，状态栏会出静音图标）
        volume_down_button_.OnClick([this]() {
            WakeUpPowerTimer();
            AdjustVolume(-VOLUME_STEP);
        });
        volume_down_button_.OnLongPress([this]() {
            WakeUpPowerTimer();
            SetVolumeWithHint(0, "已静音");
        });
    }

public:
    MenghuaS3Wifi()
        : boot_button_(BOOT_BUTTON_GPIO),
          volume_up_button_(VOLUME_UP_BUTTON_GPIO, false, 1000),
          volume_down_button_(VOLUME_DOWN_BUTTON_GPIO, false, 1000) {
        InitializePowerHold();
        InitializePower();
        InitializeSpi();
        InitializeDisplay();
        InitializeButtons();
        GetBacklight()->SetBrightness(100);
        InitializePowerSaveTimer();

        // VB6824 自己完成离线唤醒，唤醒词经 UART 上报；这里转交给应用层。
        auto* codec = static_cast<Vb6824AudioCodec*>(GetAudioCodec());
        codec->OnWakeUp([this](std::string word) {
            WakeUpPowerTimer();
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

    // 电量/充电状态进状态栏（lvgl_display 会周期调用），原厂也是这么显示的。
    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        if (power_ == nullptr) {
            return false;
        }
        level = power_->level();
        charging = power_->charging();
        // 分压比没标定前不要报「放电中」——否则 0% 会立刻弹出低电提示（原厂根本没读过电池，
        // 见 config.h / §18.6）。标定后把 BATTERY_LEVEL_CALIBRATED 置 1 即可恢复。
        discharging = !charging && BATTERY_LEVEL_CALIBRATED;
        // 充电时不让省电定时器计时（原厂充电走的是另一档 1800 s 关机）；
        // 插拔状态一变就重开一轮，避免「插着电被判定空闲」。
        if (discharging != last_discharging_) {
            last_discharging_ = discharging;
            if (power_save_timer_ != nullptr) {
                power_save_timer_->SetEnabled(discharging);
            }
        }
        return true;
    }
};

DECLARE_BOARD(MenghuaS3Wifi);
