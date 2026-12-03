#include "dual_network_board.h"
#include "wifi_board.h"
#include "codecs/box_audio_codec.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "settings.h"

#include <cJSON.h>
#include <driver/i2c_master.h>
#include <driver/gpio.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cctype>
#include <memory>
#include <string>

#define TAG "gezipai"
#define BATTERY_ADC_CHANNEL ADC_CHANNEL_2
#define BATTERY_ADC_ATTEN ADC_ATTEN_DB_12
#define BATTERY_READ_INTERVAL_MS (10 * 1000)  // 10 秒

class GezipaiBoard : public DualNetworkBoard {
private:
    Button boot_button_;
    Button boot_button_2_;
    Button volume_up_button_;
    Button volume_down_button_;

    i2c_master_bus_handle_t codec_i2c_bus_ = nullptr;

    adc_oneshot_unit_handle_t adc1_handle_ = nullptr;
    adc_cali_handle_t adc1_cali_handle_ = nullptr;
    bool adc_calibrated_ = false;

    // 在线故事播放：查询服务端拿音频地址，再交给 Application 的 notify 管线
    void InitializeStoryTools();
    void StartStoryQuery(const std::string& keyword);
    static void StoryQueryTask(void* arg);

    esp_timer_handle_t battery_timer_ = nullptr;
    int last_battery_voltage_ = 0;
    int last_battery_percentage_ = -1;
    int last_adc_raw_ = 0;
    int last_chrg_level_ = -1;
    int last_done_level_ = -1;

    // 1 秒节拍：LED 翻转 + CHRG/DONE 边沿检测；每 10 拍读一次电池
    static void BatteryTimerCallback(void* arg) {
        auto* board = static_cast<GezipaiBoard*>(arg);
        static uint8_t tick = 0;
        tick++;

        int chrg = gpio_get_level(CHARGING_GPIO);
        int done = gpio_get_level(DONE_GPIO);
        if (chrg != board->last_chrg_level_ || done != board->last_done_level_) {
            ESP_LOGI(TAG, "[CHG] CHRG(IO%d)=%d DONE(IO%d)=%d (电平变化)",
                     static_cast<int>(CHARGING_GPIO), chrg,
                     static_cast<int>(DONE_GPIO), done);
            board->last_chrg_level_ = chrg;
            board->last_done_level_ = done;
        }

        if (tick >= BATTERY_READ_INTERVAL_MS / 1000) {
            board->UpdateBatteryStatus();
            tick = 0;
        }

        gpio_set_level(BUILTIN_LED_GPIO, tick % 2);
    }

    int ReadBatteryVoltage() {
        int adc_raw = 0;
        long long sum = 0;
        int voltage = 0;
        for (int i = 0; i < 10; i++) {
            ESP_ERROR_CHECK(adc_oneshot_read(adc1_handle_, BATTERY_ADC_CHANNEL, &adc_raw));
            sum += adc_raw;
        }
        adc_raw = sum / 10;
        last_adc_raw_ = adc_raw;

        if (adc_calibrated_) {
            ESP_ERROR_CHECK(adc_cali_raw_to_voltage(adc1_cali_handle_, adc_raw, &voltage));
        }
        // 模块内部分压，实测系数为 3
        return voltage * 3;
    }

    int CalculateBatteryPercentage(int voltage) {
        if (!adc_calibrated_ || voltage <= 0) {
            return -1;
        }
        const int min_voltage = 3300;
        const int max_voltage = 4200;
        if (voltage < min_voltage) {
            return 0;
        } else if (voltage > max_voltage) {
            return 100;
        }
        return (voltage - min_voltage) * 100 / (max_voltage - min_voltage);
    }

    void UpdateBatteryStatus() {
        last_battery_voltage_ = ReadBatteryVoltage();
        last_battery_percentage_ = CalculateBatteryPercentage(last_battery_voltage_);

        if (!adc_calibrated_) {
            ESP_LOGW(TAG, "电池ADC未校准，读数为估算值");
        }
        ESP_LOGD(TAG, "电池 raw=%d %dmV %d%% | CHRG(IO%d)=%d DONE(IO%d)=%d | 耳机(IO%d)=%d",
                 last_adc_raw_, last_battery_voltage_, last_battery_percentage_,
                 static_cast<int>(CHARGING_GPIO), gpio_get_level(CHARGING_GPIO),
                 static_cast<int>(DONE_GPIO), gpio_get_level(DONE_GPIO),
                 static_cast<int>(EARPHONE_CK_PIN), gpio_get_level(EARPHONE_CK_PIN));
    }

