#ifndef _MENGHUA_MENU_H_
#define _MENGHUA_MENU_H_

#include <atomic>
#include <cstdio>

#include <esp_log.h>
#include <esp_timer.h>
#include <lvgl.h>

#include "application.h"
#include "backlight.h"
#include "board.h"
#include "config.h"
#include "display.h"
#include "lvgl_theme.h"
#include "settings.h"

// 白日梦话 S3 的板级设置菜单。
//
// 开关由板级组合键状态机调用 Toggle()（音量+ 与音量− 同时按住）。菜单内：
//   BOOT 单击   → 切到下一项
//   音量+ 单击  → 当前项加一档，长按跳到最大
//   音量− 单击  → 当前项减一档，长按跳到最小
//   组合键      → 退出；30 s 无操作或设备状态离开 idle 也会自动退出
//
// 四项全部写仓库里已有的存储键，靠现成机制生效，不改公共代码：
//   亮度      display/brightness    Backlight::RestoreBrightness() 开机读
//   息屏      wifi/sleep_dim_min    PowerSaveTimer::ApplySettings() 每秒轮询
//   自动关机  wifi/sleep_off_min    同上
//   AEC 默认  menghua/aec_default   板级构造里 SetAecMode()
//
// 界面参照用户给的草图：整屏一块圆角面板，四行文本，选中项外面套一个圆角选择框。
// dark 配色（黑底白字），因为白底会把保护膜的反光全照出来（REVERSE-ENGINEERING §18.8）。
class MenghuaMenu {
public:
    MenghuaMenu(Display* display, int width, int height)
        : display_(display), width_(width), height_(height) {
        esp_timer_create_args_t args = {};
        args.callback = &MenghuaMenu::TimerCallback;
        args.arg = this;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "menghua_menu";
        args.skip_unhandled_events = true;
        ESP_ERROR_CHECK(esp_timer_create(&args, &timer_));
    }

    ~MenghuaMenu() {
        Close();
        if (timer_ != nullptr) {
            esp_timer_delete(timer_);
            timer_ = nullptr;
        }
    }

    MenghuaMenu(const MenghuaMenu&) = delete;
    MenghuaMenu& operator=(const MenghuaMenu&) = delete;

    bool IsOpen() const { return open_.load(); }

    void Toggle() {
        if (IsOpen()) {
            Close();
        } else {
            Open();
        }
    }

    void Open() {
        if (display_ == nullptr || open_.load()) {
            return;
        }
        LoadValues();
        selected_ = 0;
        idle_ticks_ = 0;
        {
            DisplayLockGuard lock(display_);
            BuildUi();
        }
        open_.store(true);
        ESP_ERROR_CHECK(esp_timer_start_periodic(timer_, 1000000));
        ESP_LOGI(kTag, "menu opened: %d%% / %d min / %d min / aec=%d", brightness_, sleep_dim_min_,
                 sleep_off_min_, (int)aec_default_);
    }

    void Close() {
        if (!open_.exchange(false)) {
            return;
        }
        esp_timer_stop(timer_);
        if (display_ != nullptr) {
            DisplayLockGuard lock(display_);
            DestroyUi();
        }
        ESP_LOGI(kTag, "menu closed");
    }

    // BOOT 单击：下一项
    void NextItem() {
        if (!IsOpen()) {
            return;
        }
        selected_ = (selected_ + 1) % kItemCount;
        idle_ticks_ = 0;
        DisplayLockGuard lock(display_);
        RefreshUi();
    }

    // 音量 +/-：dir > 0 加、dir < 0 减；jump 时直接跳到端点（长按用）
    void Adjust(int dir, bool jump) {
        if (!IsOpen() || dir == 0) {
            return;
        }
        idle_ticks_ = 0;
        switch (selected_) {
            case kBrightness:
                brightness_ = jump ? (dir > 0 ? MENU_BRIGHTNESS_MAX : MENU_BRIGHTNESS_MIN)
                                   : ClampInt(brightness_ + dir * MENU_BRIGHTNESS_STEP,
                                              MENU_BRIGHTNESS_MIN, MENU_BRIGHTNESS_MAX);
                break;
            case kSleepDim:
                sleep_dim_min_ = jump ? (dir > 0 ? MENU_SLEEP_MAX : MENU_SLEEP_MIN)
                                      : ClampInt(sleep_dim_min_ + dir, MENU_SLEEP_MIN,
                                                 MENU_SLEEP_MAX);
                break;
            case kSleepOff:
                sleep_off_min_ = jump ? (dir > 0 ? MENU_SHUTDOWN_MAX : MENU_SHUTDOWN_MIN)
                                      : ClampInt(sleep_off_min_ + dir * MENU_SHUTDOWN_STEP,
                                                 MENU_SHUTDOWN_MIN, MENU_SHUTDOWN_MAX);
                break;
            case kAec:
                // 这一项只有两态，方向无意义
                aec_default_ = !aec_default_;
                break;
            default:
                return;
        }
        SaveAndApply(static_cast<Item>(selected_));
        DisplayLockGuard lock(display_);
        RefreshUi();
    }

private:
    static constexpr const char* kTag = "MenghuaMenu";

