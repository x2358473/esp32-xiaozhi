#include "../common/low_battery_shutdown.h"
#include "application.h"
#include "backlight.h"
#include "button.h"
#include "codecs/box_audio_codec.h"
#include "config.h"
#include "display/emote_display.h"
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
#include <esp_heap_caps.h>
#include "../common/dma_panel.h"
#endif
#include "display/lcd_display.h"
#include "settings.h"
#include "touch_display.h"
#include "wifi_board.h"

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
#include "lvgl_settings.h"
#endif

#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <atomic>
#include <cinttypes>
#include <cstring>
#include <memory>
#include <mutex>
#include "esp_idf_version.h"

#include <driver/i2c_master.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_st77916.h>
#include <cstdlib>
#include "i2c_bus.h"
#include "i2c_device.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include "driver/temperature_sensor.h"
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
#include "gfx.h"
#include <wifi_manager.h>
#endif

#define TAG "Cyber-VoCat-v2.1"

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
// Home status bar: battery + wifi icons drawn as custom emote image objects.
// We deliberately leave emote's own bat_percent at -1, so its per-second timer never draws a
// numeric battery label (the gauge percentage on this board is not calibrated). Custom objects
// live outside emote's predefined table, so avatar events -- which hide only predefined objects
// -- leave these icons visible.
extern "C" {
const void* emote_acquire_data(emote_handle_t handle, const void* data_ref, size_t size,
                               void** output_ptr);
}

namespace {
class HomeStatusBar {
public:
    void Update(emote_handle_t handle, bool wifi_connected, bool wifi_config, int battery_level,
                bool charging) {
        if (handle == nullptr || !EnsureObjects(handle)) {
            return;
        }
        // emote creates its own charge/label objects when assets + layout load,
        // which happens AFTER our custom objects. Re-park them off-screen every tick so
        // emote's own bolt/digits never reappear over our clean status bar.
        // status_icon is intentionally NOT hidden -- it is the microphone (LISTENING)
        // / speaker (SPEAKING) badge the user wants visible.
        HideEmoteOwnIcons(handle);
        UpdateWifi(handle, wifi_connected || wifi_config);
        if (battery_level >= 0) {
            UpdateBattery(handle, battery_level, charging);
        }
    }

private:
    gfx_obj_t* wifi_obj_ = nullptr;
    gfx_obj_t* battery_obj_ = nullptr;
    gfx_obj_t* charge_obj_ = nullptr;
    gfx_image_dsc_t wifi_dsc_{};
    gfx_image_dsc_t battery_dsc_{};
    gfx_image_dsc_t charge_dsc_{};
    void* wifi_cache_ = nullptr;
    void* battery_cache_ = nullptr;
    void* charge_cache_ = nullptr;
    bool objects_ready_ = false;
    bool wifi_loaded_ = false;
    bool wifi_ok_ = false;
    bool charge_loaded_ = false;
    bool charge_visible_ = false;
    int battery_level_shown_ = -1;  // icon index already drawn (-1 = none yet)

    bool EnsureObjects(emote_handle_t handle) {
        if (objects_ready_) {
            return true;
        }
        wifi_obj_ = emote_create_obj_by_type(handle, "image", "home_wifi_icon");
        battery_obj_ = emote_create_obj_by_type(handle, "image", "home_battery_icon");
        charge_obj_ = emote_create_obj_by_type(handle, "image", "home_charge_icon");
        if (wifi_obj_ == nullptr || battery_obj_ == nullptr || charge_obj_ == nullptr) {
            return false;
        }
        emote_lock(handle);
        gfx_obj_set_visible(wifi_obj_, false);
        gfx_obj_set_visible(battery_obj_, false);
        gfx_obj_set_visible(charge_obj_, false);
        emote_unlock(handle);
        objects_ready_ = true;
        return true;
    }

    // emote's own charge_icon draws its lightning and battery_label its digits. Hide them
    // (never move them): emote creates these after our custom objects (assets/layout load
    // later) and avatar events may re-show them, so re-check every tick. status_icon stays
    // visible -- it is the microphone/speaker badge the user wants; its position is set
    // statically in layout.json (x=-30, i.e. left of centre, clear of the battery).
    // Do NOT gfx_obj_set_pos() the hidden ones off-screen -- a negative-coordinate invalidate
    // poisoned the dirty-rect tracking and left the eye animation unpainted while sluggish.
    void HideEmoteOwnIcons(emote_handle_t handle) {
        emote_lock(handle);
        const char* own[] = {"charge_icon", "battery_label"};
        for (const char* name : own) {
            gfx_obj_t* obj = emote_get_obj_by_name(handle, name);
            if (obj != nullptr && gfx_obj_get_visible(obj)) {
                gfx_obj_set_visible(obj, false);
            }
        }
        emote_unlock(handle);
    }

    // Absolute top-left placement. The 360px round screen is only ~220px wide at y=40
    // (half-width ~110 around centre 180), so keep the status icons inside x=70..290.
    bool LoadIcon(emote_handle_t handle, gfx_obj_t* obj, gfx_image_dsc_t* dsc, void** cache,
                  const char* name, gfx_coord_t x, gfx_coord_t y) {
        if (obj == nullptr) {
            return false;
        }
        icon_data_t* icon = nullptr;
        if (emote_get_icon_data_by_name(handle, name, &icon) != ESP_OK || icon == nullptr ||
            icon->data == nullptr || icon->size <= sizeof(gfx_image_header_t)) {
            return false;
        }
        const void* src = emote_acquire_data(handle, icon->data, icon->size, cache);
        if (src == nullptr) {
            return false;
        }
        std::memcpy(&dsc->header, src, sizeof(gfx_image_header_t));
        dsc->data = static_cast<const uint8_t*>(src) + sizeof(gfx_image_header_t);
        dsc->data_size = icon->size - sizeof(gfx_image_header_t);
        emote_lock(handle);
        gfx_img_set_src(obj, dsc);        // updates geometry from the header
        gfx_obj_set_pos(obj, x, y);       // align disabled; absolute placement
        gfx_obj_set_visible(obj, true);
        emote_unlock(handle);
        return true;
    }

    void UpdateWifi(emote_handle_t handle, bool connected) {
        if (wifi_loaded_ && connected == wifi_ok_) {
            return;  // icons never change while the state holds
        }
        const char* name = connected ? "icon_wifi_ok" : "icon_WiFi_fail";
        // Align visible artwork tops at y=40. icon_wifi_ok starts 5px below its
        // canvas top, icon_WiFi_fail starts at 0, so shift their canvas y accordingly.
        gfx_coord_t y = connected ? 35 : 40;
        if (LoadIcon(handle, wifi_obj_, &wifi_dsc_, &wifi_cache_, name, 82, y)) {
            wifi_loaded_ = true;
            wifi_ok_ = connected;
        }
    }

    void UpdateBattery(emote_handle_t handle, int level, bool charging) {
        // Snap to a 5-step fill icon; reload only when the displayed bucket changes.
        // While charging, show the empty shell battery_00 with our bolt drawn inside it
        // (no fill percentage, per the user's request); on unplug restore the true level.
        int idx;
        if (charging) {
            idx = 0;
        } else if (level >= 88) {
            idx = 4;
        } else if (level >= 63) {
            idx = 3;
        } else if (level >= 38) {
            idx = 2;
        } else if (level >= 13) {
            idx = 1;
        } else {
            idx = 0;
        }
        if (battery_level_shown_ != idx) {
            static const char* names[] = {"battery_00", "battery_25", "battery_50", "battery_75",
                                          "battery_100"};
            if (LoadIcon(handle, battery_obj_, &battery_dsc_, &battery_cache_, names[idx], 264,
                         40)) {
                battery_level_shown_ = idx;
            }
        }
        // The bolt sits inside the empty shell, a little left of the battery's right cap.
        if (charging) {
            if (!charge_loaded_) {
                if (LoadIcon(handle, charge_obj_, &charge_dsc_, &charge_cache_, "battery_charge",
                             268, 42)) {
                    charge_loaded_ = true;
                    charge_visible_ = true;
                }
            } else if (!charge_visible_) {
                emote_lock(handle);
                gfx_obj_set_visible(charge_obj_, true);
                emote_unlock(handle);
                charge_visible_ = true;
            }
        } else if (charge_visible_) {
            emote_lock(handle);
            gfx_obj_set_visible(charge_obj_, false);
            emote_unlock(handle);
            charge_visible_ = false;
        }
    }
};

}  // namespace
#endif  // CONFIG_USE_EMOTE_MESSAGE_STYLE

