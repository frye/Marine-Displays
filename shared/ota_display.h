#pragma once

#include <Arduino.h>
#include <lvgl.h>

// Call from the web-server task; threaded LVGL ports supply their mutex hooks.
// RGB panels lose their PSRAM framebuffer feed while flash is written, so
// boards with a backlight hook go dark before the first flash write.
class OtaDisplay {
public:
    // Fonts and colours come from each board's position screen.
    struct Style {
        const lv_font_t* label_font;
        const lv_font_t* value_font;
        lv_color_t background;
        lv_color_t text;
        lv_coord_t gap;  // Vertical offset of each line from the centre.
    };

    // A null message_font uses the value font; a non-zero wrap_width wraps the message.
    struct Text {
        const char* title;
        const char* message;
        const lv_font_t* message_font;
        lv_coord_t wrap_width;
    };

    static Text default_text() { return {"Firmware upgrade in progress...", "Please wait", nullptr, 0}; }

    OtaDisplay(const Style& style, void (*lock)() = nullptr, void (*unlock)() = nullptr,
               void (*backlight)(bool on) = nullptr, const Text& text = default_text())
        : style_(style), text_(text), lock_(lock), unlock_(unlock), backlight_(backlight) {}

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
            lv_obj_set_style_bg_color(screen_, style_.background, 0);
            lv_obj_set_style_bg_opa(screen_, LV_OPA_COVER, 0);
            lv_obj_clear_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_t* title = lv_label_create(screen_);
            lv_obj_t* wait = title ? lv_label_create(screen_) : nullptr;
            if (!wait) {
                Serial.println("[OTA] Could not allocate upgrade message");
                lv_obj_del(screen_);
                screen_ = nullptr;
                if (unlock_) unlock_();
                return false;
            }
            style_label(title, text_.title, style_.label_font, -style_.gap);
            if (text_.wrap_width > 0) {
                lv_label_set_long_mode(wait, LV_LABEL_LONG_WRAP);
                lv_obj_set_width(wait, text_.wrap_width);
            }
            style_label(wait, text_.message, text_.message_font ? text_.message_font : style_.value_font,
                        style_.gap);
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

    void blank() {
        if (screen_ && backlight_ && !blanked_) {
            backlight_(false);
            blanked_ = true;
        }
    }

    void finish() {
        if (lock_) lock_();
        if (blanked_) {
            backlight_(true);
            blanked_ = false;
        }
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
    void style_label(lv_obj_t* label, const char* text, const lv_font_t* font, lv_coord_t y) {
        lv_label_set_text(label, text);
        lv_obj_set_style_text_font(label, font, 0);
        lv_obj_set_style_text_color(label, style_.text, 0);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(label, LV_ALIGN_CENTER, 0, y);
    }

    Style style_;
    Text text_;
    void (*lock_)();
    void (*unlock_)();
    void (*backlight_)(bool on);
    lv_obj_t* screen_ = nullptr;
    lv_obj_t* previous_ = nullptr;
    uint32_t last_activity_ = 0;
    bool top_hidden_ = false;
    bool blanked_ = false;
};
