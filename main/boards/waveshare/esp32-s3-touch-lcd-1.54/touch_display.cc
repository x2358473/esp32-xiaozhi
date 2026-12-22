#include "touch_display.h"

#include <esp_log.h>

#include "application.h"
#include "board.h"
#include "settings.h"

#define TAG "TouchDisplay"

namespace {
// 240x240 panel: a tap must stay well below the swipe threshold and be short.
constexpr int32_t kTapMaxDistance = 15;
constexpr uint32_t kTapMaxDurationMs = 700;
// Two taps this close together (in time and space) make one double tap, which is the
// only gesture that starts/interrupts the conversation.
constexpr uint32_t kDoubleTapMaxIntervalMs = 400;
constexpr int32_t kDoubleTapMaxDistance = 28;
constexpr int32_t kSwipeMinDistance = 40;

// The title was removed to make room for the auto power-off row: 6 top/bottom +
// 40 * 5 rows + 6 * 4 gaps = 236 px fits the 240px panel, so the panel never
// scrolls and a slightly dragging tap still reaches its widget.
constexpr int32_t kSettingRowHeight = 40;
constexpr int32_t kSettingPanelPadding = 6;
constexpr int32_t kSettingPanelGap = 6;
constexpr int32_t kSliderWidth = 110;
// The four-character "自动关机" caption needs the extra left margin.
constexpr int32_t kAutoPowerOffSliderWidth = 84;
constexpr int32_t kSliderHeight = 14;
constexpr int32_t kKnobSize = 22;
constexpr int32_t kSliderExtClickArea = 16;
constexpr int32_t kControlHitMargin = 12;
// Reserve only: the value label sizes itself from its text, this is the room the slider
// keeps free on the right so the knob never lands on top of the number.
constexpr int32_t kValueLabelWidth = 38;
constexpr int32_t kValueLabelGap = kValueLabelWidth + 14;
constexpr int32_t kButtonWidth = 70;
constexpr int32_t kButtonHeight = 38;
constexpr int32_t kButtonExtClickArea = 6;

constexpr int kSleepMaxMinutes = 30;
// Matches PowerSaveTimer's own default (60 s), so an unset key shows 1 minute.
constexpr int kSleepDefaultMinutes = 1;

constexpr uint32_t kAecOnColor = 0x2E86DE;
constexpr uint32_t kAecOffColor = 0x7F8C8D;

bool PointInObj(const lv_obj_t* obj, const lv_point_t& point, int32_t margin) {
    if (obj == nullptr) {
        return false;
    }
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    return point.x >= area.x1 - margin && point.x <= area.x2 + margin &&
           point.y >= area.y1 - margin && point.y <= area.y2 + margin;
}
}  // namespace

TouchLcdDisplay::TouchLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                                 int width, int height, int offset_x, int offset_y, bool mirror_x,
                                 bool mirror_y, bool swap_xy)
    : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y,
                    swap_xy) {
}

TouchLcdDisplay::~TouchLcdDisplay() = default;

void TouchLcdDisplay::SetupUI() {
    SpiLcdDisplay::SetupUI();

    DisplayLockGuard lock(this);
    lv_obj_t* screen = lv_screen_active();
    if (screen == nullptr || touch_events_registered_) {
        return;
    }

    // The chat UI scrolls; without this the vertical swipe would scroll instead of
    // reaching us as a gesture.
    lv_obj_set_scroll_dir(screen, LV_DIR_NONE);

    // Every touch is watched at indev level, so widgets on top of the chat labels
    // do not have to bubble anything to us.
    lv_indev_t* indev = lv_indev_get_next(nullptr);
    while (indev != nullptr) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_indev_add_event_cb(indev, IndevEventCb, LV_EVENT_PRESSED, this);
            lv_indev_add_event_cb(indev, IndevEventCb, LV_EVENT_RELEASED, this);
            lv_indev_add_event_cb(indev, IndevEventCb, LV_EVENT_SHORT_CLICKED, this);
            lv_indev_add_event_cb(indev, IndevEventCb, LV_EVENT_CLICKED, this);
        }
        indev = lv_indev_get_next(indev);
    }

    touch_events_registered_ = true;
}