namespace Motion {
struct AccelSample {
    int x = 0;
    int y = 0;
    int z = 0;
};  // Milligravity.
static i2c_master_dev_handle_t device = nullptr;

static esp_err_t Read(uint8_t reg, uint8_t* data, size_t length) {
    return i2c_master_transmit_receive(device, &reg, 1, data, length, 50);
}
static esp_err_t Write(uint8_t reg, uint8_t value) {
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(device, data, sizeof(data), 50);
}
static int16_t Decode(const uint8_t* data) {
    return static_cast<int16_t>(static_cast<uint16_t>(data[0]) |
                                (static_cast<uint16_t>(data[1]) << 8));
}
static void Deinitialize() {
    if (device != nullptr) {
        i2c_master_bus_rm_device(device);
        device = nullptr;
    }
}
esp_err_t Initialize(i2c_master_bus_handle_t bus) {
    if (device != nullptr)
        return ESP_OK;
    i2c_device_config_t config = {};
    config.device_address = QMA6100P_I2C_ADDR;
    config.scl_speed_hz = 400000;
    esp_err_t added = i2c_master_bus_add_device(bus, &config, &device);
    if (added != ESP_OK)
        return added;
    uint8_t id = 0;
    esp_err_t ret = Read(0x00, &id, 1);
    if (ret == ESP_OK && id != 0x90)
        ret = ESP_ERR_NOT_FOUND;
    // QMA6100P: wake up and select +/-4 g, preserving unrelated register bits.
    uint8_t value = 0;
    if (ret == ESP_OK)
        ret = Read(0x11, &value, 1);
    if (ret == ESP_OK)
        ret = Write(0x11, value | 0x80);
    if (ret == ESP_OK)
        ret = Read(0x0F, &value, 1);
    if (ret == ESP_OK)
        ret = Write(0x0F, (value & 0xF0) | 0x02);
    if (ret != ESP_OK)
        Deinitialize();
    return ret;
}
bool ReadAccel(AccelSample& sample) {
    if (device == nullptr)
        return false;
    uint8_t data[6] = {};
    if (Read(0x01, data, sizeof(data)) != ESP_OK)
        return false;
    sample.x = (static_cast<int>(Decode(data)) / 4) * 1000 / 2048;
    sample.y = (static_cast<int>(Decode(data + 2)) / 4) * 1000 / 2048;
    sample.z = (static_cast<int>(Decode(data + 4)) / 4) * 1000 / 2048;
    return true;
}
}  // namespace Motion

temperature_sensor_handle_t temp_sensor = NULL;
static const st77916_lcd_init_cmd_t vendor_specific_init_yysj[] = {
    {0xF0, (uint8_t[]){0x28}, 1, 0},
    {0xF2, (uint8_t[]){0x28}, 1, 0},
    {0x73, (uint8_t[]){0xF0}, 1, 0},
    {0x7C, (uint8_t[]){0xD1}, 1, 0},
    {0x83, (uint8_t[]){0xE0}, 1, 0},
    {0x84, (uint8_t[]){0x61}, 1, 0},
    {0xF2, (uint8_t[]){0x82}, 1, 0},
    {0xF0, (uint8_t[]){0x00}, 1, 0},
    {0xF0, (uint8_t[]){0x01}, 1, 0},
    {0xF1, (uint8_t[]){0x01}, 1, 0},
    {0xB0, (uint8_t[]){0x56}, 1, 0},
    {0xB1, (uint8_t[]){0x4D}, 1, 0},
    {0xB2, (uint8_t[]){0x24}, 1, 0},
    {0xB4, (uint8_t[]){0x87}, 1, 0},
    {0xB5, (uint8_t[]){0x44}, 1, 0},
    {0xB6, (uint8_t[]){0x8B}, 1, 0},
    {0xB7, (uint8_t[]){0x40}, 1, 0},
    {0xB8, (uint8_t[]){0x86}, 1, 0},
    {0xBA, (uint8_t[]){0x00}, 1, 0},
    {0xBB, (uint8_t[]){0x08}, 1, 0},
    {0xBC, (uint8_t[]){0x08}, 1, 0},
    {0xBD, (uint8_t[]){0x00}, 1, 0},
    {0xC0, (uint8_t[]){0x80}, 1, 0},
    {0xC1, (uint8_t[]){0x10}, 1, 0},
    {0xC2, (uint8_t[]){0x37}, 1, 0},
    {0xC3, (uint8_t[]){0x80}, 1, 0},
    {0xC4, (uint8_t[]){0x10}, 1, 0},
    {0xC5, (uint8_t[]){0x37}, 1, 0},
    {0xC6, (uint8_t[]){0xA9}, 1, 0},
    {0xC7, (uint8_t[]){0x41}, 1, 0},
    {0xC8, (uint8_t[]){0x01}, 1, 0},
    {0xC9, (uint8_t[]){0xA9}, 1, 0},
    {0xCA, (uint8_t[]){0x41}, 1, 0},
    {0xCB, (uint8_t[]){0x01}, 1, 0},
    {0xD0, (uint8_t[]){0x91}, 1, 0},
    {0xD1, (uint8_t[]){0x68}, 1, 0},
    {0xD2, (uint8_t[]){0x68}, 1, 0},
    {0xF5, (uint8_t[]){0x00, 0xA5}, 2, 0},
    {0xDD, (uint8_t[]){0x4F}, 1, 0},
    {0xDE, (uint8_t[]){0x4F}, 1, 0},
    {0xF1, (uint8_t[]){0x10}, 1, 0},
    {0xF0, (uint8_t[]){0x00}, 1, 0},
    {0xF0, (uint8_t[]){0x02}, 1, 0},
    {0xE0,
     (uint8_t[]){0xF0, 0x0A, 0x10, 0x09, 0x09, 0x36, 0x35, 0x33, 0x4A, 0x29, 0x15, 0x15, 0x2E,
                 0x34},
     14, 0},
    {0xE1,
     (uint8_t[]){0xF0, 0x0A, 0x0F, 0x08, 0x08, 0x05, 0x34, 0x33, 0x4A, 0x39, 0x15, 0x15, 0x2D,
                 0x33},
     14, 0},
    {0xF0, (uint8_t[]){0x10}, 1, 0},
    {0xF3, (uint8_t[]){0x10}, 1, 0},
    {0xE0, (uint8_t[]){0x07}, 1, 0},
    {0xE1, (uint8_t[]){0x00}, 1, 0},
    {0xE2, (uint8_t[]){0x00}, 1, 0},
    {0xE3, (uint8_t[]){0x00}, 1, 0},
    {0xE4, (uint8_t[]){0xE0}, 1, 0},
    {0xE5, (uint8_t[]){0x06}, 1, 0},
    {0xE6, (uint8_t[]){0x21}, 1, 0},
    {0xE7, (uint8_t[]){0x01}, 1, 0},
    {0xE8, (uint8_t[]){0x05}, 1, 0},
    {0xE9, (uint8_t[]){0x02}, 1, 0},
    {0xEA, (uint8_t[]){0xDA}, 1, 0},
    {0xEB, (uint8_t[]){0x00}, 1, 0},
    {0xEC, (uint8_t[]){0x00}, 1, 0},
    {0xED, (uint8_t[]){0x0F}, 1, 0},
    {0xEE, (uint8_t[]){0x00}, 1, 0},
    {0xEF, (uint8_t[]){0x00}, 1, 0},
    {0xF8, (uint8_t[]){0x00}, 1, 0},
    {0xF9, (uint8_t[]){0x00}, 1, 0},
    {0xFA, (uint8_t[]){0x00}, 1, 0},
    {0xFB, (uint8_t[]){0x00}, 1, 0},
    {0xFC, (uint8_t[]){0x00}, 1, 0},
    {0xFD, (uint8_t[]){0x00}, 1, 0},
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xFF, (uint8_t[]){0x00}, 1, 0},
    {0x60, (uint8_t[]){0x40}, 1, 0},
    {0x61, (uint8_t[]){0x04}, 1, 0},
    {0x62, (uint8_t[]){0x00}, 1, 0},
    {0x63, (uint8_t[]){0x42}, 1, 0},
    {0x64, (uint8_t[]){0xD9}, 1, 0},
    {0x65, (uint8_t[]){0x00}, 1, 0},
    {0x66, (uint8_t[]){0x00}, 1, 0},
    {0x67, (uint8_t[]){0x00}, 1, 0},
    {0x68, (uint8_t[]){0x00}, 1, 0},
    {0x69, (uint8_t[]){0x00}, 1, 0},
    {0x6A, (uint8_t[]){0x00}, 1, 0},
    {0x6B, (uint8_t[]){0x00}, 1, 0},
    {0x70, (uint8_t[]){0x40}, 1, 0},
    {0x71, (uint8_t[]){0x03}, 1, 0},
    {0x72, (uint8_t[]){0x00}, 1, 0},
    {0x73, (uint8_t[]){0x42}, 1, 0},
    {0x74, (uint8_t[]){0xD8}, 1, 0},
    {0x75, (uint8_t[]){0x00}, 1, 0},
    {0x76, (uint8_t[]){0x00}, 1, 0},
    {0x77, (uint8_t[]){0x00}, 1, 0},
    {0x78, (uint8_t[]){0x00}, 1, 0},
    {0x79, (uint8_t[]){0x00}, 1, 0},
    {0x7A, (uint8_t[]){0x00}, 1, 0},
    {0x7B, (uint8_t[]){0x00}, 1, 0},
    {0x80, (uint8_t[]){0x48}, 1, 0},
    {0x81, (uint8_t[]){0x00}, 1, 0},
    {0x82, (uint8_t[]){0x06}, 1, 0},
    {0x83, (uint8_t[]){0x02}, 1, 0},
    {0x84, (uint8_t[]){0xD6}, 1, 0},
    {0x85, (uint8_t[]){0x04}, 1, 0},
    {0x86, (uint8_t[]){0x00}, 1, 0},
    {0x87, (uint8_t[]){0x00}, 1, 0},
    {0x88, (uint8_t[]){0x48}, 1, 0},
    {0x89, (uint8_t[]){0x00}, 1, 0},
    {0x8A, (uint8_t[]){0x08}, 1, 0},
    {0x8B, (uint8_t[]){0x02}, 1, 0},
    {0x8C, (uint8_t[]){0xD8}, 1, 0},
    {0x8D, (uint8_t[]){0x04}, 1, 0},
    {0x8E, (uint8_t[]){0x00}, 1, 0},
    {0x8F, (uint8_t[]){0x00}, 1, 0},
    {0x90, (uint8_t[]){0x48}, 1, 0},
    {0x91, (uint8_t[]){0x00}, 1, 0},
    {0x92, (uint8_t[]){0x0A}, 1, 0},
    {0x93, (uint8_t[]){0x02}, 1, 0},
    {0x94, (uint8_t[]){0xDA}, 1, 0},
    {0x95, (uint8_t[]){0x04}, 1, 0},
    {0x96, (uint8_t[]){0x00}, 1, 0},
    {0x97, (uint8_t[]){0x00}, 1, 0},
    {0x98, (uint8_t[]){0x48}, 1, 0},
    {0x99, (uint8_t[]){0x00}, 1, 0},
    {0x9A, (uint8_t[]){0x0C}, 1, 0},
    {0x9B, (uint8_t[]){0x02}, 1, 0},
    {0x9C, (uint8_t[]){0xDC}, 1, 0},
    {0x9D, (uint8_t[]){0x04}, 1, 0},
    {0x9E, (uint8_t[]){0x00}, 1, 0},
    {0x9F, (uint8_t[]){0x00}, 1, 0},
    {0xA0, (uint8_t[]){0x48}, 1, 0},
    {0xA1, (uint8_t[]){0x00}, 1, 0},
    {0xA2, (uint8_t[]){0x05}, 1, 0},
    {0xA3, (uint8_t[]){0x02}, 1, 0},
    {0xA4, (uint8_t[]){0xD5}, 1, 0},
    {0xA5, (uint8_t[]){0x04}, 1, 0},
    {0xA6, (uint8_t[]){0x00}, 1, 0},
    {0xA7, (uint8_t[]){0x00}, 1, 0},
    {0xA8, (uint8_t[]){0x48}, 1, 0},
    {0xA9, (uint8_t[]){0x00}, 1, 0},
    {0xAA, (uint8_t[]){0x07}, 1, 0},
    {0xAB, (uint8_t[]){0x02}, 1, 0},
    {0xAC, (uint8_t[]){0xD7}, 1, 0},
    {0xAD, (uint8_t[]){0x04}, 1, 0},
    {0xAE, (uint8_t[]){0x00}, 1, 0},
    {0xAF, (uint8_t[]){0x00}, 1, 0},
    {0xB0, (uint8_t[]){0x48}, 1, 0},
    {0xB1, (uint8_t[]){0x00}, 1, 0},
    {0xB2, (uint8_t[]){0x09}, 1, 0},
    {0xB3, (uint8_t[]){0x02}, 1, 0},
    {0xB4, (uint8_t[]){0xD9}, 1, 0},
    {0xB5, (uint8_t[]){0x04}, 1, 0},
    {0xB6, (uint8_t[]){0x00}, 1, 0},
    {0xB7, (uint8_t[]){0x00}, 1, 0},
    {0xB8, (uint8_t[]){0x48}, 1, 0},
    {0xB9, (uint8_t[]){0x00}, 1, 0},
    {0xBA, (uint8_t[]){0x0B}, 1, 0},
    {0xBB, (uint8_t[]){0x02}, 1, 0},
    {0xBC, (uint8_t[]){0xDB}, 1, 0},
    {0xBD, (uint8_t[]){0x04}, 1, 0},
    {0xBE, (uint8_t[]){0x00}, 1, 0},
    {0xBF, (uint8_t[]){0x00}, 1, 0},
    {0xC0, (uint8_t[]){0x10}, 1, 0},
    {0xC1, (uint8_t[]){0x47}, 1, 0},
    {0xC2, (uint8_t[]){0x56}, 1, 0},
    {0xC3, (uint8_t[]){0x65}, 1, 0},
    {0xC4, (uint8_t[]){0x74}, 1, 0},
    {0xC5, (uint8_t[]){0x88}, 1, 0},
    {0xC6, (uint8_t[]){0x99}, 1, 0},
    {0xC7, (uint8_t[]){0x01}, 1, 0},
    {0xC8, (uint8_t[]){0xBB}, 1, 0},
    {0xC9, (uint8_t[]){0xAA}, 1, 0},
    {0xD0, (uint8_t[]){0x10}, 1, 0},
    {0xD1, (uint8_t[]){0x47}, 1, 0},
    {0xD2, (uint8_t[]){0x56}, 1, 0},
    {0xD3, (uint8_t[]){0x65}, 1, 0},
    {0xD4, (uint8_t[]){0x74}, 1, 0},
    {0xD5, (uint8_t[]){0x88}, 1, 0},
    {0xD6, (uint8_t[]){0x99}, 1, 0},
    {0xD7, (uint8_t[]){0x01}, 1, 0},
    {0xD8, (uint8_t[]){0xBB}, 1, 0},
    {0xD9, (uint8_t[]){0xAA}, 1, 0},
    {0xF3, (uint8_t[]){0x01}, 1, 0},
    {0xF0, (uint8_t[]){0x00}, 1, 0},
    {0x21, (uint8_t[]){}, 0, 0},
    {0x11, (uint8_t[]){}, 0, 0},
    {0x00, (uint8_t[]){}, 0, 120},
};
float tsens_value;
class CyberVocat;

