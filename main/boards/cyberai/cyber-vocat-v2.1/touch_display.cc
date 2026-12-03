#include "touch_display.h"

#include <esp_log.h>

#include "application.h"
#include "board.h"
#include "settings.h"

#define TAG "TouchDisplay"

namespace {
// 360x360 round panel: gestures need a little more travel than the 240px board.
constexpr int32_t kTapMaxDistance = 20;
constexpr uint32_t kTapMaxDurationMs = 700;
// Two taps this close together (in time and space) make one double tap, which is the
// only gesture that starts/interrupts the conversation.
constexpr uint32_t kDoubleTapMaxIntervalMs = 400;
constexpr int32_t kDoubleTapMaxDistance = 36;
constexpr int32_t kSwipeMinDistance = 50;

// Settings panel content stays inside the circle: 280x300 centred on the 360px screen.
constexpr int32_t kSettingRowHeight = 46;
constexpr int32_t kSettingPanelPadding = 10;
constexpr int32_t kSliderWidth = 130;
constexpr int32_t kSliderHeight = 16;
constexpr int32_t kKnobSize = 24;
constexpr int32_t kSliderExtClickArea = 18;
constexpr int32_t kControlHitMargin = 12;
// Reserve only: the value label sizes itself from its text, this is the room the slider
// keeps free on the right so the knob never lands on top of the number.
constexpr int32_t kValueLabelWidth = 42;
constexpr int32_t kValueLabelGap = kValueLabelWidth + 14;
constexpr int32_t kButtonWidth = 80;
constexpr int32_t kButtonHeight = 42;
constexpr int32_t kButtonExtClickArea = 8;

constexpr int kSleepMaxMinutes = 30;
// Matches the board's own default screen-off timeout.
constexpr int kSleepDefaultMinutes = 10;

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

CyberVocatDisplay::CyberVocatDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                                 int width, int height, int offset_x, int offset_y, bool mirror_x,
                                 bool mirror_y, bool swap_xy)
    : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y,
                    swap_xy) {
}

CyberVocatDisplay::~CyberVocatDisplay() = default;

void CyberVocatDisplay::SetupUI() {
    SpiLcdDisplay::SetupUI();

    DisplayLockGuard lock(this);
    lv_obj_t* screen = lv_screen_active();
    if (screen == nullptr || touch_events_registered_) {
        return;
    }

    // The chat UI scrolls; without this the vertical swipe would scroll instead of
    // reaching us as a gesture.
    lv_obj_set_scroll_dir(screen, LV_DIR_NONE);

    ApplySafeLayout();

    // Every touch is watched at indev level, so widgets on top of the chat labels
    // do not have to bubble anything to us.
    lv_indev_t* indev = lv_indev_get_next(nullptr);
    while (indev != nullptr) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_indev_add_event_cb(indev, IndevEventCb, LV_EVENT_PRESSED, this);
            lv_indev_add_event_cb(indev, IndevEventCb, LV_EVENT_RELEASED, this);
        }
        indev = lv_indev_get_next(indev);
    }

    touch_events_registered_ = true;
}

void CyberVocatDisplay::ApplySafeLayout() {
    // Keep every band inside the 360px circular glass. The default UI uses full-width
    // bars whose left/right ends are clipped by the round panel.
    if (top_bar_ != nullptr) {
        lv_obj_set_width(top_bar_, 240);
        lv_obj_align(top_bar_, LV_ALIGN_TOP_MID, 0, 44);
    }
    if (status_bar_ != nullptr) {
        lv_obj_set_width(status_bar_, 240);
        lv_obj_align(status_bar_, LV_ALIGN_TOP_MID, 0, 44);
    }
    if (status_label_ != nullptr) {
        lv_obj_set_width(status_label_, 214);
    }
    if (notification_label_ != nullptr) {
        lv_obj_set_width(notification_label_, 214);
    }
    if (emoji_box_ != nullptr) {
        lv_obj_align(emoji_box_, LV_ALIGN_TOP_MID, 0, 88);
    }
    if (bottom_bar_ != nullptr && chat_message_label_ != nullptr) {
        const lv_font_t* font = lv_obj_get_style_text_font(chat_message_label_, LV_PART_MAIN);
        const int32_t line_height = font != nullptr ? lv_font_get_line_height(font) : 24;
        lv_obj_set_width(bottom_bar_, 260);
        lv_obj_set_height(bottom_bar_, line_height * 4 + 16);
        lv_obj_align(bottom_bar_, LV_ALIGN_BOTTOM_MID, 0, -56);
        lv_obj_set_width(chat_message_label_, 236);
        lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(bottom_bar_, LV_DIR_VER);
        lv_obj_align(chat_message_label_, LV_ALIGN_TOP_MID, 0, 0);
    }
}