void TouchLcdDisplay::SetScreenOff(bool off) {
    DisplayLockGuard lock(this);
    if (screen_off_ == off) {
        return;
    }
    screen_off_ = off;

    lv_timer_t* refresh_timer = display_ ? lv_display_get_refr_timer(display_) : nullptr;
    if (refresh_timer != nullptr) {
        if (off) {
            lv_timer_pause(refresh_timer);
        } else {
            lv_timer_resume(refresh_timer);
        }
    }

    esp_err_t err = esp_lcd_panel_disp_on_off(panel_, !off);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "Panel does not support disp_on_off; screen %s", off ? "off" : "on");
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "Panel %s failed: %s", off ? "off" : "on", esp_err_to_name(err));
    }

    if (!off) {
        LvglDisplay::UpdateStatusBar(true);
        lv_obj_t* screen = lv_screen_active();
        if (screen != nullptr) {
            lv_obj_invalidate(screen);
        }
    }
    ESP_LOGI(TAG, "Screen %s", off ? "off" : "on");
}

void TouchLcdDisplay::UpdateStatusBar(bool update_all) {
    if (!screen_off_) {
        LvglDisplay::UpdateStatusBar(update_all);
        return;
    }
    // The board uses GetBatteryLevel() to notice charging/unplugging while the
    // screen is off, so keep polling its side effect without touching LVGL.
    int level;
    bool charging;
    bool discharging;
    Board::GetInstance().GetBatteryLevel(level, charging, discharging);
}

void TouchLcdDisplay::IndevEventCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        return;
    }

    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lv_indev_get_point(indev, &self->press_point_);
        self->press_tick_ = lv_tick_get();
        self->press_on_control_ = self->IsPressOnControl(self->press_point_);
        self->swallow_click_ = false;
        self->slider_drag_active_ = false;
        // Any touch while the panel is dimmed has to bring it back first.
        if (self->wake_handler_) {
            self->wake_handler_();
        }
        return;
    }

    if (code == LV_EVENT_RELEASED) {
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        if (self->HandleIndevReleased(point)) {
            lv_indev_stop_processing(indev);
        }
        return;
    }

    // LVGL sends these after RELEASED. A swipe is not a tap on the control under
    // the finger, so stop them before they reach a button.
    if ((code == LV_EVENT_SHORT_CLICKED || code == LV_EVENT_CLICKED) && self->swallow_click_) {
        lv_indev_stop_processing(indev);
    }
}

bool TouchLcdDisplay::HandleIndevReleased(const lv_point_t& point) {
    int32_t dx = point.x - press_point_.x;
    int32_t dy = point.y - press_point_.y;
    int32_t adx = LV_ABS(dx);
    int32_t ady = LV_ABS(dy);
    uint32_t elapsed = lv_tick_elaps(press_tick_);

    bool panel_open = (setting_box_ != nullptr);

    // While the panel is open an upward swipe takes priority over the control
    // hit area: the rows cover almost the whole screen, so otherwise there is
    // nowhere to start the close gesture. A horizontal slider drag is excluded.
    if (panel_open && !slider_drag_active_ && dy <= -kSwipeMinDistance && ady > adx) {
        swallow_click_ = true;
        ESP_LOGI(TAG, "Swipe up, close settings");
        CloseSettingBox();
        return true;
    }

    // A drag that started on a slider, a switch or a button belongs to that widget.
    if (press_on_control_) {
        if (adx >= kTapMaxDistance || ady >= kTapMaxDistance) {
            swallow_click_ = true;
        }
        return false;
    }

    if (adx < kTapMaxDistance && ady < kTapMaxDistance) {
        if (panel_open || elapsed > kTapMaxDurationMs) {
            return false;
        }
        // Only a double tap toggles the conversation. A single tap used to fire on every
        // swipe that stopped a few pixels early, which made the device impossible to use.
        bool is_double_tap =
            has_last_tap_ && lv_tick_elaps(last_tap_tick_) <= kDoubleTapMaxIntervalMs &&
            LV_ABS(point.x - last_tap_point_.x) <= kDoubleTapMaxDistance &&
            LV_ABS(point.y - last_tap_point_.y) <= kDoubleTapMaxDistance;
        if (is_double_tap) {
            has_last_tap_ = false;
            ESP_LOGI(TAG, "Double tap at (%d,%d), toggle chat", point.x, point.y);
            Application::GetInstance().ToggleChatState();
            return false;
        }
        has_last_tap_ = true;
        last_tap_tick_ = lv_tick_get();
        last_tap_point_ = point;
        ESP_LOGI(TAG, "Tap at (%d,%d), waiting for a second tap", point.x, point.y);
        return false;
    }

    // Past the tap margin this is a drag, never a button click.
    swallow_click_ = true;
    if (adx < kSwipeMinDistance && ady < kSwipeMinDistance) {
        return false;  // neither a tap nor a long enough swipe
    }
    has_last_tap_ = false;

    if (adx >= ady) {
        // Horizontal swipe. Inside the panel it does nothing: it used to be the
        // reason a slider drag switched the theme.
        if (panel_open) {
            return false;
        }
        ESP_LOGI(TAG, "Swipe %s, switch theme", dx > 0 ? "right" : "left");
        ToggleTheme();
        return false;
    }

    if (dy > 0) {
        if (!panel_open) {
            ESP_LOGI(TAG, "Swipe down, open settings");
            OpenSettingBox();
        }
        return false;
    }
    // Up-swipe outside the panel is deliberately ignored: a double tap toggles the chat.
    return false;
}