// Battery retries run only on its worker. Touch uses one checked transfer so
// a failed sample cannot synthesize a press/release or stall other callbacks.
static esp_err_t ReadPeripheralRegs(i2c_master_dev_handle_t device, uint8_t reg, uint8_t* data,
                                    size_t length, int attempts) {
    esp_err_t error = ESP_FAIL;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        error = i2c_master_transmit_receive(device, &reg, 1, data, length, 50);
        if (error == ESP_OK)
            return ESP_OK;
        if (error != ESP_ERR_TIMEOUT && error != ESP_ERR_INVALID_RESPONSE && error != ESP_FAIL)
            break;
        if (attempt + 1 < attempts)
            vTaskDelay(pdMS_TO_TICKS(10 << attempt));
    }
    return error;
}

class Charge : public I2cDevice {
public:
    static constexpr uint8_t kRegVoltage = 0x08;
    static constexpr uint8_t kRegBatteryStatus = 0x0A;
    static constexpr uint8_t kRegCurrent = 0x0C;
    static constexpr uint8_t kRegStateOfCharge = 0x2C;
    static constexpr uint8_t kRegAverageCurrent = 0x14;
    static constexpr int kChargingHoldCurrentMa = 5;
    static constexpr uint16_t kBatteryStatusDsg = BIT0;

    Charge(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {}

    bool ReadWord(uint8_t reg, uint16_t& value) {
        uint8_t data[2] = {0};
        const esp_err_t error = ReadPeripheralRegs(i2c_device_, reg, data, sizeof(data), 3);
        if (error != ESP_OK) {
            const int64_t now = esp_timer_get_time() / 1000;
            if (now >= next_error_log_ms_) {
                ESP_LOGW(TAG, "Battery read unavailable reg=0x%02x error=%s", reg,
                         esp_err_to_name(error));
                next_error_log_ms_ = now + 10000;
            }
            return false;
        }
        value = static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8);
        return true;
    }

    bool GetSnapshot(int& level, bool& charging, bool& discharging, int* voltage_mv = nullptr) {
        std::lock_guard<std::mutex> lock(sample_mutex_);
        const int64_t now = esp_timer_get_time() / 1000;
        if (!sample_valid_ || now - sample_at_ms_ > 10000)
            return false;
        level = level_;
        charging = charging_;
        discharging = discharging_;
        if (voltage_mv != nullptr)
            *voltage_mv = voltage_mv_;
        return true;
    }

    bool GaugeDisabled() const { return gauge_disabled_; }

