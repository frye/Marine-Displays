#pragma once

#include <Arduino.h>
#include <lvgl.h>

// Call from the web-server task; threaded LVGL ports supply their mutex hooks.
class OtaDisplay {
public:
    OtaDisplay(void (*lock)() = nullptr, void (*unlock)() = nullptr)
        : lock_(lock), unlock_(unlock) {}

    bool begin() {
        if (lock_) lock_();
        if (!screen_) {
            previous_ = lv_scr_act();
            screen_ = lv_obj_create(nullptr);
            if (!screen_) {
                Serial.println("[OTA] Could not allocate upgrade screen");
                if (unlock_) unlock_();
                return false;
            }
            lv_obj_set_style_bg_color(screen_, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(screen_, LV_OPA_COVER, 0);
            lv_obj_clear_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_t* label = lv_label_create(screen_);
            if (!label) {
                Serial.println("[OTA] Could not allocate upgrade message");
                lv_obj_del(screen_);
                screen_ = nullptr;
                if (unlock_) unlock_();
                return false;
            }
            lv_label_set_text(label, "Firmware upgrade in progress...\nPlease wait");
            lv_obj_set_style_text_font(label, LV_FONT_DEFAULT, 0);
            lv_obj_set_style_text_color(label, lv_color_white(), 0);
            lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(label);
            top_hidden_ = lv_obj_has_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN);
            lv_scr_load(screen_);
            // Flush the complete message before Update.begin() can erase flash.
            lv_refr_now(nullptr);
            lv_timer_enable(false);
        }
        keep_alive();
        if (unlock_) unlock_();
        return true;
    }

    void finish() {
        if (lock_) lock_();
        if (screen_) {
            lv_scr_load(previous_);
            if (!top_hidden_) lv_obj_clear_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN);
            lv_obj_del(screen_);
            screen_ = nullptr;
            previous_ = nullptr;
            lv_timer_enable(true);
            lv_refr_now(nullptr);
        }
        if (unlock_) unlock_();
    }

    void keep_alive() { last_activity_ = millis(); }

    bool busy() {
        // Recover if the browser disappears between preparation and upload.
        if (screen_ && uint32_t(millis() - last_activity_) >= 30000) {
            Serial.println("[OTA] Upload timed out; restoring display");
            finish();
        }
        return screen_ != nullptr;
    }

private:
    void (*lock_)();
    void (*unlock_)();
    lv_obj_t* screen_ = nullptr;
    lv_obj_t* previous_ = nullptr;
    uint32_t last_activity_ = 0;
    bool top_hidden_ = false;
};