bool TouchLcdDisplay::IsPressOnControl(const lv_point_t& point) const {
    if (setting_box_ == nullptr) {
        return false;
    }
    // The whole slider row is ours: LVGL only reacts on the knob, so the row is the
    // surface that turns a press anywhere on the track into a value change. Every
    // control is checked with the same margin so there is no dead band between a
    // widget and the gesture surface.
    if (PointInObj(volume_row_, point, kControlHitMargin) ||
        PointInObj(brightness_row_, point, kControlHitMargin) ||
        PointInObj(sleep_row_, point, kControlHitMargin) ||
        PointInObj(auto_power_off_row_, point, kControlHitMargin)) {
        return true;
    }
    if (PointInObj(volume_slider_, point, kControlHitMargin) ||
        PointInObj(brightness_slider_, point, kControlHitMargin) ||
        PointInObj(sleep_slider_, point, kControlHitMargin) ||
        PointInObj(auto_power_off_slider_, point, kControlHitMargin)) {
        return true;
    }
    if (PointInObj(aec_button_, point, kControlHitMargin)) {
        return true;
    }
    return PointInObj(button_row_, point, kControlHitMargin);
}

lv_obj_t* TouchLcdDisplay::SliderFromRow(lv_obj_t* row) const {
    if (row == volume_row_) {
        return volume_slider_;
    }
    if (row == brightness_row_) {
        return brightness_slider_;
    }
    if (row == sleep_row_) {
        return sleep_slider_;
    }
    if (row == auto_power_off_row_) {
        return auto_power_off_slider_;
    }
    return nullptr;
}

void TouchLcdDisplay::SetSliderFromPoint(lv_obj_t* slider, const lv_point_t& point) {
    if (slider == nullptr) {
        return;
    }
    lv_area_t area;
    lv_obj_get_coords(slider, &area);
    int32_t width = area.x2 - area.x1;
    if (width <= 0) {
        return;
    }
    int32_t minimum = lv_slider_get_min_value(slider);
    int32_t maximum = lv_slider_get_max_value(slider);
    int32_t offset = LV_CLAMP(point.x - area.x1, 0, width);
    int32_t value = minimum + (int32_t)(((int64_t)(maximum - minimum) * offset) / width);
    if (value == lv_slider_get_value(slider)) {
        return;
    }
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    // LVGL only changes the value while the knob itself is dragged, so a press on the
    // track has to publish the change for the handlers attached to the slider.
    lv_obj_send_event(slider, LV_EVENT_VALUE_CHANGED, nullptr);
}