    bool Update() {
        if (gauge_disabled_) {
            return false;
        }
        uint16_t level, status, voltage;
        // AverageCurrent/Current are still read (and discarded) so the gauge's
        // read sequence stays identical to the validated one.
        uint16_t average = 0, current = 0;
        if (!ReadWord(kRegStateOfCharge, level) || !ReadWord(kRegBatteryStatus, status) ||
            !ReadWord(kRegAverageCurrent, average) || !ReadWord(kRegCurrent, current) ||
            !ReadWord(kRegVoltage, voltage) || level > 100 || voltage < 2000 || voltage > 5000) {
            HandleReadFailure();
            return false;
        }
        consecutive_failures_ = 0;
        ESP_ERROR_CHECK(temperature_sensor_get_celsius(temp_sensor, &tsens_value));
        std::lock_guard<std::mutex> lock(sample_mutex_);
        level_ = level;
        voltage_mv_ = voltage;
        discharging_ = (status & kBatteryStatusDsg) != 0;
        // Charging is evidenced by DSG being clear plus net positive AverageCurrent.
        // Even a full battery on the charger sees the charge IC's maintenance current
        // (+2~10mA), while unplugged batteries always show net outflow (system load),
        // so a low signed threshold detects unplugging immediately at 100% SOC.
        charging_ = !discharging_ && static_cast<int16_t>(average) > kChargingHoldCurrentMa;
        sample_at_ms_ = esp_timer_get_time() / 1000;
        sample_valid_ = true;
        return true;
    }

    void HandleReadFailure() {
        ++consecutive_failures_;
        const int64_t now = esp_timer_get_time() / 1000;
        if (now >= next_reset_ms_) {
            next_reset_ms_ = now + 5000;
            ResetBus("charge read failed");
        }
        if (consecutive_failures_ >= kMaxConsecutiveFailures) {
            gauge_disabled_ = true;
            ESP_LOGW(TAG,
                     "Battery gauge disabled after %d failed reads; I2C bus left to the touch "
                     "controller",
                     consecutive_failures_);
        }
    }

private:
    static constexpr int kMaxConsecutiveFailures = 3;
    std::mutex sample_mutex_;
    int consecutive_failures_ = 0;
    int64_t next_reset_ms_ = 0;
    bool gauge_disabled_ = false;
    int level_ = 0;
    int voltage_mv_ = 0;
    bool charging_ = false;
    bool discharging_ = false;
    bool sample_valid_ = false;
    int64_t sample_at_ms_ = 0;
    int64_t next_error_log_ms_ = 0;
};

class Cst816s : public I2cDevice {
public:
    struct TouchPoint_t {
        int num = 0;
        int x = -1;
        int y = -1;
    };

    enum TouchEvent { TOUCH_NONE, TOUCH_PRESS, TOUCH_RELEASE, TOUCH_HOLD };

    Cst816s(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        read_buffer_ = new uint8_t[6];
        was_touched_ = false;
        press_count_ = 0;

        // Create touch interrupt semaphore
        touch_isr_mux_ = xSemaphoreCreateBinary();
        if (touch_isr_mux_ == NULL) {
            ESP_LOGE(TAG, "Failed to create touch semaphore");
        }
    }

    ~Cst816s() {
        delete[] read_buffer_;

        // Delete semaphore if it exists
        if (touch_isr_mux_ != NULL) {
            vSemaphoreDelete(touch_isr_mux_);
            touch_isr_mux_ = NULL;
        }
    }

    bool UpdateTouchPoint() {
        if (ReadPeripheralRegs(i2c_device_, 0x02, read_buffer_, 6, 1) != ESP_OK)
            return false;
        tp_.num = read_buffer_[0] & 0x0F;
        tp_.x = ((read_buffer_[1] & 0x0F) << 8) | read_buffer_[2];
        tp_.y = ((read_buffer_[3] & 0x0F) << 8) | read_buffer_[4];
        return true;
    }

    const TouchPoint_t& GetTouchPoint() { return tp_; }

    TouchEvent CheckTouchEvent() {
        bool is_touched = (tp_.num > 0);
        TouchEvent event = TOUCH_NONE;

        if (is_touched && !was_touched_) {
            // Press event (transition from not touched to touched)
            press_count_++;
            event = TOUCH_PRESS;
            ESP_LOGI(TAG, "TOUCH PRESS - count: %d, x: %d, y: %d", press_count_, tp_.x, tp_.y);
        } else if (!is_touched && was_touched_) {
            // Release event (transition from touched to not touched)
            event = TOUCH_RELEASE;
            ESP_LOGI(TAG, "TOUCH RELEASE - total presses: %d", press_count_);
        } else if (is_touched && was_touched_) {
            // Continuous touch (hold)
            event = TOUCH_HOLD;
            ESP_LOGD(TAG, "TOUCH HOLD - x: %d, y: %d", tp_.x, tp_.y);
        }

        // Update previous state
        was_touched_ = is_touched;
        return event;
    }

    int GetPressCount() const { return press_count_; }

    void ResetPressCount() { press_count_ = 0; }

    // Semaphore management methods
    SemaphoreHandle_t GetTouchSemaphore() { return touch_isr_mux_; }

    bool WaitForTouchEvent(TickType_t timeout = portMAX_DELAY) {
        if (touch_isr_mux_ != NULL) {
            return xSemaphoreTake(touch_isr_mux_, timeout) == pdTRUE;
        }
        return false;
    }

    void NotifyTouchEvent() {
        if (touch_isr_mux_ != NULL) {
            BaseType_t xHigherPriorityTaskWoken = pdFALSE;
            xSemaphoreGiveFromISR(touch_isr_mux_, &xHigherPriorityTaskWoken);
            portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
        }
    }

private:
    uint8_t* read_buffer_ = nullptr;
    TouchPoint_t tp_;

    // Touch state tracking
    bool was_touched_;
    int press_count_;

    // Touch interrupt semaphore
    SemaphoreHandle_t touch_isr_mux_;
};

class CyberVocat : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2c_bus_handle_t shared_i2c_bus_handle_ = nullptr;
    Cst816s* cst816s_ = nullptr;
    Charge* charge_ = nullptr;
    std::unique_ptr<Button> power_button_;
    bool power_key_armed_ = false;
    bool power_key_pressed_ = false;
    std::atomic<bool> power_off_requested_{false};
    cyberai::LowBatteryShutdown low_battery_shutdown_{
        LOW_BATTERY_SHUTDOWN_PERCENT, LOW_BATTERY_SHUTDOWN_MV, LOW_BATTERY_SHUTDOWN_CONFIRM_MS};
    TaskHandle_t power_off_task_handle_ = nullptr;
    Display* display_ = nullptr;
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
    std::unique_ptr<cyberai::DmaPanel> display_dma_panel_;
#endif
    PwmBacklight* backlight_ = nullptr;
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
    std::unique_ptr<cyberai::LvglSettings> settings_page_;
    esp_lcd_panel_handle_t lcd_panel_ = nullptr;
    esp_timer_handle_t screen_off_timer_ = nullptr;
    std::atomic<bool> screen_off_{false};
    uint8_t saved_brightness_ = 0;
#else
    lv_indev_t* touch_indev_ = nullptr;
    std::atomic<bool> touch_pressed_{false};
    std::atomic<int> touch_x_{0};
    std::atomic<int> touch_y_{0};
    esp_timer_handle_t screen_off_timer_ = nullptr;
    std::atomic<bool> screen_off_{false};
    uint8_t saved_brightness_ = 70;
    std::atomic<int> screen_off_minutes_{10};
#endif
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
    HomeStatusBar home_status_;
#endif
    TaskHandle_t charge_task_handle_ = nullptr;
    TaskHandle_t touch_task_handle_ = nullptr;
    TaskHandle_t imu_task_handle_ = nullptr;
    TaskHandle_t head_touch_task_handle_ = nullptr;
    esp_timer_handle_t emotion_reset_timer_ = nullptr;
    bool motion_ready_ = false;
    bool was_charging_ = false;
    bool battery_status_initialized_ = false;
    uint8_t low_battery_alert_mask_ = 0;
    int low_battery_plays_left_ = 0;
    int64_t next_low_battery_play_ms_ = 0;

    static void emotion_reset_timer_callback(void* arg) {
        auto* self = static_cast<CyberVocat*>(arg);
        if (self && self->display_ != nullptr) {
            self->display_->SetEmotion("neutral");
        }
    }