    void InitializeCodecI2c() {
        i2c_master_bus_config_t cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&cfg, &codec_i2c_bus_));
    }

    void InitializeBatteryAdc() {
        adc_oneshot_unit_init_cfg_t init_cfg = {
            .unit_id = ADC_UNIT_1,
        };
        ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_cfg, &adc1_handle_));

        adc_oneshot_chan_cfg_t chan_cfg = {
            .atten = BATTERY_ADC_ATTEN,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle_, BATTERY_ADC_CHANNEL, &chan_cfg));

        adc_cali_handle_t handle = nullptr;
        esp_err_t ret = ESP_FAIL;
        adc_calibrated_ = false;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_curve_fitting_config_t curve_cfg = {
            .unit_id = ADC_UNIT_1,
            .chan = BATTERY_ADC_CHANNEL,
            .atten = BATTERY_ADC_ATTEN,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        ret = adc_cali_create_scheme_curve_fitting(&curve_cfg, &handle);
        if (ret == ESP_OK) {
            adc_calibrated_ = true;
        }
#endif

#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        if (!adc_calibrated_) {
            adc_cali_line_fitting_config_t line_cfg = {
                .unit_id = ADC_UNIT_1,
                .atten = BATTERY_ADC_ATTEN,
                .bitwidth = ADC_BITWIDTH_DEFAULT,
            };
            ret = adc_cali_create_scheme_line_fitting(&line_cfg, &handle);
            if (ret == ESP_OK) {
                adc_calibrated_ = true;
            }
        }
#endif

        adc1_cali_handle_ = handle;
        if (adc_calibrated_) {
            ESP_LOGI(TAG, "ADC校准成功");
        } else {
            ESP_LOGW(TAG, "ADC校准失败，电量精度下降");
        }
    }

    void InitializeTimer() {
        esp_timer_create_args_t args = {
            .callback = &BatteryTimerCallback,
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "battery_timer",
            .skip_unhandled_events = false,
        };
        ESP_ERROR_CHECK(esp_timer_create(&args, &battery_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(battery_timer_, 1000 * 1000));
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            ESP_LOGI(TAG, "[KEY] BOOT click");
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigModeIfWifi();
                return;
            }
            app.ToggleChatState();
        });

        boot_button_.OnLongPress([this]() {
            ESP_LOGI(TAG, "[KEY] BOOT long press -> wifi config");
            EnterWifiConfigModeIfWifi();
        });

        // IO2 / IO18 为预留焊盘，实体键不存在；Button 对 GPIO_NUM_NC 有内建保护
        boot_button_2_.OnClick([this]() {
            ESP_LOGI(TAG, "[KEY] BOOT2 click");
            Application::GetInstance().ToggleChatState();
        });

        volume_up_button_.OnClick([this]() {
            ESP_LOGI(TAG, "[KEY] VOL+ click");
            auto codec = GetAudioCodec();
            if (codec == nullptr) {
                return;
            }
            int volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
        });

        volume_up_button_.OnLongPress([this]() {
            ESP_LOGI(TAG, "[KEY] VOL+ long press");
            auto codec = GetAudioCodec();
            if (codec != nullptr) {
                codec->SetOutputVolume(100);
            }
        });

        volume_down_button_.OnClick([this]() {
            ESP_LOGI(TAG, "[KEY] VOL- click");
            auto codec = GetAudioCodec();
            if (codec == nullptr) {
                return;
            }
            int volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
        });

        volume_down_button_.OnLongPress([this]() {
            ESP_LOGI(TAG, "[KEY] VOL- long press");
            auto codec = GetAudioCodec();
            if (codec != nullptr) {
                codec->SetOutputVolume(0);
            }
        });
    }

    void EnterWifiConfigModeIfWifi() {
        if (GetNetworkType() == NetworkType::WIFI) {
            auto& wifi_board = static_cast<WifiBoard&>(GetCurrentBoard());
            wifi_board.EnterWifiConfigMode();
        } else {
            ESP_LOGW(TAG, "当前为 4G 网络，跳过 WiFi 配网");
        }
    }