void TouchLcdDisplay::SliderRowPressCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    lv_indev_t* indev = lv_indev_active();
    if (self == nullptr || indev == nullptr) {
        return;
    }
    lv_obj_t* slider = self->SliderFromRow(lv_event_get_current_target_obj(e));
    if (slider == nullptr) {
        return;
    }
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    if (!self->slider_drag_active_) {
        int32_t dx = point.x - self->press_point_.x;
        int32_t dy = point.y - self->press_point_.y;
        // Do not touch the value until the movement is clearly a horizontal
        // drag; a vertical swipe that starts on a row must leave it alone.
        if (LV_ABS(dx) < kTapMaxDistance || LV_ABS(dx) <= LV_ABS(dy)) {
            return;
        }
        self->slider_drag_active_ = true;
    }
    SetSliderFromPoint(slider, point);
}

void TouchLcdDisplay::SliderRowReleasedCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    lv_obj_t* slider = self->SliderFromRow(lv_event_get_current_target_obj(e));
    if (slider == nullptr) {
        return;
    }
    if (!self->slider_drag_active_) {
        lv_indev_t* indev = lv_indev_active();
        if (indev == nullptr) {
            return;
        }
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        int32_t dx = point.x - self->press_point_.x;
        int32_t dy = point.y - self->press_point_.y;
        if (LV_ABS(dx) >= kTapMaxDistance || LV_ABS(dy) >= kTapMaxDistance) {
            return;  // a swipe, not a tap on the track
        }
        SetSliderFromPoint(slider, point);
    }
    self->slider_drag_active_ = false;
    // Let the slider handlers commit the value (volume writes NVS, brightness persists).
    lv_obj_send_event(slider, LV_EVENT_RELEASED, nullptr);
}

void TouchLcdDisplay::ToggleTheme() {
    LvglTheme* light = LvglThemeManager::GetInstance().GetTheme("light");
    LvglTheme* dark = LvglThemeManager::GetInstance().GetTheme("dark");
    if (light == nullptr || dark == nullptr) {
        return;
    }
    LvglTheme* target = (current_theme_ == light) ? dark : light;
    ESP_LOGI(TAG, "Switch theme to %s", target->name().c_str());
    SetTheme(target);
}