#if !CONFIG_USE_EMOTE_MESSAGE_STYLE
    static void touch_read_callback(lv_indev_t* indev, lv_indev_data_t* data) {
        auto* self = static_cast<CyberVocat*>(lv_indev_get_user_data(indev));
        if (self == nullptr) {
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
        data->point.x = self->touch_x_.load();
        data->point.y = self->touch_y_.load();
        data->state = self->touch_pressed_.load() ? LV_INDEV_STATE_PRESSED
                                                  : LV_INDEV_STATE_RELEASED;
    }

    void ArmScreenOffTimerDefault() {
        if (screen_off_timer_ == nullptr) {
            return;
        }
        esp_timer_stop(screen_off_timer_);
        const int minutes = screen_off_minutes_.load();
        if (minutes <= 0 || screen_off_.load()) {
            return;
        }
        esp_timer_start_once(screen_off_timer_, static_cast<uint64_t>(minutes) * 60ULL * 1000000ULL);
    }

    static void screen_off_timer_callback_default(void* arg) {
        auto* self = static_cast<CyberVocat*>(arg);
        if (self != nullptr) {
            self->EnterScreenOffDefault();
        }
    }

    void EnterScreenOffDefault() {
        if (screen_off_.load()) {
            return;
        }
        auto* display = static_cast<CyberVocatDisplay*>(display_);
        const auto state = Application::GetInstance().GetDeviceState();
        if ((display != nullptr && display->IsSettingBoxOpen()) ||
            state == kDeviceStateListening || state == kDeviceStateSpeaking ||
            IsInWifiConfigMode()) {
            ArmScreenOffTimerDefault();
            return;
        }
        screen_off_.store(true);
        if (backlight_ != nullptr) {
            saved_brightness_ = backlight_->brightness();
            backlight_->SetBrightness(0, false);
        }
        ESP_LOGI(TAG, "Screen off after %d min idle", screen_off_minutes_.load());
    }

    void WakeScreenDefault() {
        if (!screen_off_.load()) {
            ArmScreenOffTimerDefault();
            return;
        }
        screen_off_.store(false);
        if (backlight_ != nullptr) {
            const uint8_t level = saved_brightness_ >= 5 ? saved_brightness_ : 70;
            backlight_->SetBrightness(level, false);
        }
        ESP_LOGI(TAG, "Screen on");
        ArmScreenOffTimerDefault();
    }
#endif

    void ShowTemporaryEmotion(const char* emotion, uint32_t duration_ms) {
        if (display_ == nullptr || emotion == nullptr) {
            return;
        }
        display_->SetEmotion(emotion);
        if (emotion_reset_timer_ != nullptr) {
            esp_timer_stop(emotion_reset_timer_);
            esp_timer_start_once(emotion_reset_timer_,
                                 static_cast<uint64_t>(duration_ms) * 1000ULL);
        }
    }

    void ShowHappyTouchFeedback() {
        static int64_t s_last_us = 0;
        constexpr int64_t kCooldownUs = 1200000;
        const int64_t now = esp_timer_get_time();
        if ((now - s_last_us) < kCooldownUs) {
            return;
        }
        s_last_us = now;
        ShowTemporaryEmotion("happy", 2000);
    }

    void PlayBatteryEmotion(const char* emotion, uint32_t duration_ms) {
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        if (display_ == nullptr || emotion == nullptr) {
            return;
        }
        if (display_->InsertAnimDialog(emotion, duration_ms)) {
            return;
        }
#endif
        ShowTemporaryEmotion(emotion, duration_ms);
    }

    void StartLowBatteryAlertSequence() {
        constexpr int kMaxPlays = 3;
        constexpr int64_t kIntervalMs = 5 * 60 * 1000;

        low_battery_plays_left_ = kMaxPlays - 1;
        next_low_battery_play_ms_ = (esp_timer_get_time() / 1000) + kIntervalMs;
        PlayBatteryEmotion("low_battery", 4000);
    }

    void HandleBatteryEmotions() {
        if (charge_ == nullptr) {
            return;
        }

        int level;
        bool charging, discharging;
        if (!charge_->GetSnapshot(level, charging, discharging))
            return;
        if (!battery_status_initialized_) {
            was_charging_ = charging;
            battery_status_initialized_ = true;
        }

        if (charging && !was_charging_) {
            PlayBatteryEmotion("battery_connected", 4000);
            low_battery_alert_mask_ = 0;
            low_battery_plays_left_ = 0;
            next_low_battery_play_ms_ = 0;
        }
        was_charging_ = charging;

        if (charging) {
            return;
        }

        if (level > 12) {
            low_battery_alert_mask_ = 0;
            low_battery_plays_left_ = 0;
            next_low_battery_play_ms_ = 0;
            return;
        }

        const int64_t now_ms = esp_timer_get_time() / 1000;
        if (low_battery_plays_left_ > 0 && now_ms >= next_low_battery_play_ms_) {
            PlayBatteryEmotion("low_battery", 4000);
            low_battery_plays_left_--;
            if (low_battery_plays_left_ > 0) {
                next_low_battery_play_ms_ = now_ms + 5 * 60 * 1000;
            }
        }

        if (level <= 5 && (low_battery_alert_mask_ & 0x02) == 0) {
            low_battery_alert_mask_ |= 0x02;
            StartLowBatteryAlertSequence();
            return;
        }

        if (level <= 10 && (low_battery_alert_mask_ & 0x01) == 0) {
            low_battery_alert_mask_ |= 0x01;
            StartLowBatteryAlertSequence();
        }
    }

    void CheckLowBatteryShutdown(bool healthy) {
        if (power_off_requested_.load()) {
            return;
        }
        int level = 0;
        int voltage_mv = 0;
        bool charging = false;
        bool discharging = false;
        const bool valid = healthy && charge_ != nullptr &&
                           charge_->GetSnapshot(level, charging, discharging, &voltage_mv);
        if (low_battery_shutdown_.Update(valid, level, voltage_mv, charging, discharging,
                                         esp_timer_get_time() / 1000)) {
            ESP_LOGW(TAG, "Empty battery confirmed: %d%%, %d mV; requesting power off", level,
                     voltage_mv);
            RequestPowerOff();
        }
    }

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
    void UpdateHomeStatusBar() {
        if (display_ == nullptr) {
            return;
        }
        auto* emote_display = static_cast<emote::EmoteDisplay*>(display_);
        emote_handle_t handle = emote_display->GetEmoteHandle();
        if (handle == nullptr) {
            return;  // assets not loaded yet; the next battery tick will retry
        }
        auto& wifi = WifiManager::GetInstance();
        int level = 0;
        bool charging = false, discharging = false;
        if (charge_ != nullptr && !charge_->GetSnapshot(level, charging, discharging)) {
            level = -1;  // gauge unavailable; leave the last drawn icon as-is
        }
        home_status_.Update(handle, wifi.IsConnected(), wifi.IsConfigMode(), level, charging);
    }
#endif

    static void battery_task(void* arg) {
        auto* self = static_cast<CyberVocat*>(arg);
        while (true) {
            bool healthy = false;
            if (self != nullptr && self->charge_ != nullptr) {
                healthy = self->charge_->Update();
                self->CheckLowBatteryShutdown(healthy);
                if (healthy && !self->power_off_requested_.load())
                    self->HandleBatteryEmotions();
            }
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
            self->UpdateHomeStatusBar();
#endif
            vTaskDelay(pdMS_TO_TICKS(healthy ? 2000 : 5000));
        }
    }

    static void imu_event_task(void* arg) {
        auto* self = static_cast<CyberVocat*>(arg);
        if (self == nullptr || !self->motion_ready_) {
            vTaskDelete(NULL);
            return;
        }

        Motion::AccelSample prev;
        Motion::AccelSample cur;
        bool has_prev = false;
        int64_t last_shake_ms = 0;
        constexpr int kShakeDeltaThreshold = 2000;
        constexpr int64_t kShakeCooldownMs = 2000;
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        constexpr int kPickUpDeltaThreshold = 1000;
#endif

        while (true) {
            if (Motion::ReadAccel(cur)) {
                if (has_prev) {
                    int dx = abs(static_cast<int>(cur.x) - static_cast<int>(prev.x));
                    int dy = abs(static_cast<int>(cur.y) - static_cast<int>(prev.y));
                    int dz = abs(static_cast<int>(cur.z) - static_cast<int>(prev.z));
                    int shake_score = dx + dy + dz;

                    int64_t now_ms = esp_timer_get_time() / 1000;
                    if (shake_score > kShakeDeltaThreshold &&
                        (now_ms - last_shake_ms) > kShakeCooldownMs) {
                        last_shake_ms = now_ms;
                        // "dizzy/nauseated" are not guaranteed in current assets, use supported
                        // fallback.
                        Application::GetInstance().Schedule(
                            [self]() { self->ShowTemporaryEmotion("confused", 1800); });
                    }
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
                    // Picking the device up wakes a blanked screen.
                    if (self->screen_off_.load() && shake_score > kPickUpDeltaThreshold) {
                        Application::GetInstance().Schedule([self]() { self->WakeScreen(); });
                    }
#endif
                }
                prev = cur;
                has_prev = true;
            }
            vTaskDelay(pdMS_TO_TICKS(80));
        }
    }

    void InitializeI2c() {
        i2c_config_t i2c_cfg = {
            .mode = I2C_MODE_MASTER,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .sda_pullup_en = true,
            .scl_pullup_en = true,
            .master =
                {
                    .clk_speed = 400000,
                },
            .clk_flags = 0,
        };
        shared_i2c_bus_handle_ = i2c_bus_create(I2C_NUM_0, &i2c_cfg);
        if (!shared_i2c_bus_handle_) {
            ESP_LOGE(TAG, "Failed to create shared I2C bus");
            ESP_ERROR_CHECK(ESP_FAIL);
        }
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0) && !CONFIG_I2C_BUS_BACKWARD_CONFIG
        i2c_bus_ = i2c_bus_get_internal_bus_handle(shared_i2c_bus_handle_);
#else
#error "ESP-VoCat board requires i2c_bus_get_internal_bus_handle() support"
#endif
        if (!i2c_bus_) {
            ESP_LOGE(TAG, "Failed to get I2C master handle");
            ESP_ERROR_CHECK(ESP_FAIL);
        }

        temperature_sensor_config_t temp_sensor_config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 50);
        ESP_ERROR_CHECK(temperature_sensor_install(&temp_sensor_config, &temp_sensor));
        ESP_ERROR_CHECK(temperature_sensor_enable(temp_sensor));
    }
    static void touch_isr_callback(void* arg) {
        Cst816s* touchpad = static_cast<Cst816s*>(arg);
        if (touchpad != nullptr) {
            touchpad->NotifyTouchEvent();
        }
    }

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
    // Screen blanking: one idle timeout, restarted by every touch and by leaving the settings
    // page. Blanking also suspends emote rendering, so a dark screen costs no CPU.
    void ArmScreenOffTimer() {
        if (screen_off_timer_ == nullptr) {
            return;
        }
        esp_timer_stop(screen_off_timer_);
        if (screen_off_.load() || settings_page_ == nullptr) {
            return;
        }
        // The settings page is a foreground activity, never blank it under the user's finger.
        if (settings_page_->IsOpen()) {
            return;
        }
        const int minutes = settings_page_->ScreenOffMinutes();
        if (minutes <= 0) {
            return;
        }
        esp_timer_start_once(screen_off_timer_,
                             static_cast<uint64_t>(minutes) * 60ULL * 1000000ULL);
    }

    static void screen_off_timer_callback(void* arg) {
        auto* self = static_cast<CyberVocat*>(arg);
        if (self != nullptr) {
            self->EnterScreenOff();
        }
    }

    void EnterScreenOff() {
        if (screen_off_.load()) {
            return;
        }
        const auto state = Application::GetInstance().GetDeviceState();
        if (state == kDeviceStateListening || state == kDeviceStateSpeaking ||
            IsInWifiConfigMode()) {
            // Someone is using the device (or the screen shows the setup QR code): try later.
            ArmScreenOffTimer();
            return;
        }
        screen_off_.store(true);
        if (backlight_ != nullptr) {
            saved_brightness_ = backlight_->brightness();
            backlight_->SetBrightness(0, false);
        }
        if (lcd_panel_ != nullptr) {
            esp_lcd_panel_disp_on_off(lcd_panel_, false);
        }
        emote::SetPanelSuspended(true);
        ESP_LOGI(TAG, "Screen off after %d min idle",
                 settings_page_ != nullptr ? settings_page_->ScreenOffMinutes() : 0);
    }

    void WakeScreen() {
        if (!screen_off_.load()) {
            return;
        }
        screen_off_.store(false);
        if (lcd_panel_ != nullptr) {
            esp_lcd_panel_disp_on_off(lcd_panel_, true);
        }
        emote::SetPanelSuspended(false);
        if (display_ != nullptr) {
            static_cast<emote::EmoteDisplay*>(display_)->RefreshAll();
        }
        if (backlight_ != nullptr) {
            const uint8_t level = saved_brightness_ >= 5 ? saved_brightness_ : 70;
            backlight_->SetBrightness(level, false);
        }
        ESP_LOGI(TAG, "Screen on");
        ArmScreenOffTimer();
    }