    enum Item {
        kBrightness = 0,
        kSleepDim,
        kSleepOff,
        kAec,
        kItemCount,
    };

    // 行几何：284x240 的整屏黑底上，四行行高 34，左侧留 22。
    static constexpr int kRowPadX = 22;
    static constexpr int kRowTop = 40;
    static constexpr int kRowHeight = 34;
    static constexpr int kSelBoxHeight = 30;

    static int ClampInt(int value, int lo, int hi) {
        if (value < lo) {
            return lo;
        }
        if (value > hi) {
            return hi;
        }
        return value;
    }

    void LoadValues() {
        // 亮度：Backlight::RestoreBrightness() 的默认值也是 75，这里保持一致，
        // 否则菜单显示的数字会和真正生效的亮度对不上。
        Settings display("display");
        brightness_ =
            ClampInt(display.GetInt("brightness", 75), MENU_BRIGHTNESS_MIN, MENU_BRIGHTNESS_MAX);

        // 息屏/关机：PowerSaveTimer 认的是分钟，0 表示关掉这一档。菜单范围里没有 0，
        // 所以超范围（比如板级默认 7200 s = 120 min 落在范围内，300 s = 5 min 也在）就地夹住。
        Settings wifi("wifi");
        int dim = wifi.GetInt("sleep_dim_min", POWER_SAVE_SLEEP_SECONDS / 60);
        if (dim <= 0) {
            dim = POWER_SAVE_SLEEP_SECONDS / 60;
        }
        sleep_dim_min_ = ClampInt(dim, MENU_SLEEP_MIN, MENU_SLEEP_MAX);
        int off = wifi.GetInt("sleep_off_min", POWER_SAVE_SHUTDOWN_SECONDS / 60);
        if (off <= 0) {
            off = POWER_SAVE_SHUTDOWN_SECONDS / 60;
        }
        sleep_off_min_ = ClampInt(off, MENU_SHUTDOWN_MIN, MENU_SHUTDOWN_MAX);

        // AEC 默认：没存过就沿用编译期默认（本板 CONFIG_USE_SERVER_AEC=y → 服务端 AEC）。
        Settings board(MENU_NVS_NAMESPACE);
        aec_default_ = board.GetBool(MENU_NVS_AEC_DEFAULT,
                                     Application::GetInstance().GetAecMode() != kAecOff);
    }

    void SaveAndApply(Item item) {
        switch (item) {
            case kBrightness: {
                Settings settings("display", true);
                settings.SetInt("brightness", brightness_);
                auto* backlight = Board::GetInstance().GetBacklight();
                if (backlight != nullptr) {
                    backlight->SetBrightness(static_cast<uint8_t>(brightness_));
                }
                break;
            }
            case kSleepDim: {
                // PowerSaveTimer::ApplySettings() 每秒读一次这个键，写完 1 s 内生效。
                Settings settings("wifi", true);
                settings.SetInt("sleep_dim_min", sleep_dim_min_);
                break;
            }
            case kSleepOff: {
                Settings settings("wifi", true);
                settings.SetInt("sleep_off_min", sleep_off_min_);
                break;
            }
            case kAec: {
                Settings settings(MENU_NVS_NAMESPACE, true);
                settings.SetBool(MENU_NVS_AEC_DEFAULT, aec_default_);
                // SetAecMode 内部自己 Schedule 到主任务并判空 protocol，可以从这里直接调。
                Application::GetInstance().SetAecMode(aec_default_ ? kAecOnServerSide : kAecOff);
                break;
            }
            default:
                break;
        }
    }

    void FormatRow(Item item, char* buf, size_t len) const {
        switch (item) {
            case kBrightness:
                snprintf(buf, len, "亮度设置：%d%%", brightness_);
                break;
            case kSleepDim:
                snprintf(buf, len, "息屏时间：%d分钟", sleep_dim_min_);
                break;
            case kSleepOff:
                snprintf(buf, len, "自动关机：%d分钟", sleep_off_min_);
                break;
            case kAec:
                snprintf(buf, len, "AEC 默认：%s", aec_default_ ? "开" : "关");
                break;
            default:
                buf[0] = '\0';
                break;
        }
    }