void TouchLcdDisplay::OpenSettingBox() {
    DisplayLockGuard lock(this);
    if (setting_box_ != nullptr) {
        return;
    }

    auto theme = static_cast<LvglTheme*>(current_theme_);
    if (theme == nullptr) {
        return;
    }
    const lv_font_t* text_font = theme->text_font()->font();

    setting_box_ = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(setting_box_);
    lv_obj_set_size(setting_box_, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(setting_box_, theme->background_color(), 0);
    lv_obj_set_style_bg_opa(setting_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(setting_box_, theme->text_color(), 0);
    lv_obj_set_style_text_font(setting_box_, text_font, 0);
    lv_obj_set_style_pad_all(setting_box_, kSettingPanelPadding, 0);
    lv_obj_set_style_pad_row(setting_box_, kSettingPanelGap, 0);
    lv_obj_set_flex_flow(setting_box_, LV_FLEX_FLOW_COLUMN);
    // The rows are laid out to fit 240px exactly: a scrollable panel turns every slightly
    // moving tap into a scroll and the widget under the finger never sees the click.
    lv_obj_set_scroll_dir(setting_box_, LV_DIR_NONE);

    {
        volume_row_ = CreateRow(setting_box_, kSettingRowHeight);
        lv_obj_t* label = lv_label_create(volume_row_);
        lv_label_set_text(label, "音量");
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 2, 0);

        auto codec = Board::GetInstance().GetAudioCodec();
        int volume = (codec != nullptr) ? codec->output_volume() : 70;

        volume_value_label_ = lv_label_create(volume_row_);
        SetSmallFont(volume_value_label_);
        lv_obj_align(volume_value_label_, LV_ALIGN_RIGHT_MID, -2, 0);
        SetSliderValueLabel(volume_value_label_, volume);

        volume_slider_ = lv_slider_create(volume_row_);
        lv_obj_set_size(volume_slider_, kSliderWidth, kSliderHeight);
        lv_obj_align(volume_slider_, LV_ALIGN_RIGHT_MID, -kValueLabelGap, 0);
        lv_obj_set_style_width(volume_slider_, kKnobSize, LV_PART_KNOB);
        lv_obj_set_style_height(volume_slider_, kKnobSize, LV_PART_KNOB);
        lv_obj_set_style_radius(volume_slider_, LV_RADIUS_CIRCLE, LV_PART_KNOB);
        lv_slider_set_range(volume_slider_, 0, 100);
        lv_slider_set_value(volume_slider_, volume, LV_ANIM_OFF);
        lv_obj_set_ext_click_area(volume_slider_, kSliderExtClickArea);
        lv_obj_add_event_cb(volume_slider_, VolumeSliderValueCb, LV_EVENT_VALUE_CHANGED, this);
        // Applied on release only: SetOutputVolume() writes NVS on every call.
        lv_obj_add_event_cb(volume_slider_, VolumeSliderCb, LV_EVENT_RELEASED, this);
        AttachSliderRow(volume_row_, volume_slider_);
    }

    {
        brightness_row_ = CreateRow(setting_box_, kSettingRowHeight);
        lv_obj_t* label = lv_label_create(brightness_row_);
        lv_label_set_text(label, "亮度");
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 2, 0);

        auto backlight = Board::GetInstance().GetBacklight();
        int brightness = 50;
        if (backlight != nullptr) {
            // Live value first: the PWR double click changes the brightness behind this
            // panel's back, and NVS only knows what the slider itself last saved.
            brightness = backlight->brightness();
            if (brightness <= 0) {
                auto settings = Settings("display", false);
                brightness = settings.GetInt("brightness", 50);
            }
            if (brightness <= 0) {
                brightness = 50;
            }
        }

        brightness_value_label_ = lv_label_create(brightness_row_);
        SetSmallFont(brightness_value_label_);
        lv_obj_align(brightness_value_label_, LV_ALIGN_RIGHT_MID, -2, 0);
        SetSliderValueLabel(brightness_value_label_, brightness);

        brightness_slider_ = lv_slider_create(brightness_row_);
        lv_obj_set_size(brightness_slider_, kSliderWidth, kSliderHeight);
        lv_obj_align(brightness_slider_, LV_ALIGN_RIGHT_MID, -kValueLabelGap, 0);
        lv_obj_set_style_width(brightness_slider_, kKnobSize, LV_PART_KNOB);
        lv_obj_set_style_height(brightness_slider_, kKnobSize, LV_PART_KNOB);
        lv_obj_set_style_radius(brightness_slider_, LV_RADIUS_CIRCLE, LV_PART_KNOB);
        lv_slider_set_range(brightness_slider_, 1, 100);
        lv_slider_set_value(brightness_slider_, brightness, LV_ANIM_OFF);
        lv_obj_set_ext_click_area(brightness_slider_, kSliderExtClickArea);
        lv_obj_add_event_cb(brightness_slider_, BrightnessSliderValueCb, LV_EVENT_VALUE_CHANGED,
                            this);
        lv_obj_add_event_cb(brightness_slider_, BrightnessSliderCb, LV_EVENT_VALUE_CHANGED, this);
        lv_obj_add_event_cb(brightness_slider_, BrightnessSliderReleasedCb, LV_EVENT_RELEASED,
                            this);
        AttachSliderRow(brightness_row_, brightness_slider_);
    }

    {
        // Replaces the old AEC switch row: the idle screen timeout is the setting that
        // actually gets touched on a battery device, and AEC moved to a segmented button.
        sleep_row_ = CreateRow(setting_box_, kSettingRowHeight);
        lv_obj_t* label = lv_label_create(sleep_row_);
        lv_label_set_text(label, "息屏");
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 2, 0);

        int sleep_minutes = 0;
        LoadSleepMinutes(sleep_minutes);

        sleep_value_label_ = lv_label_create(sleep_row_);
        SetSmallFont(sleep_value_label_);
        lv_obj_align(sleep_value_label_, LV_ALIGN_RIGHT_MID, -2, 0);
        SetSleepValueLabel(sleep_value_label_, sleep_minutes);

        sleep_slider_ = lv_slider_create(sleep_row_);
        lv_obj_set_size(sleep_slider_, kSliderWidth, kSliderHeight);
        lv_obj_align(sleep_slider_, LV_ALIGN_RIGHT_MID, -kValueLabelGap, 0);
        lv_obj_set_style_width(sleep_slider_, kKnobSize, LV_PART_KNOB);
        lv_obj_set_style_height(sleep_slider_, kKnobSize, LV_PART_KNOB);
        lv_obj_set_style_radius(sleep_slider_, LV_RADIUS_CIRCLE, LV_PART_KNOB);
        lv_slider_set_range(sleep_slider_, 0, kSleepMaxMinutes);
        lv_slider_set_value(sleep_slider_, sleep_minutes, LV_ANIM_OFF);
        lv_obj_set_ext_click_area(sleep_slider_, kSliderExtClickArea);
        lv_obj_add_event_cb(sleep_slider_, SleepSliderValueCb, LV_EVENT_VALUE_CHANGED, this);
        lv_obj_add_event_cb(sleep_slider_, SleepSliderReleasedCb, LV_EVENT_RELEASED, this);
        AttachSliderRow(sleep_row_, sleep_slider_);
    }

    {
        auto_power_off_row_ = CreateRow(setting_box_, kSettingRowHeight);
        lv_obj_t* label = lv_label_create(auto_power_off_row_);
        lv_label_set_text(label, "自动关机");
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 2, 0);

        int auto_power_off_minutes = GetAutoPowerOffMinutes();

        auto_power_off_value_label_ = lv_label_create(auto_power_off_row_);
        SetSmallFont(auto_power_off_value_label_);
        lv_obj_align(auto_power_off_value_label_, LV_ALIGN_RIGHT_MID, -2, 0);
        SetSleepValueLabel(auto_power_off_value_label_, auto_power_off_minutes);

        auto_power_off_slider_ = lv_slider_create(auto_power_off_row_);
        lv_obj_set_size(auto_power_off_slider_, kAutoPowerOffSliderWidth, kSliderHeight);
        lv_obj_align(auto_power_off_slider_, LV_ALIGN_RIGHT_MID, -kValueLabelGap, 0);
        lv_obj_set_style_width(auto_power_off_slider_, kKnobSize, LV_PART_KNOB);
        lv_obj_set_style_height(auto_power_off_slider_, kKnobSize, LV_PART_KNOB);
        lv_obj_set_style_radius(auto_power_off_slider_, LV_RADIUS_CIRCLE, LV_PART_KNOB);
        lv_slider_set_range(auto_power_off_slider_, 0, kAutoPowerOffMaxMinutes);
        lv_slider_set_value(auto_power_off_slider_, auto_power_off_minutes, LV_ANIM_OFF);
        lv_obj_set_ext_click_area(auto_power_off_slider_, kSliderExtClickArea);
        lv_obj_add_event_cb(auto_power_off_slider_, AutoPowerOffSliderValueCb,
                            LV_EVENT_VALUE_CHANGED, this);
        lv_obj_add_event_cb(auto_power_off_slider_, AutoPowerOffSliderReleasedCb,
                            LV_EVENT_RELEASED, this);
        AttachSliderRow(auto_power_off_row_, auto_power_off_slider_);
    }

    {
        button_row_ = CreateRow(setting_box_, kSettingRowHeight);
        lv_obj_set_flex_flow(button_row_, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(button_row_, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);

        CreateButton(button_row_, "配网", lv_color_hex(0x2E86DE), ConfigModeBtnCb, LV_EVENT_CLICKED);
        CreateButton(button_row_, "关机", lv_color_hex(0xE74C3C), ShutdownBtnCb, LV_EVENT_CLICKED);
        // AEC kept its place at the end of the row, but as a toggle button whose colour
        // states the current mode better than a switch did on this 240px panel.
        aec_button_ = CreateButton(button_row_, "AEC", lv_color_hex(0x7F8C8D), AecButtonCb, LV_EVENT_CLICKED);
        UpdateAecButtonColor();
    }
}