#endif

    static void touch_event_task(void* arg) {
        auto* self = static_cast<CyberVocat*>(arg);
        if (self == nullptr || self->cst816s_ == nullptr) {
            ESP_LOGE(TAG, "Invalid touchpad pointer in touch_event_task");
            vTaskDelete(NULL);
            return;
        }
        Cst816s* touchpad = self->cst816s_;
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        auto& app = Application::GetInstance();
        auto& board = (CyberVocat&)Board::GetInstance();

        constexpr int64_t kHoldMaxMs = 5000;
        // Thresholds for the only gestures that still exist on the closed page: pull down to
        // open it, double tap to talk, swipe up to close it.
        constexpr int kPullDownDy = 70;
        constexpr int kPullDownStartY = 120;
        constexpr int kSwipeUpDy = 70;
        constexpr int kTapSlop = 24;
        constexpr int64_t kTapMaxMs = 700;
        constexpr int64_t kDoubleTapMs = 380;
        constexpr int kDoubleTapSlop = 30;

        // Tap bookkeeping for double-tap recognition: a single tap is deliberately inert now,
        // it was the main cause of accidental interrupts.
        int64_t last_tap_ms = 0;
        int last_tap_x = 0;
        int last_tap_y = 0;

        while (true) {
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
            if (self->screen_off_.load()) {
                // A blank screen wakes on the next touch, and that touch is consumed by waking:
                // it must not also start a conversation or open the settings page.
                touchpad->WaitForTouchEvent();
                touchpad->UpdateTouchPoint();
                touchpad->CheckTouchEvent();
                self->WakeScreen();
                continue;
            }
            auto* page = self->settings_page_.get();
            // Hide() is non-blocking: drive the hand-back here until the render task has stopped
            // and the panel is given back to emote. Never feed touches to a page being torn down.
            // IsOpen() is also true while CLOSING, so this check must come first.
            if (page != nullptr && page->IsClosing()) {
                page->Pump();
                // The panel hand-back just completed: arm the screen-off timer now that the page
                // is really CLOSED. Hide() is non-blocking, so the call made right after Hide()
                // saw IsOpen()==true (CLOSING) and correctly did nothing.
                if (!page->IsOpen()) {
                    self->ArmScreenOffTimer();
                }
                // Pump() is a no-op until the render task has actually exited; yield so the
                // spin does not starve that task (it is pinned to the other core, but the
                // panel teardown and scheduler still need a fair run).
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            if (page != nullptr && page->IsOpen()) {
                // The page owns the screen: every touch is forwarded to it. The wait carries a
                // timeout so a close request raised by the page itself (button, idle timer) is
                // still serviced while nobody is touching.
                bool swipe_up = false;
                if (touchpad->WaitForTouchEvent(pdMS_TO_TICKS(100)) &&
                    touchpad->UpdateTouchPoint()) {
                    const auto event = touchpad->CheckTouchEvent();
                    if (event == Cst816s::TOUCH_PRESS) {
                        const auto& press = touchpad->GetTouchPoint();
                        const int start_x = press.x;
                        const int start_y = press.y;
                        int last_x = start_x;
                        int last_y = start_y;
                        int read_failures = 0;
                        const int64_t press_ms = esp_timer_get_time() / 1000;
                        // Take the marks BEFORE changing the sample: a read landing between the
                        // mark and the feed then counts as the sample we are waiting for.
                        const uint32_t read_mark = page->InputReadCount();
                        page->FeedTouch(true, last_x, last_y);
                        // Press and release with no lv_timer_handler() in between makes LVGL
                        // miss the tap entirely. Wait for at least one read of the pressed state
                        // before lifting, so buttons and sliders actually respond.
                        page->WaitForInputRead(read_mark, 50);

                        // A drag only moves the contact, it does not raise new INT events, so
                        // the position is sampled here while the finger stays down.
                        while (true) {
                            vTaskDelay(pdMS_TO_TICKS(15));
                            if (!touchpad->UpdateTouchPoint()) {
                                // Shared I2C occasionally stalls. A failed read is not a release:
                                // keep the last point and give up only after a hard deadline.
                                ++read_failures;
                                if (esp_timer_get_time() / 1000 - press_ms > kHoldMaxMs) {
                                    break;
                                }
                                continue;
                            }
                            if (touchpad->CheckTouchEvent() != Cst816s::TOUCH_HOLD) {
                                break;
                            }
                            const auto& point = touchpad->GetTouchPoint();
                            last_x = point.x;
                            last_y = point.y;
                            page->FeedTouch(true, last_x, last_y);
                        }
                        if (read_failures > 0) {
                            ESP_LOGW(TAG,
                                     "Page gesture survived %d failed touch reads", read_failures);
                        }
                        const uint32_t release_mark = page->InputReadCount();
                        page->FeedTouch(false, last_x, last_y);
                        // Likewise make sure the release is sampled before handing the panel
                        // back, otherwise the next page open can inherit a stuck pressed state.
                        page->WaitForInputRead(release_mark, 50);

                        const int dx = last_x - start_x;
                        const int adx = dx < 0 ? -dx : dx;
                        const int dy_up = start_y - last_y;
                        swipe_up = dy_up > kSwipeUpDy && dy_up > adx;
                    } else if (event == Cst816s::TOUCH_RELEASE) {
                        page->FeedTouch(false, 0, 0);
                    }
                }
                // The page only raises the request; the NVS write happens here because the
                // LVGL task stack is too small to hold a flash write.
                page->HandlePendingCommits();
                if (page->ConsumeWifiRequest()) {
                    ESP_LOGI(TAG, "Wi-Fi config requested from the settings page");
                    page->Hide();
                    board.EnterWifiConfigMode();
                } else if (swipe_up || page->ConsumeCloseRequest()) {
                    page->Hide();
                }
                // Arm only once the page is closed: it keeps the screen lit while open.
                self->ArmScreenOffTimer();
                continue;
            }
#endif
            if (!touchpad->WaitForTouchEvent()) {
                continue;
            }
            ESP_LOGD(TAG, "Touch event, TP_PIN_NUM_INT: %d", gpio_get_level(TP_PIN_NUM_INT));
            if (!touchpad->UpdateTouchPoint()) {
                continue;
            }
            if (touchpad->CheckTouchEvent() != Cst816s::TOUCH_PRESS) {
                continue;
            }

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
            const auto& press = touchpad->GetTouchPoint();
            const int start_x = press.x;
            const int start_y = press.y;
            int last_x = start_x;
            int last_y = start_y;
#endif
            int read_failures = 0;
            const int64_t press_ms = esp_timer_get_time() / 1000;
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
            // Any interaction postpones the idle screen-off.
            self->ArmScreenOffTimer();
#endif

            while (true) {
                vTaskDelay(pdMS_TO_TICKS(15));
                if (!touchpad->UpdateTouchPoint()) {
                    // A failed read is not a release. The shared I2C bus stalls for a few
                    // hundred milliseconds now and then, and treating that as a lift-off turned
                    // every drag into a tap and dropped the gesture outright. Keep the last known
                    // position and only give up if the contact never reports again.
                    ++read_failures;
                    if (esp_timer_get_time() / 1000 - press_ms > kHoldMaxMs) {
                        break;
                    }
                    continue;
                }
                if (touchpad->CheckTouchEvent() != Cst816s::TOUCH_HOLD) {
                    break;
                }
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
                const auto& point = touchpad->GetTouchPoint();
                last_x = point.x;
                last_y = point.y;
#endif
            }
            if (read_failures > 0) {
                ESP_LOGW(TAG, "Gesture survived %d failed touch reads", read_failures);
            }

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
            const int64_t release_ms = esp_timer_get_time() / 1000;
            const int dx = last_x - start_x;
            const int dy = last_y - start_y;
            const int adx = dx < 0 ? -dx : dx;
            const int ady = dy < 0 ? -dy : dy;

            if (page != nullptr) {
                if (dy > kPullDownDy && dy > adx && start_y < kPullDownStartY) {
                    if (page->Show()) {
                        ESP_LOGI(TAG, "Pull down, settings page opened");
                    }
                    last_tap_ms = 0;
                    continue;
                }
                if (adx > kTapSlop || ady > kTapSlop || release_ms - press_ms > kTapMaxMs) {
                    last_tap_ms = 0;
                    continue;
                }
                if (last_tap_ms != 0 && release_ms - last_tap_ms < kDoubleTapMs &&
                    (start_x - last_tap_x < kDoubleTapSlop) &&
                    (last_tap_x - start_x < kDoubleTapSlop) &&
                    (start_y - last_tap_y < kDoubleTapSlop) &&
                    (last_tap_y - start_y < kDoubleTapSlop)) {
                    last_tap_ms = 0;
                    ESP_LOGI(TAG, "Double tap, toggling chat");
                    app.ToggleChatState();
                    continue;
                }
                last_tap_ms = release_ms;
                last_tap_x = start_x;
                last_tap_y = start_y;
                // A lone tap only enters Wi-Fi configuration, and only while the device has no
                // network at all; otherwise it does nothing.
                if (app.GetDeviceState() == kDeviceStateStarting) {
                    board.EnterWifiConfigMode();
                }
                continue;
            }
#endif
            // Without the settings page there is nothing to draw it on; keep the legacy tap so
            // the device stays usable in that degraded case.
            if (app.GetDeviceState() == kDeviceStateStarting) {
                board.EnterWifiConfigMode();
            } else {
                app.ToggleChatState();
            }
        }
#else
        while (true) {
            const bool pressed = self->touch_pressed_.load();
            if (!pressed && !touchpad->WaitForTouchEvent(pdMS_TO_TICKS(50))) {
                continue;
            }
            if (!touchpad->UpdateTouchPoint()) {
                vTaskDelay(pdMS_TO_TICKS(15));
                continue;
            }
            const auto& point = touchpad->GetTouchPoint();
            self->touch_x_.store(point.x);
            self->touch_y_.store(point.y);
            self->touch_pressed_.store(point.num > 0);
            if (point.num > 0) {
                vTaskDelay(pdMS_TO_TICKS(15));
            }
        }
#endif
    }

    void InitializeCharge() {
        charge_ = new Charge(i2c_bus_, 0x55);
        xTaskCreatePinnedToCore(battery_task, "batteryTask", 3 * 1024, this, 6,
                                &charge_task_handle_, 0);
    }

    void InitializeCst816sTouchPad() {
        cst816s_ = new Cst816s(i2c_bus_, 0x15);

#if !CONFIG_USE_EMOTE_MESSAGE_STYLE
        {
            DisplayLockGuard lock(display_);
            touch_indev_ = lv_indev_create();
            lv_indev_set_type(touch_indev_, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(touch_indev_, &CyberVocat::touch_read_callback);
            lv_indev_set_user_data(touch_indev_, this);
        }
#endif

        xTaskCreatePinnedToCore(touch_event_task, "touch_task", 5 * 1024, this, 5,
                                &touch_task_handle_, 1);

        const gpio_config_t int_gpio_config = {.pin_bit_mask = (1ULL << TP_PIN_NUM_INT),
                                               .mode = GPIO_MODE_INPUT,
                                               // .intr_type = GPIO_INTR_NEGEDGE
                                               .intr_type = GPIO_INTR_ANYEDGE};
        gpio_config(&int_gpio_config);
        gpio_install_isr_service(0);
        gpio_intr_enable(TP_PIN_NUM_INT);
        gpio_isr_handler_add(TP_PIN_NUM_INT, CyberVocat::touch_isr_callback, cst816s_);
    }

    void InitializeMotion() {
        esp_err_t ret = Motion::Initialize(i2c_bus_);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Motion sensor unavailable, shake feedback disabled: %s",
                     esp_err_to_name(ret));
            return;
        }
        motion_ready_ = true;
        ESP_ERROR_CHECK(xTaskCreatePinnedToCore(imu_event_task, "motion", 4096, this, 4,
                                                &imu_task_handle_, 1) == pdPASS
                            ? ESP_OK
                            : ESP_ERR_NO_MEM);
    }

    static void head_touch_task(void* arg) {
        auto* self = static_cast<CyberVocat*>(arg);
        int stable = gpio_get_level(HEAD_TOUCH_GPIO);
        int previous = stable;
        int count = 0;
        while (true) {
            const int level = gpio_get_level(HEAD_TOUCH_GPIO);
            count = level == previous ? count + 1 : 1;
            previous = level;
            if (count >= 3) {
                count = 3;
                if (level != stable && level == HEAD_TOUCH_ACTIVE_LEVEL) {
                    Application::GetInstance().Schedule(
                        [self]() { self->ShowHappyTouchFeedback(); });
                }
                stable = level;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }

    void InitializeHeadTouch() {
        gpio_config_t config = {};
        config.pin_bit_mask = 1ULL << HEAD_TOUCH_GPIO;
        config.mode = GPIO_MODE_INPUT;
        ESP_ERROR_CHECK(gpio_config(&config));
        ESP_ERROR_CHECK(xTaskCreatePinnedToCore(head_touch_task, "head_touch", 3072, this, 3,
                                                &head_touch_task_handle_, 1) == pdPASS
                            ? ESP_OK
                            : ESP_ERR_NO_MEM);
    }

    static void power_off_task(void* arg) {
        ESP_LOGI(TAG, "Power off requested");
        ESP_ERROR_CHECK(gpio_set_level(PG2_HOLD_GPIO, PG2_HOLD_ACTIVE_LEVEL));
        vTaskDelay(pdMS_TO_TICKS(PG2_POWER_OFF_PULSE_MS));
        ESP_ERROR_CHECK(gpio_set_level(PG2_HOLD_GPIO, PG2_RUNNING_LEVEL));
        // A USB/debug supply may keep the MCU alive. Do not restart or repeat the pulse.
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    void RequestPowerOff() {
        if (power_off_requested_.exchange(true)) {
            return;
        }
        if (xTaskCreate(power_off_task, "power_off", 3072, nullptr, 5, &power_off_task_handle_) !=
            pdPASS) {
            power_off_requested_.store(false);
            ESP_LOGW(TAG, "Power-off task creation failed; another request can retry");
        }
    }

    void InitializePowerKey() {
        power_button_ = std::make_unique<Button>(
            PG1_POWER_KEY_GPIO, PG1_POWER_KEY_ACTIVE_LEVEL == 1, POWER_KEY_LONG_PRESS_MS);
        // The press that powered the board must be released before accepting a new press.
        power_key_armed_ = gpio_get_level(PG1_POWER_KEY_GPIO) != PG1_POWER_KEY_ACTIVE_LEVEL;
        power_button_->OnPressDown([this]() { power_key_pressed_ = power_key_armed_; });
        power_button_->OnPressUp([this]() {
            power_key_pressed_ = false;
            if (!power_key_armed_) {
                power_key_armed_ = true;
                return;
            }
        });
        power_button_->OnLongPress([this]() {
            if (power_key_armed_ && power_key_pressed_) {
                RequestPowerOff();
            }
        });
    }

    void InitializePower() {
        // Preset the latch before enabling output: v2.0 must hold high; v2.1 must stay low.
        ESP_ERROR_CHECK(gpio_set_level(PG2_HOLD_GPIO, PG2_RUNNING_LEVEL));
        gpio_config_t config = {};
        config.pin_bit_mask = 1ULL << PG2_HOLD_GPIO;
        config.mode = GPIO_MODE_OUTPUT;
        ESP_ERROR_CHECK(gpio_config(&config));

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        // Hide uninitialized LCD RAM as soon as the firmware takes over the power latch.
        ESP_ERROR_CHECK(
            gpio_set_level(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT ? 1 : 0));
        config.pin_bit_mask = 1ULL << DISPLAY_BACKLIGHT_PIN;
        ESP_ERROR_CHECK(gpio_config(&config));
#endif

        // Keep the unused 4G module and speaking indicator off in this Wi-Fi baseline.
        ESP_ERROR_CHECK(gpio_set_level(ML307_EN_PIN, 0));
        ESP_ERROR_CHECK(gpio_set_level(SPEAKING_LED_GPIO, 1));
        config.pin_bit_mask = (1ULL << ML307_EN_PIN) | (1ULL << SPEAKING_LED_GPIO);
        ESP_ERROR_CHECK(gpio_config(&config));
    }

    void InitializeSpi() {
        const spi_bus_config_t bus_config = TAIJIPI_ST77916_PANEL_BUS_QSPI_CONFIG(
            QSPI_PIN_NUM_LCD_PCLK, QSPI_PIN_NUM_LCD_DATA0, QSPI_PIN_NUM_LCD_DATA1,
            QSPI_PIN_NUM_LCD_DATA2, QSPI_PIN_NUM_LCD_DATA3, QSPI_LCD_H_RES * 80 * sizeof(uint16_t));
        ESP_ERROR_CHECK(spi_bus_initialize(QSPI_LCD_HOST, &bus_config, SPI_DMA_CH_AUTO));
    }

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
    static void ClearDisplayToBlack(esp_lcd_panel_handle_t panel) {
        constexpr int lines = 8;
        auto* black = static_cast<uint16_t*>(heap_caps_calloc(
            DISPLAY_WIDTH * lines, sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
        ESP_ERROR_CHECK(black ? ESP_OK : ESP_ERR_NO_MEM);
        for (int y = 0; y < DISPLAY_HEIGHT; y += lines) {
            const int end = y + lines < DISPLAY_HEIGHT ? y + lines : DISPLAY_HEIGHT;
            ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, 0, y, DISPLAY_WIDTH, end, black));
        }
        // ST77916 sends DISPON through SPI tx_param, which drains all queued color
        // transfers first. Keep the black buffer alive until this command completes.
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
        heap_caps_free(black);
        ESP_LOGI(TAG, "Boot display cleared to black");
    }
#endif

    void InitializeSt77916Display() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = QSPI_PIN_NUM_LCD_CS;
        io_config.dc_gpio_num = GPIO_NUM_NC;
        io_config.spi_mode = 0;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 32;
        io_config.lcd_param_bits = 8;
        io_config.flags.quad_mode = true;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)QSPI_LCD_HOST,
                                                 &io_config, &panel_io));
        st77916_vendor_config_t vendor_config = {
            .init_cmds = vendor_specific_init_yysj,
            .init_cmds_size = sizeof(vendor_specific_init_yysj) / sizeof(st77916_lcd_init_cmd_t),
            .flags =
                {
                    .use_qspi_interface = 1,
                },
        };
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = QSPI_PIN_NUM_LCD_RST;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = QSPI_LCD_BIT_PER_PIXEL;
        panel_config.flags.reset_active_high = false;
        panel_config.vendor_config = &vendor_config;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st77916(panel_io, &panel_config, &panel));

        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        lcd_panel_ = panel;
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, false));
#else
        esp_lcd_panel_disp_on_off(panel, true);
