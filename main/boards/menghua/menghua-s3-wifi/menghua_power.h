#ifndef _MENGHUA_POWER_H_
#define _MENGHUA_POWER_H_

#include <cstdint>

#include <driver/gpio.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_err.h>
#include <esp_log.h>
#include <esp_timer.h>
// 原厂固件 PowerManager 的等价实现（引脚/曲线/刷新节奏全部取自反汇编，
// 证据与地址见 REVERSE-ENGINEERING.md §18）。
//
// 原厂行为（0x4202813C 构造、0x420280E0 CheckBattery、0x42027E6C ReadBatteryAd）：
//   * ADC2 / 通道 0（GPIO11）一次性采样，12 dB 衰减、12 bit，曲线拟合校准
//   * 3 个样本滑动平均（+0x44 = 3），1 s 一次定时器
//   * 充电检测 = gpio_get_level(GPIO12)，高电平为充电中
//   * 百分比不是线性映射，而是 6 点表：(1950,0) (2030,20) (2110,40) (2190,60)
//     (2270,80) (2350,100)，单位是 adc_cali_raw_to_voltage() 输出的引脚 mV
//   * 构造函数里存下的 690 / 541（本文件 old 注释里的 vmax/vmin）只在
//     «电压低于 541 判 0%» 这一条分支里出现，正常电池电压落在表内，走不到；
//     真正决定百分比的是上面那张表。
class MenghuaPowerMonitor {
public:
    MenghuaPowerMonitor(gpio_num_t charging_pin, adc_unit_t unit, adc_channel_t channel);
    ~MenghuaPowerMonitor();

    // 最近一次换算结果：0..100
    int level() const { return level_; }
    // 原厂语义：GPIO 高电平 = 正在充电
    bool charging() const { return charging_; }
    // 引脚电压（mV），实机标定时看这个
    int pin_millivolts() const { return pin_millivolts_; }
    // 最近一次原始码值：没有串口时靠屏幕标定要用
    int last_raw() const { return last_raw_; }

private:
    static constexpr const char* kTag = "MenghuaPower";
    // 原厂那张 6 点表（@0x3c5b64e8）**从来没被用过**：PowerManager 构造在 0x420281CA
    // 那条 bnez 恒成立、直接 retw，ADC/校准/定时器全是死代码（见 §18.6），所以原厂电量恒为
    // 构造函数里写死的 100。分压比因此也无从得知，只能用两个可标定锚点做线性映射：
    //   BATTERY_MV_EMPTY / BATTERY_MV_FULL（config.h），标定后把 BATTERY_LEVEL_CALIBRATED 置 1。
    static constexpr int kWindow = 3;            // 原厂 +0x44 = 3
    static constexpr int kLogEverySamples = 60;  // 原厂 +0x40 = 60，60 s 打一条日志

    gpio_num_t charging_pin_;
    adc_unit_t unit_;
    adc_channel_t channel_;
    adc_oneshot_unit_handle_t adc_handle_ = nullptr;
    adc_cali_handle_t cali_handle_ = nullptr;
    bool has_cali_ = false;
    bool unit_ready_ = false;
    esp_timer_handle_t timer_ = nullptr;

    uint16_t samples_[kWindow] = {};
    int sample_count_ = 0;
    int sample_index_ = 0;
    int sample_ticks_ = 0;
    int level_ = 100;
    int pin_millivolts_ = 0;
    int last_raw_ = 0;
    bool charging_ = false;

    static void TimerCallback(void* arg);
    void Sample();
    int MapToPercent(int mv) const;

    // 原厂语义是「高电平 = 充电中」（0x420280E0 首条指令），这里留一个开关，
    // 实机插拔一次若发现极性相反，把 config.h 的 BATTERY_CHARGING_ACTIVE_LOW 改成 1。
    bool ReadChargingPin() const {
        bool high = gpio_get_level(charging_pin_) == 1;
        return BATTERY_CHARGING_ACTIVE_LOW ? !high : high;
    }
};

inline MenghuaPowerMonitor::MenghuaPowerMonitor(gpio_num_t charging_pin, adc_unit_t unit,
                                                adc_channel_t channel)
    : charging_pin_(charging_pin), unit_(unit), channel_(channel) {
    if (charging_pin_ != GPIO_NUM_NC) {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << charging_pin_;
        io.mode = GPIO_MODE_INPUT;
        io.pull_up_en = GPIO_PULLUP_DISABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io));
        charging_ = ReadChargingPin();
    }

    adc_oneshot_unit_init_cfg_t unit_cfg = {};
    unit_cfg.unit_id = unit_;
    unit_cfg.clk_src = ADC_RTC_CLK_SRC_DEFAULT;
    unit_cfg.ulp_mode = ADC_ULP_MODE_DISABLE;
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &adc_handle_);
    if (err != ESP_OK) {
        // ADC2 在 ESP32/S2 上会和 Wi-Fi 抢资源；S3 上原厂就是拿 ADC2 用的，
        // 这里失败只降级成「没有电量」，不能拖垮启动。
        ESP_LOGW(kTag, "adc_oneshot_new_unit failed: %s", esp_err_to_name(err));
        adc_handle_ = nullptr;
        return;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {};
    chan_cfg.atten = ADC_ATTEN_DB_12;
    chan_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    err = adc_oneshot_config_channel(adc_handle_, channel_, &chan_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "adc_oneshot_config_channel failed: %s", esp_err_to_name(err));
        adc_oneshot_del_unit(adc_handle_);
        adc_handle_ = nullptr;
        return;
    }

    adc_cali_curve_fitting_config_t cali_cfg = {};
    cali_cfg.unit_id = unit_;
    cali_cfg.chan = channel_;
    cali_cfg.atten = ADC_ATTEN_DB_12;
    cali_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    err = adc_cali_create_scheme_curve_fitting(&cali_cfg, &cali_handle_);
    has_cali_ = (err == ESP_OK);
    if (!has_cali_) {
        ESP_LOGW(kTag, "adc_cali curve fitting unavailable (%s), mV 将退化为原始码值",
                 esp_err_to_name(err));
    }
    unit_ready_ = true;

    esp_timer_create_args_t timer_cfg = {};
    timer_cfg.callback = &MenghuaPowerMonitor::TimerCallback;
    timer_cfg.arg = this;
    timer_cfg.name = "menghua_power";
    ESP_ERROR_CHECK(esp_timer_create(&timer_cfg, &timer_));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer_, 1000000));
    ESP_LOGI(kTag, "monitor ready: unit=%d ch=%d cali=%d charge_gpio=%d", (int)unit_, (int)channel_,
             (int)has_cali_, (int)charging_pin_);
}