void TouchLcdDisplay::CloseSettingBox() {
    DisplayLockGuard lock(this);
    if (setting_box_ == nullptr) {
        return;
    }
    // Deleting synchronously would free the object we may still be dispatching an
    // event for, so hand it to LVGL's deferred delete.
    lv_obj_delete_async(setting_box_);
    setting_box_ = nullptr;
    slider_drag_active_ = false;
    button_row_ = nullptr;
    volume_row_ = nullptr;
    brightness_row_ = nullptr;
    sleep_row_ = nullptr;
    auto_power_off_row_ = nullptr;
    volume_slider_ = nullptr;
    brightness_slider_ = nullptr;
    sleep_slider_ = nullptr;
    auto_power_off_slider_ = nullptr;
    volume_value_label_ = nullptr;
    brightness_value_label_ = nullptr;
    sleep_value_label_ = nullptr;
    auto_power_off_value_label_ = nullptr;
    aec_button_ = nullptr;
}

void TouchLcdDisplay::AttachSliderRow(lv_obj_t* row, lv_obj_t* slider) {
    if (row == nullptr || slider == nullptr) {
        return;
    }
    // The row is the hit surface: LVGL's slider only reacts on the knob, so pressing
    // the track would otherwise do nothing at all.
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, SliderRowPressCb, LV_EVENT_PRESSING, this);
    lv_obj_add_event_cb(row, SliderRowReleasedCb, LV_EVENT_RELEASED, this);
}