#endif
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        ClearDisplayToBlack(panel);
        // Match the shared renderer's 16-row regions without changing its configuration.
        constexpr size_t dma_bytes = DISPLAY_WIDTH * 16 * sizeof(uint16_t);
        display_dma_panel_ = std::make_unique<cyberai::DmaPanel>(panel, dma_bytes);
        ESP_ERROR_CHECK(display_dma_panel_->Initialize());
        ESP_LOGI(TAG, "LCD DMA staging buffer: %zu bytes (internal)", dma_bytes);
        display_ = new emote::EmoteDisplay(display_dma_panel_.get(), panel_io, DISPLAY_WIDTH,
                                           DISPLAY_HEIGHT);
#else
        auto* display = new CyberVocatDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                              DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                              DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
        display_ = display;
        display->SetConfigModeHandler([this]() { EnterWifiConfigMode(); });
        display->SetShutdownHandler([this]() { RequestPowerOff(); });
        display->SetWakeHandler([this]() { WakeScreenDefault(); });
        display->SetScreenOffHandler([this](int minutes) {
            screen_off_minutes_.store(minutes);
            ArmScreenOffTimerDefault();
        });
#endif
        backlight_ = new PwmBacklight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        backlight_->RestoreBrightness();

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        auto* emote_display = static_cast<emote::EmoteDisplay*>(display_);
        settings_page_ = std::make_unique<cyberai::LvglSettings>(
            display_dma_panel_.get(), emote_display, backlight_, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        if (!settings_page_->Initialize()) {
            ESP_LOGW(TAG, "Settings page unavailable, falling back to the plain tap");
            settings_page_.reset();
        }
#endif
    }

