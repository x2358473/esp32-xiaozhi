#ifndef _ZUOWEI_POWER_H_
#define _ZUOWEI_POWER_H_

#include <cstdint>

#include <driver/gpio.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "config.h"

// 出厂固件 PowerManager 的等价采样：
//   ADC1 channel 4（GPIO4），12 dB / 12 bit，曲线拟合校准；
//   GPIO21 高电平表示充电中；3 点滑动平均，每个采样周期更新一次；
//   voltage_min / voltage_max 默认 557 / 680 mV，六段插值即近似线性映射到 0..100。
class ZuoweiPowerMonitor {
public:
    ZuoweiPowerMonitor() {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << BATTERY_CHARGE_DETECT_GPIO;
        io.mode = GPIO_MODE_INPUT;
        io.pull_up_en = GPIO_PULLUP_DISABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io));

        adc_oneshot_unit_init_cfg_t unit_cfg = {};
        unit_cfg.unit_id = ADC_UNIT_1;
        // clk_src 留 0：IDF 6.1 下由驱动选择默认时钟源。
        unit_cfg.ulp_mode = ADC_ULP_MODE_DISABLE;
        if (adc_oneshot_new_unit(&unit_cfg, &adc_) != ESP_OK) {
            ESP_LOGW(TAG, "ADC unit init failed; battery gauge disabled");
            return;
        }
        adc_oneshot_chan_cfg_t chan_cfg = {};
        chan_cfg.atten = ADC_ATTEN_DB_12;
        chan_cfg.bitwidth = ADC_BITWIDTH_12;
        if (adc_oneshot_config_channel(adc_, BATTERY_ADC_CHANNEL, &chan_cfg) != ESP_OK) {
            ESP_LOGW(TAG, "ADC channel init failed");
            adc_oneshot_del_unit(adc_);
            adc_ = nullptr;
            return;
        }
        adc_cali_curve_fitting_config_t cali_cfg = {};
        cali_cfg.unit_id = ADC_UNIT_1;
        cali_cfg.chan = BATTERY_ADC_CHANNEL;
        cali_cfg.atten = ADC_ATTEN_DB_12;
        cali_cfg.bitwidth = ADC_BITWIDTH_12;
        has_cali_ = adc_cali_create_scheme_curve_fitting(&cali_cfg, &cali_) == ESP_OK;

        charging_ = gpio_get_level(BATTERY_CHARGE_DETECT_GPIO) == 1;
        esp_timer_create_args_t args = {};
        args.callback = &ZuoweiPowerMonitor::OnTimer;
        args.arg = this;
        args.name = "zuowei_power";
        ESP_ERROR_CHECK(esp_timer_create(&args, &timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(timer_, 1000000));
        ESP_LOGI(TAG, "power monitor ready, cali=%d initial_charge=%d", (int)has_cali_,
                 (int)charging_);
    }

    ~ZuoweiPowerMonitor() {
        if (timer_ != nullptr) {
            esp_timer_stop(timer_);
            esp_timer_delete(timer_);
        }
        if (cali_ != nullptr) {
            adc_cali_delete_scheme_curve_fitting(cali_);
        }
        if (adc_ != nullptr) {
            adc_oneshot_del_unit(adc_);
        }
    }

    int level() const { return level_; }
    bool charging() const { return charging_; }

private:
    static void OnTimer(void* arg) { static_cast<ZuoweiPowerMonitor*>(arg)->Sample(); }

    void Sample() {
        charging_ = gpio_get_level(BATTERY_CHARGE_DETECT_GPIO) == 1;
        if (adc_ == nullptr) {
            return;
        }
        int raw = 0;
        if (adc_oneshot_read(adc_, BATTERY_ADC_CHANNEL, &raw) != ESP_OK) {
            return;
        }
        int mv = raw;
        if (has_cali_) {
            int calibrated = 0;
            if (adc_cali_raw_to_voltage(cali_, raw, &calibrated) == ESP_OK) {
                mv = calibrated;
            }
        }
        samples_[sample_index_] = static_cast<uint16_t>(mv);
        sample_index_ = (sample_index_ + 1) % kWindow;
        if (sample_count_ < kWindow) {
            ++sample_count_;
        }
        int sum = 0;
        for (int i = 0; i < sample_count_; ++i) {
            sum += samples_[i];
        }
        const int average = sum / sample_count_;
        if (average <= BATTERY_MV_MIN) {
            level_ = 0;
        } else if (average >= BATTERY_MV_MAX) {
            level_ = 100;
        } else {
            level_ = (average - BATTERY_MV_MIN) * 100 / (BATTERY_MV_MAX - BATTERY_MV_MIN);
        }
        if (++ticks_ <= 3 || ticks_ % 60 == 0) {
            ESP_LOGI(TAG, "battery %d%% (%d mV avg, raw %d), charging=%d", level_, average, raw,
                     (int)charging_);
        }
    }

    static constexpr int kWindow = 3;
    adc_oneshot_unit_handle_t adc_ = nullptr;
    adc_cali_handle_t cali_ = nullptr;
    bool has_cali_ = false;
    esp_timer_handle_t timer_ = nullptr;
    uint16_t samples_[kWindow] = {};
    int sample_count_ = 0;
    int sample_index_ = 0;
    int ticks_ = 0;
    int level_ = 100;
    bool charging_ = false;
};

#endif  // _ZUOWEI_POWER_H_