lv_obj_t* TouchLcdDisplay::CreateRow(lv_obj_t* parent, int32_t height) {
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, height);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    return row;
}

lv_obj_t* TouchLcdDisplay::CreateButton(lv_obj_t* parent, const char* text, lv_color_t color,
                                        lv_event_cb_t cb, lv_event_code_t trigger) {
    lv_obj_t* button = lv_button_create(parent);
    lv_obj_set_size(button, kButtonWidth, kButtonHeight);
    lv_obj_set_style_bg_color(button, color, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(button, 6, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    // Trigger is a parameter: the panel actions use CLICKED, so a finger that drifts in
    // from the row above (the 息屏 slider sits right above them) cannot fire 配网/关机.
    // The enlarged hit area keeps the buttons easy to hit without several attempts.
    lv_obj_add_event_cb(button, cb, trigger, this);
    lv_obj_set_ext_click_area(button, kButtonExtClickArea);

    lv_obj_t* label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(label);
    return button;
}

void TouchLcdDisplay::SetSmallFont(lv_obj_t* label) {
    if (label == nullptr) {
        return;
    }
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
}

void TouchLcdDisplay::SetSliderValueLabel(lv_obj_t* label, int value) {
    if (label == nullptr) {
        return;
    }
    lv_label_set_text_fmt(label, "%d%%", value);
}

void TouchLcdDisplay::SetSleepValueLabel(lv_obj_t* label, int minutes) {
    if (label == nullptr) {
        return;
    }
    if (minutes <= 0) {
        lv_label_set_text(label, "OFF");
    } else {
        lv_label_set_text_fmt(label, "%dm", minutes);
    }
}

void TouchLcdDisplay::LoadSleepMinutes(int& minutes) const {
    // 0 means "never" and PowerSaveTimer maps it to -1. An unset key must show the value
    // the timer is really using, not 0, or the slider would lie about the default.
    auto settings = Settings("wifi", false);
    int value = settings.GetInt("sleep_dim_min", kSleepDefaultMinutes);
    if (value < 0) {
        value = kSleepDefaultMinutes;
    }
    if (value > kSleepMaxMinutes) {
        value = 0;
    }
    minutes = value;
}

int TouchLcdDisplay::GetAutoPowerOffMinutes() const {
    auto settings = Settings("display", false);
    int value = settings.GetInt("auto_off_min", kAutoPowerOffDefaultMinutes);
    if (value < 0 || value > kAutoPowerOffMaxMinutes) {
        value = kAutoPowerOffDefaultMinutes;
    }
    return value;
}

void TouchLcdDisplay::UpdateAecButtonColor() {
    if (aec_button_ == nullptr) {
        return;
    }
    bool enabled = Application::GetInstance().GetAecMode() != kAecOff;
    lv_obj_set_style_bg_color(aec_button_, lv_color_hex(enabled ? kAecOnColor : kAecOffColor), 0);
}

void TouchLcdDisplay::VolumeSliderValueCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    SetSliderValueLabel(self->volume_value_label_, lv_slider_get_value(lv_event_get_target_obj(e)));
}

void TouchLcdDisplay::BrightnessSliderValueCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    SetSliderValueLabel(self->brightness_value_label_,
                        lv_slider_get_value(lv_event_get_target_obj(e)));
}