public:
    GezipaiBoard()
        : DualNetworkBoard(Module_4G_TX_PIN, Module_4G_RX_PIN, Module_4G_DTR_PIN, 0),
          boot_button_(BOOT_BUTTON_GPIO),
          boot_button_2_(BOOT_BUTTON_2_GPIO),
          volume_up_button_(VOLUME_UP_BUTTON_GPIO),
          volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        ESP_LOGI(TAG, "Initializing Gezipai Board");

        // 本板无屏，Board::GetDisplay() 返回 NoDisplay。v2.6.0 的
        // Assets::LvglStrategy::Apply 会在 lv_is_initialized() 为假时跳过 UI 资源，
        // 因此无需提前 lv_init()（v2.5.2 的等价工作区补丁已不需要）。
        ESP_LOGI(TAG, "no display, UI assets will be skipped");

        // LED 与 4G 电源脚：板上无 4G 模块，IO17 保持低电平断电
        gpio_config_t out_cfg = {
            .pin_bit_mask = (1ULL << BUILTIN_LED_GPIO) | (1ULL << MODULE_4G_POWER_GPIO),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&out_cfg));
        gpio_set_level(MODULE_4G_POWER_GPIO, 0);
        gpio_set_level(BUILTIN_LED_GPIO, 0);

        // CHRG 为充电芯片开漏输出，需内部上拉；DONE 与 USB D-(IO19) 复用，不加上拉以免影响 USB
        gpio_config_t chrg_cfg = {
            .pin_bit_mask = 1ULL << CHARGING_GPIO,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&chrg_cfg));

        // 耳机插入检测（低有效）
        gpio_config_t earphone_cfg = {
            .pin_bit_mask = 1ULL << EARPHONE_CK_PIN,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&earphone_cfg));

        InitializeCodecI2c();
        InitializeButtons();
        InitializeBatteryAdc();

#ifdef CONFIG_USE_DEVICE_AEC
        ESP_LOGI(TAG, "[SELFTEST] device AEC = ON");
#else
        ESP_LOGW(TAG, "[SELFTEST] device AEC = OFF (语音打断会退化)");
#endif
#ifdef CONFIG_USE_AFE_WAKE_WORD
        ESP_LOGI(TAG, "[SELFTEST] wake word = AFE");
#elif defined(CONFIG_USE_CUSTOM_WAKE_WORD)
        ESP_LOGI(TAG, "[SELFTEST] wake word = custom");
#else
        ESP_LOGW(TAG, "[SELFTEST] wake word = disabled");
#endif
        ESP_LOGI(TAG, "[SELFTEST] 4G power(IO%d)=%d, adc calibrated=%d",
                 static_cast<int>(MODULE_4G_POWER_GPIO), gpio_get_level(MODULE_4G_POWER_GPIO),
                 static_cast<int>(adc_calibrated_));

        UpdateBatteryStatus();
        InitializeTimer();
        InitializeStoryTools();
    }

    ~GezipaiBoard() override {
        if (battery_timer_ != nullptr) {
            esp_timer_stop(battery_timer_);
            esp_timer_delete(battery_timer_);
        }
        if (adc1_handle_ != nullptr) {
            adc_oneshot_del_unit(adc1_handle_);
        }
        if (adc_calibrated_ && adc1_cali_handle_ != nullptr) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
            adc_cali_delete_scheme_curve_fitting(adc1_cali_handle_);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
            adc_cali_delete_scheme_line_fitting(adc1_cali_handle_);
#endif
        }
    }

    // 无屏幕：沿用 Board::GetDisplay() 的 NoDisplay，不覆写
    // LED：沿用 Board::GetLed() 的 NoLed，不覆写

    virtual AudioCodec* GetAudioCodec() override {
        static BoxAudioCodec audio_codec(
            codec_i2c_bus_,
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN,
            AUDIO_CODEC_ES8311_ADDR,
            AUDIO_CODEC_ES7210_ADDR,
            true);
        return &audio_codec;
    }

    // CHRG 低电平表示充电中；DONE 与 USB D- 复用，插 USB 时不可信，不参与判断
    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        level = last_battery_percentage_;
        charging = (gpio_get_level(CHARGING_GPIO) == 0);
        discharging = !charging;
        return true;
    }
};

