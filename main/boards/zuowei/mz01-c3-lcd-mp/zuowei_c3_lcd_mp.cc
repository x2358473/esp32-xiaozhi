#include <driver/gpio.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>

#include <cstring>

#include "application.h"
#include "backlight.h"
#include "board.h"
#include "button.h"
#include "codecs/vb6824_audio_codec.h"
#include "config.h"
#include "display/lcd_display.h"
#include "lvgl_theme.h"
#include "zuowei_emoji_bitmaps.h"
#include "zuowei_power.h"
#include "wifi_board.h"

// 参考白日梦话 S3 的小屏布局：暗色主题，顶栏/状态栏收紧，表情固定在顶栏与
// 四行消息带之间居中，消息超长时在底部带内滚动。240×240 比 284×240 更窄，
// 左右留白取 8，避免底栏贴边。
class ZuoweiLcdDisplay : public SpiLcdDisplay {
public:
    ZuoweiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width,
                     int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y,
                     bool swap_xy)
        : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y,
                        swap_xy, DISPLAY_ROTATION) {}

    void SetupUI() override {
        current_theme_ = LvglThemeManager::GetInstance().GetTheme("dark");
        SpiLcdDisplay::SetupUI();
        ApplyBoardLayout();
    }

    void SetEmojiCollection(std::shared_ptr<EmojiCollection> collection) override {
        Display::SetEmojiCollection(collection);
        ApplyBoardLayout();
    }

    // 调音量时按白日梦话的做法，把顶栏时间临时换成音量数值。
    void ShowVolumeHint(int volume) {
        if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            return;
        }
        volume_hint_ = volume;
        volume_hint_until_ms_ = esp_timer_get_time() / 1000 + kVolumeHintMs;
        volume_hint_restore_ = true;
        DisplayLockGuard lock(this);
        if (status_label_ != nullptr) {
            lv_label_set_text_fmt(status_label_, "音量 %d", volume);
        }
    }

    void UpdateStatusBar(bool update_all = false) override {
        const int64_t now_ms = esp_timer_get_time() / 1000;
        const bool active = now_ms < volume_hint_until_ms_;
        if (active && Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
            SpiLcdDisplay::UpdateStatusBar(update_all);
            DisplayLockGuard lock(this);
            if (status_label_ != nullptr) {
                lv_label_set_text_fmt(status_label_, "音量 %d", volume_hint_);
            }
            return;
        }
        if (volume_hint_restore_) {
            volume_hint_restore_ = false;
            last_displayed_clock_min_ = -1;
            SpiLcdDisplay::UpdateStatusBar(true);
            return;
        }
        SpiLcdDisplay::UpdateStatusBar(update_all);
    }

    // 上游应用先请求 robot_2，但打包的 noto-color-emoji_64 没有该名字；映射到
    // neutral。C3 无 PSRAM 且软件解压 PNG 内存不足，所有内置表情直接画预解码位图。
    bool SetEmotion(const char* emotion) override {
        if (emotion == nullptr) {
            return false;
        }
        if (std::strcmp(emotion, "robot_2") == 0) {
            emotion = "neutral";
        }
        const lv_image_dsc_t* image = GetStaticEmoji(emotion);
        if (image != nullptr && emoji_image_ != nullptr) {
            DisplayLockGuard lock(this);
            if (gif_controller_) {
                gif_controller_->Stop();
                gif_controller_.reset();
            }
            lv_image_set_src(emoji_image_, image);
            emotion_uses_image_ = true;
            ShowEmotion();
            ESP_LOGI(TAG, "emotion %s -> static image %ux%u", emotion, image->header.w,
                     image->header.h);
            return true;
        }
        return SpiLcdDisplay::SetEmotion(emotion);
    }