public:
    ~CyberVocat() {
        power_button_.reset();
        if (power_off_task_handle_ != nullptr) {
            vTaskDelete(power_off_task_handle_);
        }
        // Stop tasks
        if (charge_task_handle_ != nullptr) {
            vTaskDelete(charge_task_handle_);
        }
        if (touch_task_handle_ != nullptr) {
            vTaskDelete(touch_task_handle_);
        }
        if (imu_task_handle_ != nullptr) {
            vTaskDelete(imu_task_handle_);
        }
        if (head_touch_task_handle_ != nullptr) {
            vTaskDelete(head_touch_task_handle_);
        }
        Motion::Deinitialize();

        // Delete objects
        delete charge_;
        delete cst816s_;
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        // The settings page borrows the panel and the emote handle, so it has to go first.
        settings_page_.reset();
#else
        if (touch_indev_ != nullptr) {
            lv_indev_delete(touch_indev_);
            touch_indev_ = nullptr;
        }
#endif
        delete display_;
        // The board and its backlight live for the entire device lifetime.

        // Remove GPIO ISR handler
        gpio_isr_handler_remove(TP_PIN_NUM_INT);
        if (screen_off_timer_ != nullptr) {
            esp_timer_stop(screen_off_timer_);
            esp_timer_delete(screen_off_timer_);
            screen_off_timer_ = nullptr;
        }
        if (emotion_reset_timer_ != nullptr) {
            esp_timer_stop(emotion_reset_timer_);
            esp_timer_delete(emotion_reset_timer_);
            emotion_reset_timer_ = nullptr;
        }

        // Disable temperature sensor
        if (temp_sensor != NULL) {
            temperature_sensor_disable(temp_sensor);
            temperature_sensor_uninstall(temp_sensor);
            temp_sensor = NULL;
        }
    }

    CyberVocat() {
        const esp_timer_create_args_t emotion_timer_args = {
            .callback = &CyberVocat::emotion_reset_timer_callback,
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "emotion_rst",
            .skip_unhandled_events = true,
        };
        ESP_ERROR_CHECK(esp_timer_create(&emotion_timer_args, &emotion_reset_timer_));

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        const esp_timer_create_args_t screen_off_args = {
            .callback = &CyberVocat::screen_off_timer_callback,
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "screen_off",
            .skip_unhandled_events = true,
        };
        ESP_ERROR_CHECK(esp_timer_create(&screen_off_args, &screen_off_timer_));
#else
        const esp_timer_create_args_t screen_off_args = {
            .callback = &CyberVocat::screen_off_timer_callback_default,
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "screen_off",
            .skip_unhandled_events = true,
        };
        ESP_ERROR_CHECK(esp_timer_create(&screen_off_args, &screen_off_timer_));
        {
            Settings display_settings("display", true);
            int minutes = display_settings.GetInt("screen_off_min", 10);
            if (minutes < 0) {
                minutes = 0;
            } else if (minutes > 30) {
                minutes = 30;
            }
            screen_off_minutes_.store(minutes);
        }
#endif

        InitializePower();
        InitializePowerKey();
        InitializeI2c();
        InitializeSpi();
        InitializeSt77916Display();
        InitializeCharge();
        InitializeCst816sTouchPad();
        InitializeMotion();
        InitializeHeadTouch();
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        ArmScreenOffTimer();
#else
        ArmScreenOffTimerDefault();
#endif
    }

    virtual AudioCodec* GetAudioCodec() override {
        static BoxAudioCodec audio_codec(
            i2c_bus_, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR, AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override { return display_; }

    Cst816s* GetTouchpad() { return cst816s_; }

    virtual Backlight* GetBacklight() override { return backlight_; }

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        if (charge_ == nullptr) {
            return false;
        }
        return charge_->GetSnapshot(level, charging, discharging);
    }
};

DECLARE_BOARD(CyberVocat);