inline MenghuaPowerMonitor::~MenghuaPowerMonitor() {
    if (timer_ != nullptr) {
        esp_timer_stop(timer_);
        esp_timer_delete(timer_);
        timer_ = nullptr;
    }
    if (cali_handle_ != nullptr) {
        adc_cali_delete_scheme_curve_fitting(cali_handle_);
        cali_handle_ = nullptr;
    }
    if (adc_handle_ != nullptr) {
        adc_oneshot_del_unit(adc_handle_);
        adc_handle_ = nullptr;
    }
}

inline void MenghuaPowerMonitor::TimerCallback(void* arg) {
    static_cast<MenghuaPowerMonitor*>(arg)->Sample();
}

inline void MenghuaPowerMonitor::Sample() {
    if (!unit_ready_) {
        return;
    }
    int raw = 0;
    if (adc_oneshot_read(adc_handle_, channel_, &raw) != ESP_OK) {
        // ADC 读失败（ADC2 与 Wi-Fi 抢资源等）会一直保持上一次的值，先留个痕迹
        if (sample_ticks_ < 6) {
            ESP_LOGW(kTag, "adc_oneshot_read failed");
        }
        return;
    }
    int mv = raw;
    if (has_cali_) {
        int calibrated = 0;
        if (adc_cali_raw_to_voltage(cali_handle_, raw, &calibrated) == ESP_OK) {
            mv = calibrated;
        }
    }

    samples_[sample_index_] = static_cast<uint16_t>(mv);
    sample_index_ = (sample_index_ + 1) % kWindow;
    last_raw_ = raw;
    if (sample_count_ < kWindow) {
        sample_count_++;
    }

    int sum = 0;
    for (int i = 0; i < sample_count_; i++) {
        sum += samples_[i];
    }
    pin_millivolts_ = sum / sample_count_;
    level_ = MapToPercent(pin_millivolts_);
    if (charging_pin_ != GPIO_NUM_NC) {
        charging_ = ReadChargingPin();
    }

    // 60 s 一条，既是健康检查也是实机标定原始数据（换算百分比只靠 mV）。
    // 前 6 次（1 s 一次）密集打点：插拔电源时能直接看到跳变
    if (sample_ticks_ == 0) {
        ESP_LOGI(kTag, "first sample: %d mV (raw %d) -> %d%%, charging=%d", pin_millivolts_, raw,
                 level_, charging_);
    } else if (sample_ticks_ < 6) {
        ESP_LOGI(kTag, "sample[%d]: %d mV (raw %d), charging=%d", (int)sample_ticks_,
                 pin_millivolts_, raw, charging_);
    }
    if (++sample_ticks_ % kLogEverySamples == 0) {
        ESP_LOGI(kTag, "battery %d%%, %d mV (avg of %d, raw %d), charging=%d", level_,
                 pin_millivolts_, sample_count_, raw, charging_);
    }
}

inline int MenghuaPowerMonitor::MapToPercent(int mv) const {
    // 锂电静置电压 → 剩余电量（粗曲线），引脚 mV = 电池 mV / 6.08（推导见 config.h）。
    // 线性夹在两个锚点之间会把中段算歪（3.8 V 真实约 40%，线性会给 50%），所以用表 + 插值。
    struct Point {
        int mv;
        int pct;
    };
    static constexpr Point kCurve[] = {
        {562, 0},    // 3.40 V
        {579, 5},    // 3.52 V
        {595, 12},   // 3.62 V
        {612, 25},   // 3.72 V
        {628, 40},   // 3.82 V
        {645, 60},   // 3.92 V
        {661, 75},   // 4.02 V
        {694, 100},  // 4.22 V
    };
    constexpr int kN = static_cast<int>(sizeof(kCurve) / sizeof(kCurve[0]));
    if (mv <= kCurve[0].mv) {
        return 0;
    }
    if (mv >= kCurve[kN - 1].mv) {
        return 100;  // 插着 USB 时读数顶到 VBUS 5 V，落在这里，按满电显示
    }
    for (int i = 1; i < kN; i++) {
        if (mv < kCurve[i].mv) {
            const int mv0 = kCurve[i - 1].mv;
            const int mv1 = kCurve[i].mv;
            const int p0 = kCurve[i - 1].pct;
            const int p1 = kCurve[i].pct;
            return p0 + (mv - mv0) * (p1 - p0) / (mv1 - mv0);
        }
    }
    return 100;
}

#endif  // _MENGHUA_POWER_H_