private:
    static const lv_image_dsc_t* GetStaticEmoji(const char* name) {
        static lv_image_dsc_t descriptors[sizeof(kZuoweiEmojiBitmaps) /
                                          sizeof(kZuoweiEmojiBitmaps[0])] = {};
        for (size_t i = 0; i < sizeof(kZuoweiEmojiBitmaps) / sizeof(kZuoweiEmojiBitmaps[0]); ++i) {
            if (std::strcmp(name, kZuoweiEmojiBitmaps[i].name) != 0) {
                continue;
            }
            const auto& bitmap = kZuoweiEmojiBitmaps[i];
            auto& image = descriptors[i];
            if (image.data == nullptr) {
                std::memset(&image, 0, sizeof(image));
                image.header.magic = LV_IMAGE_HEADER_MAGIC;
                image.header.cf = LV_COLOR_FORMAT_RGB565A8;
                image.header.w = bitmap.width;
                image.header.h = bitmap.height;
                image.header.stride = bitmap.width * 2;
                image.data_size = bitmap.size;
                image.data = bitmap.data;
            }
            return &image;
        }
        return nullptr;
    }

    static constexpr int kVolumeHintMs = 1500;
    int volume_hint_ = 0;
    int64_t volume_hint_until_ms_ = 0;
    bool volume_hint_restore_ = false;

    void ApplyBoardLayout() {
        if (!setup_ui_called_) {
            return;
        }
        DisplayLockGuard lock(this);
        auto* theme = static_cast<LvglTheme*>(current_theme_);
        const lv_font_t* text_font = theme->text_font()->font();
        const int pad = theme->spacing(4);
        constexpr int kSideMargin = 8;
        constexpr int kTopPad = 4;
        constexpr int kChatLines = 4;
        constexpr int kBottomPad = 6;

        if (top_bar_ != nullptr) {
            lv_obj_set_style_pad_left(top_bar_, kSideMargin, 0);
            lv_obj_set_style_pad_right(top_bar_, kSideMargin, 0);
            lv_obj_set_style_pad_top(top_bar_, kTopPad, 0);
        }
        if (status_bar_ != nullptr) {
            lv_obj_set_style_pad_top(status_bar_, kTopPad, 0);
        }
        if (bottom_bar_ != nullptr) {
            const int band_h = text_font->line_height * kChatLines + pad + kBottomPad;
            lv_obj_set_style_max_height(bottom_bar_, band_h, 0);
            lv_obj_set_style_pad_left(bottom_bar_, kSideMargin, 0);
            lv_obj_set_style_pad_right(bottom_bar_, kSideMargin, 0);
            lv_obj_set_style_pad_bottom(bottom_bar_, kBottomPad, 0);
            lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_scroll_dir(bottom_bar_, LV_DIR_VER);
            if (chat_message_label_ != nullptr) {
                lv_obj_set_width(chat_message_label_, width_ - 2 * kSideMargin);
                lv_obj_align(chat_message_label_, LV_ALIGN_TOP_MID, 0, 0);
            }
        }
        lv_obj_update_layout(lv_screen_active());
        if (emoji_box_ != nullptr) {
            const int top_bar_h = (top_bar_ != nullptr) ? lv_obj_get_height(top_bar_) : 0;
            const int band_h = text_font->line_height * kChatLines + pad + kBottomPad;
            const int free_top = top_bar_h + kTopPad;
            const int free_bottom = height_ - band_h;
            const int center_y = (free_top + free_bottom) / 2;
            constexpr int kEmojiBox = 64;
            lv_obj_set_size(emoji_box_, kEmojiBox, kEmojiBox);
            if (emoji_label_ != nullptr) {
                lv_obj_center(emoji_label_);
            }
            if (emoji_image_ != nullptr) {
                lv_obj_center(emoji_image_);
            }
            lv_obj_align(emoji_box_, LV_ALIGN_TOP_MID, 0, center_y - kEmojiBox / 2);
        }
        lv_obj_update_layout(lv_screen_active());
    }
};

class ZuoweiC3LcdMpBoard : public WifiBoard {
public:
    ZuoweiC3LcdMpBoard()
        : power_button_(POWER_BUTTON_GPIO, false, 3000),
          volume_up_button_(VOLUME_UP_BUTTON_GPIO, false, 3000),
          volume_down_button_(VOLUME_DOWN_BUTTON_GPIO, false, 3000) {
        InitializePowerHold();
        InitializePower();
        InitializeSpi();
        InitializeDisplay();
        InitializeButtons();
        GetBacklight()->RestoreBrightness();
        auto* codec = static_cast<Vb6824AudioCodec*>(GetAudioCodec());
        codec->OnWakeUp([this](std::string word) {
            Application::GetInstance().WakeWordInvoke(word);
        });
    }

    AudioCodec* GetAudioCodec() override {
        static Vb6824AudioCodec audio_codec(AUDIO_CODEC_UART_TX_PIN, AUDIO_CODEC_UART_RX_PIN);
        return &audio_codec;
    }

    Display* GetDisplay() override { return display_; }

    Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_GPIO, DISPLAY_BACKLIGHT_OUTPUT_INVERT, 25000);
        return &backlight;
    }

    bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        if (power_ == nullptr) {
            return false;
        }
        level = power_->level();
        charging = power_->charging();
        discharging = !charging;
        return true;
    }