    // 以下三个函数都要求调用方已经持有 display 锁。
    void BuildUi() {
        LvglTheme* theme = LvglThemeManager::GetInstance().GetTheme("dark");
        const lv_font_t* font = (theme != nullptr && theme->text_font() != nullptr)
                                    ? theme->text_font()->font()
                                    : nullptr;

        panel_ = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(panel_);
        // 整屏一层黑底：把下面的表情/字幕完全盖住。**不画外框**——用户要的只有选中框，
        // 需求截图里那圈圆角是"屏幕"的示意，不是 UI 元素。
        lv_obj_set_size(panel_, width_, height_);
        lv_obj_set_pos(panel_, 0, 0);
        lv_obj_set_style_bg_color(panel_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(panel_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(panel_, 0, 0);
        lv_obj_set_style_radius(panel_, 0, 0);
        lv_obj_set_style_pad_all(panel_, 0, 0);
        lv_obj_remove_flag(panel_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(panel_, LV_OBJ_FLAG_CLICKABLE);

        // 选择框先建、文本后建，这样文字永远画在框上面。
        sel_box_ = lv_obj_create(panel_);
        lv_obj_remove_style_all(sel_box_);
        lv_obj_set_size(sel_box_, 120, kSelBoxHeight);
        lv_obj_set_style_bg_opa(sel_box_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(sel_box_, lv_color_white(), 0);
        lv_obj_set_style_border_width(sel_box_, 2, 0);
        lv_obj_set_style_radius(sel_box_, 10, 0);
        lv_obj_remove_flag(sel_box_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(sel_box_, LV_OBJ_FLAG_CLICKABLE);

        for (int i = 0; i < kItemCount; i++) {
            rows_[i] = lv_label_create(panel_);
            if (font != nullptr) {
                lv_obj_set_style_text_font(rows_[i], font, 0);
            }
            lv_obj_set_style_text_color(rows_[i], lv_color_white(), 0);
            lv_obj_align(rows_[i], LV_ALIGN_TOP_LEFT, kRowPadX, kRowTop + i * kRowHeight);
        }
        RefreshUi();
    }

    void RefreshUi() {
        if (panel_ == nullptr) {
            return;
        }
        char buf[48];
        for (int i = 0; i < kItemCount; i++) {
            if (rows_[i] == nullptr) {
                continue;
            }
            FormatRow(static_cast<Item>(i), buf, sizeof(buf));
            lv_label_set_text(rows_[i], buf);
        }
        // 文本变了宽度才准，所以先排一次版再量
        lv_obj_update_layout(panel_);
        if (sel_box_ != nullptr && rows_[selected_] != nullptr) {
            lv_obj_set_size(sel_box_, lv_obj_get_width(rows_[selected_]) + 16, kSelBoxHeight);
            lv_obj_align_to(sel_box_, rows_[selected_], LV_ALIGN_LEFT_MID, -8, 0);
        }
    }

    void DestroyUi() {
        if (panel_ != nullptr) {
            lv_obj_delete(panel_);
            panel_ = nullptr;
        }
        sel_box_ = nullptr;
        for (int i = 0; i < kItemCount; i++) {
            rows_[i] = nullptr;
        }
    }

    static void TimerCallback(void* arg) { static_cast<MenghuaMenu*>(arg)->OnTick(); }

    void OnTick() {
        if (!IsOpen()) {
            return;
        }
        // 服务端断线重连之类会把状态改走，那时候菜单已经没有意义了
        if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            ESP_LOGI(kTag, "left idle state, closing menu");
            Close();
            return;
        }
        if (++idle_ticks_ >= MENU_IDLE_CLOSE_SECONDS) {
            ESP_LOGI(kTag, "idle timeout, closing menu");
            Close();
        }
    }

    Display* display_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    std::atomic<bool> open_{false};
    esp_timer_handle_t timer_ = nullptr;

    lv_obj_t* panel_ = nullptr;
    lv_obj_t* sel_box_ = nullptr;
    lv_obj_t* rows_[kItemCount] = {};
    int selected_ = 0;
    int idle_ticks_ = 0;

    int brightness_ = 75;
    int sleep_dim_min_ = POWER_SAVE_SLEEP_SECONDS / 60;
    int sleep_off_min_ = POWER_SAVE_SHUTDOWN_SECONDS / 60;
    bool aec_default_ = true;
};

#endif  // _MENGHUA_MENU_H_