namespace {

// 优先读 NVS（self.story.setup 写入），没有则用 config.h 的编译期默认值
std::string StorySetting(const char* key, const char* fallback) {
    Settings settings("story", false);
    auto value = settings.GetString(key, "");
    if (value.empty()) {
        return std::string(fallback);
    }
    return value;
}

std::string UrlEncode(const std::string& text) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char c : text) {
        if (std::isalnum(static_cast<int>(c)) != 0 || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

}  // namespace

void GezipaiBoard::InitializeStoryTools() {
    auto& mcp_server = McpServer::GetInstance();

    mcp_server.AddTool(
        "self.story.play",
        "在线讲故事或放音乐。用户想听故事、儿歌、音乐时调用；keyword 传故事名或关键词，例如 盘古开天、"
        "恐龙、睡前、西游记第十集。不要传文件名。",
        PropertyList({Property("keyword", kPropertyTypeString)}),
        [this](const PropertyList& properties) -> ReturnValue {
            auto keyword = properties["keyword"].value<std::string>();
            StartStoryQuery(keyword);
            return true;
        });

    mcp_server.AddTool("self.story.stop", "停止当前正在播放的故事或音乐。", PropertyList(),
                       [](const PropertyList&) -> ReturnValue {
                           Application::GetInstance().Schedule([]() {
                               Application::GetInstance().StopMediaPlayback();
                           });
                           return true;
                       });

    mcp_server.AddTool(
        "self.story.setup", "配置在线故事服务的地址和访问 key。仅当用户明确要求配置故事服务时调用。",
        PropertyList({Property("base_url", kPropertyTypeString),
                      Property("api_key", kPropertyTypeString)}),
        [](const PropertyList& properties) -> ReturnValue {
            Settings settings("story", true);
            settings.SetString("base", properties["base_url"].value<std::string>());
            settings.SetString("key", properties["api_key"].value<std::string>());
            ESP_LOGI(TAG, "故事服务配置已更新");
            return true;
        });
}

void GezipaiBoard::StartStoryQuery(const std::string& keyword) {
    auto* context = new std::string(keyword);
    if (xTaskCreate(StoryQueryTask, "story_query", 6144, context, 3, nullptr) != pdPASS) {
        delete context;
        ESP_LOGE(TAG, "创建故事查询任务失败");
    }
}

void GezipaiBoard::StoryQueryTask(void* arg) {
    std::unique_ptr<std::string> keyword(static_cast<std::string*>(arg));
    std::string stream_url;

    do {
        auto base = StorySetting("base", STORY_SERVICE_BASE);
        auto key = StorySetting("key", STORY_API_KEY);
        if (base.empty()) {
            ESP_LOGE(TAG, "未配置故事服务地址，请调用 self.story.setup");
            break;
        }
        if (key.empty()) {
            ESP_LOGE(TAG, "未配置故事服务 key，请调用 self.story.setup");
            break;
        }

        auto network = Board::GetInstance().GetNetwork();
        if (network == nullptr) {
            ESP_LOGE(TAG, "网络未就绪");
            break;
        }

        std::string url = base + "/v1/pick?q=" + UrlEncode(*keyword) + "&key=" + UrlEncode(key);
        auto http = network->CreateHttp(10);
        if (http == nullptr) {
            ESP_LOGE(TAG, "创建 HTTP 客户端失败");
            break;
        }

        http->SetHeader("Accept", "application/json");
        if (!http->Open("GET", url)) {
            ESP_LOGE(TAG, "请求故事服务失败: %s", url.c_str());
            http->Close();
            break;
        }
        auto body = http->ReadAll();
        http->Close();

        cJSON* root = cJSON_Parse(body.c_str());
        if (root == nullptr) {
            ESP_LOGE(TAG, "解析响应失败: %s", body.substr(0, 80).c_str());
            break;
        }
        auto* item = cJSON_GetObjectItem(root, "url");
        if (cJSON_IsString(item) && item->valuestring != nullptr) {
            stream_url = item->valuestring;
        }
        cJSON_Delete(root);
    } while (false);

    if (stream_url.empty()) {
        vTaskDelete(nullptr);
        return;
    }

    ESP_LOGI(TAG, "故事地址: %s", stream_url.c_str());

    // 工具调用时设备还在播 "好的"，必须等回到 Idle 才能起播（最长等 15 秒）
    auto& app = Application::GetInstance();
    for (int i = 0; i < 75; ++i) {
        if (app.GetDeviceState() == kDeviceStateIdle) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    std::string captured = stream_url;
    app.Schedule([captured]() {
        if (!Application::GetInstance().PlayMediaUrl(captured)) {
            ESP_LOGW(TAG, "故事起播失败（设备忙或状态不符）");
        }
    });

    vTaskDelete(nullptr);
}

DECLARE_BOARD(GezipaiBoard);
