#pragma once
#include <cassert>
#include <string>
#include <vector>

struct lv_obj_t {
    std::vector<lv_obj_t*> children;
    std::string text;
    const struct lv_font_t* font = nullptr;
    int color = -1, y = 0, width = 0;
    bool wrap = false;
    bool hidden = false;
};
struct lv_font_t {};
using lv_color_t = int;
using lv_coord_t = int;

inline lv_obj_t original_screen, top_layer;
inline lv_obj_t* active_screen = &original_screen;
inline bool timers_enabled = true;
inline bool fail_allocation = false;
inline std::vector<std::string> calls;

enum { LV_OBJ_FLAG_HIDDEN, LV_OBJ_FLAG_SCROLLABLE, LV_OPA_COVER,
       LV_TEXT_ALIGN_CENTER, LV_ALIGN_CENTER, LV_LABEL_LONG_WRAP };

inline lv_obj_t* lv_scr_act() { return active_screen; }
inline lv_obj_t* lv_layer_top() { return &top_layer; }
inline lv_obj_t* lv_obj_create(lv_obj_t*) {
    return fail_allocation ? nullptr : new lv_obj_t;
}
inline lv_obj_t* lv_label_create(lv_obj_t* parent) {
    lv_obj_t* label = lv_obj_create(parent);
    if (label) parent->children.push_back(label);
    return label;
}
inline void lv_obj_del(lv_obj_t* obj) {
    assert(obj != active_screen);
    for (lv_obj_t* child : obj->children) delete child;
    delete obj;
}
inline int lv_color_black() { return 0; }
inline int lv_color_white() { return 1; }
inline void lv_obj_set_style_bg_color(lv_obj_t*, int, int) {}
inline void lv_obj_set_style_bg_opa(lv_obj_t*, int, int) {}
inline void lv_obj_set_style_text_font(lv_obj_t* obj, const lv_font_t* font, int) { obj->font = font; }
inline void lv_obj_set_style_text_color(lv_obj_t* obj, int color, int) { obj->color = color; }
inline void lv_obj_set_style_text_align(lv_obj_t*, int, int) {}
inline void lv_obj_align(lv_obj_t* obj, int, int, int y) { obj->y = y; }
inline void lv_label_set_text(lv_obj_t* obj, const char* text) { obj->text = text; }
inline void lv_label_set_long_mode(lv_obj_t* obj, int mode) { obj->wrap = mode == LV_LABEL_LONG_WRAP; }
inline void lv_obj_set_width(lv_obj_t* obj, int width) { obj->width = width; }
inline bool lv_obj_has_flag(lv_obj_t* obj, int) { return obj->hidden; }
inline void lv_obj_add_flag(lv_obj_t* obj, int flag) {
    if (flag == LV_OBJ_FLAG_HIDDEN) obj->hidden = true;
}
inline void lv_obj_clear_flag(lv_obj_t* obj, int flag) {
    if (flag == LV_OBJ_FLAG_HIDDEN) obj->hidden = false;
}
inline void lv_scr_load(lv_obj_t* obj) {
    active_screen = obj;
    calls.push_back("load");
}
inline void lv_refr_now(void*) { calls.push_back("flush"); }
inline void lv_timer_enable(bool enabled) {
    timers_enabled = enabled;
    calls.push_back(enabled ? "resume" : "pause");
}