void TouchLcdDisplay::SleepSliderValueCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    SetSleepValueLabel(self->sleep_value_label_, lv_slider_get_value(lv_event_get_target_obj(e)));
}

void TouchLcdDisplay::SleepSliderReleasedCb(lv_event_t* e) {
    int minutes = lv_slider_get_value(lv_event_get_target_obj(e));
    // PowerSaveTimer::ApplySettings() polls this key once per second, so writing it here
    // is enough for the change to take effect without touching the shared component.
    auto settings = Settings("wifi", true);
    settings.SetInt("sleep_dim_min", minutes);
    ESP_LOGI(TAG, "Sleep dim timeout set to %d minute(s)", minutes);
}

void TouchLcdDisplay::AutoPowerOffSliderValueCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    SetSleepValueLabel(self->auto_power_off_value_label_,
                       lv_slider_get_value(lv_event_get_target_obj(e)));
}

void TouchLcdDisplay::AutoPowerOffSliderReleasedCb(lv_event_t* e) {
    int minutes = lv_slider_get_value(lv_event_get_target_obj(e));
    auto settings = Settings("display", true);
    settings.SetInt("auto_off_min", minutes);
    ESP_LOGI(TAG, "Auto power off timeout set to %d minute(s)", minutes);
}

void TouchLcdDisplay::VolumeSliderCb(lv_event_t* e) {
    lv_obj_t* slider = lv_event_get_target_obj(e);
    auto codec = Board::GetInstance().GetAudioCodec();
    if (codec == nullptr) {
        return;
    }
    int volume = lv_slider_get_value(slider);
    ESP_LOGI(TAG, "Set volume %d", volume);
    codec->SetOutputVolume(volume);
}

void TouchLcdDisplay::BrightnessSliderCb(lv_event_t* e) {
    lv_obj_t* slider = lv_event_get_target_obj(e);
    auto backlight = Board::GetInstance().GetBacklight();
    if (backlight == nullptr) {
        return;
    }
    backlight->SetBrightness(static_cast<uint8_t>(lv_slider_get_value(slider)));
}

void TouchLcdDisplay::BrightnessSliderReleasedCb(lv_event_t* e) {
    lv_obj_t* slider = lv_event_get_target_obj(e);
    int brightness = lv_slider_get_value(slider);
    if (brightness <= 0) {
        return;  // 0 is treated as "invalid" by RestoreBrightness()
    }
    auto settings = Settings("display", true);
    settings.SetInt("brightness", brightness);
}

void TouchLcdDisplay::AecButtonCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    auto& app = Application::GetInstance();
    bool enabled = app.GetAecMode() != kAecOff;
    app.SetAecMode(enabled ? kAecOff : kAecOnDeviceSide);
    ESP_LOGI(TAG, "AEC %s", enabled ? "off" : "on");
    self->UpdateAecButtonColor();
}

void TouchLcdDisplay::ConfigModeBtnCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr || !self->config_mode_handler_) {
        return;
    }
    ESP_LOGI(TAG, "Enter WiFi configuration mode");
    self->CloseSettingBox();
    self->config_mode_handler_();
}

void TouchLcdDisplay::ShutdownBtnCb(lv_event_t* e) {
    auto self = static_cast<TouchLcdDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr || !self->shutdown_handler_) {
        return;
    }
    ESP_LOGI(TAG, "Power off");
    self->shutdown_handler_();
}