private:
    static void InitializePowerHold() {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << POWER_HOLD_GPIO;
        io.mode = GPIO_MODE_OUTPUT;
        io.pull_up_en = GPIO_PULLUP_ENABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io));
        ESP_ERROR_CHECK(gpio_set_level(POWER_HOLD_GPIO, 1));
    }

    void InitializePower() { power_ = new ZuoweiPowerMonitor(); }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_GPIO;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SCLK_GPIO;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_GPIO;
        io_config.dc_gpio_num = DISPLAY_DC_GPIO;
        io_config.spi_mode = 3;  // 出厂初始化传入 3
        io_config.pclk_hz = 60 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &panel_io));

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_GPIO;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
        panel_io_ = panel_io;
        panel_ = panel;
        display_ = new ZuoweiLcdDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                        DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                        DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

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
        if (display_ != nullptr) {
            display_->ShowVolumeHint(volume);
        }
        ESP_LOGI(TAG, "volume -> %d", volume);
    }

    bool VolumeActionSuppressed() const {
        return combo_latched_ || esp_timer_get_time() < suppress_volume_until_us_;
    }

    void OnVolumePress(bool is_up) {
        auto& self_down = is_up ? vol_up_down_ : vol_down_down_;
        auto& other_down = is_up ? vol_down_down_ : vol_up_down_;
        self_down = true;
        ESP_LOGI(TAG, "volume %s press (up=%d down=%d)", is_up ? "+" : "-", (int)vol_up_down_,
                 (int)vol_down_down_);
        if (vol_up_down_ && vol_down_down_ && !combo_latched_) {
            combo_latched_ = true;
            suppress_volume_until_us_ = esp_timer_get_time() + 800000;
            auto& app = Application::GetInstance();
            const bool enable = app.GetAecMode() == kAecOff;
            app.SetAecMode(enable ? kAecOnServerSide : kAecOff);
            ESP_LOGI(TAG, "volume combo -> realtime/aec %s", enable ? "on" : "off");
        }
        (void)other_down;
    }

    void OnVolumeRelease(bool is_up) {
        auto& self_down = is_up ? vol_up_down_ : vol_down_down_;
        self_down = false;
        ESP_LOGI(TAG, "volume %s release", is_up ? "+" : "-");
        if (!vol_up_down_ && !vol_down_down_ && combo_latched_) {
            suppress_volume_until_us_ = esp_timer_get_time() + 800000;
            combo_latched_ = false;
        }
    }

    void InitializeButtons() {
        // 对讲机测试模式：按住 GPIO9 手动监听，松开结束本轮并等待回答。
        power_button_.OnPressDown([this]() {
            auto& app = Application::GetInstance();
            auto state = app.GetDeviceState();
            if (state == kDeviceStateIdle || state == kDeviceStateSpeaking) {
                ptt_active_ = true;
                ESP_LOGI(TAG, "ptt down -> StartListening (state=%d)", (int)state);
                app.StartListening();
            }
        });
        power_button_.OnPressUp([this]() {
            if (!ptt_active_) {
                return;
            }
            ptt_active_ = false;
            ESP_LOGI(TAG, "ptt up -> StopListening");
            Application::GetInstance().StopListening();
        });
        power_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
            }
        });
        volume_up_button_.OnPressDown([this]() { OnVolumePress(true); });
        volume_up_button_.OnPressUp([this]() { OnVolumeRelease(true); });
        volume_down_button_.OnPressDown([this]() { OnVolumePress(false); });
        volume_down_button_.OnPressUp([this]() { OnVolumeRelease(false); });
        volume_up_button_.OnClick([this]() {
            if (!VolumeActionSuppressed()) {
                AdjustVolume(VOLUME_STEP);
            }
        });
        volume_up_button_.OnLongPress([this]() {
            if (VolumeActionSuppressed()) {
                return;
            }
            auto* codec = GetAudioCodec();
            if (codec != nullptr) {
                codec->SetOutputVolume(100);
                if (display_ != nullptr) {
                    display_->ShowVolumeHint(100);
                }
                ESP_LOGI(TAG, "volume -> 100 (long press +)");
            }
        });
        volume_down_button_.OnClick([this]() {
            if (!VolumeActionSuppressed()) {
                AdjustVolume(-VOLUME_STEP);
            }
        });
        volume_down_button_.OnLongPress([this]() {
            if (VolumeActionSuppressed()) {
                return;
            }
            auto* codec = GetAudioCodec();
            if (codec != nullptr) {
                codec->SetOutputVolume(0);
                if (display_ != nullptr) {
                    display_->ShowVolumeHint(0);
                }
                ESP_LOGI(TAG, "volume -> 0 (long press -)");
            }
        });
    }

    Button power_button_;
    Button volume_up_button_;
    Button volume_down_button_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    ZuoweiLcdDisplay* display_ = nullptr;
    ZuoweiPowerMonitor* power_ = nullptr;
    bool vol_up_down_ = false;
    bool vol_down_down_ = false;
    bool combo_latched_ = false;
    bool ptt_active_ = false;
    int64_t suppress_volume_until_us_ = 0;
};

DECLARE_BOARD(ZuoweiC3LcdMpBoard);
