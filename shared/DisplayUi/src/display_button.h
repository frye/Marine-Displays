#pragma once
// One look for every on-screen button on the square displays: the round
// AIS "i" button. Used by the AIS and Anchor screens on both firmwares.
#include "lvgl.h"

namespace display_button {

constexpr int SIZE = 44;   // diameter in pixels
constexpr int GAP = 12;    // space between neighbouring buttons
constexpr int TOUCH_PAD = 8;

inline lv_color_t text_color() { return lv_color_make(220, 235, 250); }
inline lv_color_t fill_color() { return lv_color_make(20, 40, 60); }

// Creates the button with its centred label. The caller adds the click
// handling (each screen has its own bounce filter and swipe passthrough).
inline lv_obj_t* create(lv_obj_t* parent, int x, int y, const char* text,
                        const lv_font_t* font, lv_obj_t** label = nullptr) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, SIZE, SIZE);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, fill_color(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_90, 0);
    lv_obj_set_style_border_color(btn, lv_color_make(70, 110, 150), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_opa(btn, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_ext_click_area(btn, TOUCH_PAD);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, text_color(), 0);
    lv_obj_center(lbl);
    if (label) *label = lbl;
    return btn;
}

}  // namespace display_button