void CyberVocatDisplay::SetChatMessage(const char* role, const char* content) {
    SpiLcdDisplay::SetChatMessage(role, content);
    DisplayLockGuard lock(this);
    ApplySafeLayout();
    if (bottom_bar_ != nullptr) {
        lv_obj_scroll_to_y(bottom_bar_, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

void CyberVocatDisplay::IndevEventCb(lv_event_t* e) {
    auto self = static_cast<CyberVocatDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        return;
    }

    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        lv_indev_get_point(indev, &self->press_point_);
        self->press_tick_ = lv_tick_get();
        self->press_on_control_ = self->IsPressOnControl(self->press_point_);
        // Any touch while the panel is dimmed has to bring it back first.
        if (self->wake_handler_) {
            self->wake_handler_();
        }
        return;
    }

    lv_point_t point;
    lv_indev_get_point(indev, &point);
    self->HandleIndevReleased(point);
}

void CyberVocatDisplay::HandleIndevReleased(const lv_point_t& point) {
    int32_t dx = point.x - press_point_.x;
    int32_t dy = point.y - press_point_.y;
    int32_t adx = LV_ABS(dx);
    int32_t ady = LV_ABS(dy);
    uint32_t elapsed = lv_tick_elaps(press_tick_);

    // A drag that started on a slider, a switch or a button belongs to that widget.
    if (press_on_control_) {
        return;
    }

    bool panel_open = (setting_box_ != nullptr);

    if (adx < kTapMaxDistance && ady < kTapMaxDistance) {
        if (panel_open || elapsed > kTapMaxDurationMs) {
            return;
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
            return;
        }
        has_last_tap_ = true;
        last_tap_tick_ = lv_tick_get();
        last_tap_point_ = point;
        ESP_LOGI(TAG, "Tap at (%d,%d), waiting for a second tap", point.x, point.y);
        return;
    }

    if (adx < kSwipeMinDistance && ady < kSwipeMinDistance) {
        return;  // neither a tap nor a long enough swipe
    }
    has_last_tap_ = false;

    if (adx >= ady) {
        // Horizontal swipe. Inside the panel it does nothing: it used to be the
        // reason a slider drag switched the theme.
        if (panel_open) {
            return;
        }
        ESP_LOGI(TAG, "Swipe %s, switch theme", dx > 0 ? "right" : "left");
        ToggleTheme();
        return;
    }

    if (panel_open) {
        if (dy < 0) {
            ESP_LOGI(TAG, "Swipe up, close settings");
            CloseSettingBox();
        }
        return;
    }

    if (dy > 0) {
        ESP_LOGI(TAG, "Swipe down, open settings");
        OpenSettingBox();
        return;
    }

    // Swipe up on the closed page is deliberately ignored: a double tap toggles the chat.
}

bool CyberVocatDisplay::IsPressOnControl(const lv_point_t& point) const {
    if (setting_box_ == nullptr) {
        return false;
    }
    // The whole slider row is ours: LVGL only reacts on the knob, so the row is the
    // surface that turns a press anywhere on the track into a value change. Every
    // control is checked with the same margin so there is no dead band between a
    // widget and the gesture surface.
    if (PointInObj(volume_row_, point, kControlHitMargin) ||
        PointInObj(brightness_row_, point, kControlHitMargin) ||
        PointInObj(sleep_row_, point, kControlHitMargin)) {
        return true;
    }
    if (PointInObj(volume_slider_, point, kControlHitMargin) ||
        PointInObj(brightness_slider_, point, kControlHitMargin) ||
        PointInObj(sleep_slider_, point, kControlHitMargin)) {
        return true;
    }
    if (PointInObj(aec_button_, point, kControlHitMargin)) {
        return true;
    }
    return PointInObj(button_row_, point, kControlHitMargin);
}

void CyberVocatDisplay::SetSliderFromPoint(lv_obj_t* slider, const lv_point_t& point) {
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

void CyberVocatDisplay::SliderRowPressCb(lv_event_t* e) {
    auto slider = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
    lv_indev_t* indev = lv_indev_active();
    if (slider == nullptr || indev == nullptr) {
        return;
    }
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    SetSliderFromPoint(slider, point);
}

void CyberVocatDisplay::SliderRowReleasedCb(lv_event_t* e) {
    auto slider = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
    if (slider == nullptr) {
        return;
    }
    // Let the slider handlers commit the value (volume writes NVS, brightness persists).
    lv_obj_send_event(slider, LV_EVENT_RELEASED, nullptr);
}

void CyberVocatDisplay::ToggleTheme() {
    LvglTheme* light = LvglThemeManager::GetInstance().GetTheme("light");
    LvglTheme* dark = LvglThemeManager::GetInstance().GetTheme("dark");
    if (light == nullptr || dark == nullptr) {
        return;
    }
    LvglTheme* target = (current_theme_ == light) ? dark : light;
    ESP_LOGI(TAG, "Switch theme to %s", target->name().c_str());
    SetTheme(target);
}

void CyberVocatDisplay::OpenSettingBox() {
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
    lv_obj_set_size(setting_box_, 280, 300);
    lv_obj_align(setting_box_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(setting_box_, 18, 0);
    lv_obj_set_style_bg_color(setting_box_, theme->background_color(), 0);
    lv_obj_set_style_bg_opa(setting_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(setting_box_, theme->text_color(), 0);
    lv_obj_set_style_text_font(setting_box_, text_font, 0);
    lv_obj_set_style_pad_all(setting_box_, kSettingPanelPadding, 0);
    lv_obj_set_style_pad_row(setting_box_, 8, 0);
    lv_obj_set_flex_flow(setting_box_, LV_FLEX_FLOW_COLUMN);
    // The rows fit inside the circular safe area; a scrollable panel would turn every
    // slightly moving tap into a scroll and the widget under the finger would miss it.
    lv_obj_set_scroll_dir(setting_box_, LV_DIR_NONE);

    // Title
    lv_obj_t* title = lv_label_create(setting_box_);
    lv_label_set_text(title, "设 置");
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);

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

void CyberVocatDisplay::CloseSettingBox() {
    DisplayLockGuard lock(this);
    if (setting_box_ == nullptr) {
        return;
    }
    // Deleting synchronously would free the object we may still be dispatching an
    // event for, so hand it to LVGL's deferred delete.
    lv_obj_delete_async(setting_box_);
    setting_box_ = nullptr;
    button_row_ = nullptr;
    volume_row_ = nullptr;
    brightness_row_ = nullptr;
    sleep_row_ = nullptr;
    volume_slider_ = nullptr;
    brightness_slider_ = nullptr;
    sleep_slider_ = nullptr;
    volume_value_label_ = nullptr;
    brightness_value_label_ = nullptr;
    sleep_value_label_ = nullptr;
    aec_button_ = nullptr;
}

void CyberVocatDisplay::AttachSliderRow(lv_obj_t* row, lv_obj_t* slider) {
    if (row == nullptr || slider == nullptr) {
        return;
    }
    // The row is the hit surface: LVGL's slider only reacts on the knob, so pressing
    // the track would otherwise do nothing at all.
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, SliderRowPressCb, LV_EVENT_PRESSED, slider);
    lv_obj_add_event_cb(row, SliderRowPressCb, LV_EVENT_PRESSING, slider);
    lv_obj_add_event_cb(row, SliderRowReleasedCb, LV_EVENT_RELEASED, slider);
}

lv_obj_t* CyberVocatDisplay::CreateRow(lv_obj_t* parent, int32_t height) {
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, height);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    return row;
}

lv_obj_t* CyberVocatDisplay::CreateButton(lv_obj_t* parent, const char* text, lv_color_t color,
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

void CyberVocatDisplay::SetSmallFont(lv_obj_t* label) {
    if (label == nullptr) {
        return;
    }
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
}

void CyberVocatDisplay::SetSliderValueLabel(lv_obj_t* label, int value) {
    if (label == nullptr) {
        return;
    }
    lv_label_set_text_fmt(label, "%d%%", value);
}

void CyberVocatDisplay::SetSleepValueLabel(lv_obj_t* label, int minutes) {
    if (label == nullptr) {
        return;
    }
    if (minutes <= 0) {
        lv_label_set_text(label, "OFF");
    } else {
        lv_label_set_text_fmt(label, "%dm", minutes);
    }
}

void CyberVocatDisplay::LoadSleepMinutes(int& minutes) const {
    // This board owns its screen-off timer, so the slider reads the same NVS key the
    // board timer uses.
    auto settings = Settings("display", false);
    int value = settings.GetInt("screen_off_min", kSleepDefaultMinutes);
    if (value < 0) {
        value = kSleepDefaultMinutes;
    }
    if (value > kSleepMaxMinutes) {
        value = 0;
    }
    minutes = value;
}

void CyberVocatDisplay::UpdateAecButtonColor() {
    if (aec_button_ == nullptr) {
        return;
    }
    bool enabled = Application::GetInstance().GetAecMode() != kAecOff;
    lv_obj_set_style_bg_color(aec_button_, lv_color_hex(enabled ? kAecOnColor : kAecOffColor), 0);
}

void CyberVocatDisplay::VolumeSliderValueCb(lv_event_t* e) {
    auto self = static_cast<CyberVocatDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    SetSliderValueLabel(self->volume_value_label_, lv_slider_get_value(lv_event_get_target_obj(e)));
}

void CyberVocatDisplay::BrightnessSliderValueCb(lv_event_t* e) {
    auto self = static_cast<CyberVocatDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    SetSliderValueLabel(self->brightness_value_label_,
                        lv_slider_get_value(lv_event_get_target_obj(e)));
}

void CyberVocatDisplay::SleepSliderValueCb(lv_event_t* e) {
    auto self = static_cast<CyberVocatDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    SetSleepValueLabel(self->sleep_value_label_, lv_slider_get_value(lv_event_get_target_obj(e)));
}

void CyberVocatDisplay::SleepSliderReleasedCb(lv_event_t* e) {
    int minutes = lv_slider_get_value(lv_event_get_target_obj(e));
    auto settings = Settings("display", true);
    settings.SetInt("screen_off_min", minutes);
    auto self = static_cast<CyberVocatDisplay*>(lv_event_get_user_data(e));
    if (self != nullptr && self->screen_off_handler_) {
        self->screen_off_handler_(minutes);
    }
    ESP_LOGI(TAG, "Screen off timeout set to %d minute(s)", minutes);
}

void CyberVocatDisplay::VolumeSliderCb(lv_event_t* e) {
    lv_obj_t* slider = lv_event_get_target_obj(e);
    auto codec = Board::GetInstance().GetAudioCodec();
    if (codec == nullptr) {
        return;
    }
    int volume = lv_slider_get_value(slider);
    ESP_LOGI(TAG, "Set volume %d", volume);
    codec->SetOutputVolume(volume);
}

void CyberVocatDisplay::BrightnessSliderCb(lv_event_t* e) {
    lv_obj_t* slider = lv_event_get_target_obj(e);
    auto backlight = Board::GetInstance().GetBacklight();
    if (backlight == nullptr) {
        return;
    }
    backlight->SetBrightness(static_cast<uint8_t>(lv_slider_get_value(slider)));
}

void CyberVocatDisplay::BrightnessSliderReleasedCb(lv_event_t* e) {
    lv_obj_t* slider = lv_event_get_target_obj(e);
    int brightness = lv_slider_get_value(slider);
    if (brightness <= 0) {
        return;  // 0 is treated as "invalid" by RestoreBrightness()
    }
    auto settings = Settings("display", true);
    settings.SetInt("brightness", brightness);
}

void CyberVocatDisplay::AecButtonCb(lv_event_t* e) {
    auto self = static_cast<CyberVocatDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    auto& app = Application::GetInstance();
    bool enabled = app.GetAecMode() != kAecOff;
    app.SetAecMode(enabled ? kAecOff : kAecOnDeviceSide);
    ESP_LOGI(TAG, "AEC %s", enabled ? "off" : "on");
    self->UpdateAecButtonColor();
}

void CyberVocatDisplay::ConfigModeBtnCb(lv_event_t* e) {
    auto self = static_cast<CyberVocatDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr || !self->config_mode_handler_) {
        return;
    }
    ESP_LOGI(TAG, "Enter WiFi configuration mode");
    self->CloseSettingBox();
    self->config_mode_handler_();
}

void CyberVocatDisplay::ShutdownBtnCb(lv_event_t* e) {
    auto self = static_cast<CyberVocatDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr || !self->shutdown_handler_) {
        return;
    }
    ESP_LOGI(TAG, "Power off");
    self->shutdown_handler_();
}
