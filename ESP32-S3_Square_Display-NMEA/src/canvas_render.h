#pragma once

#include <lvgl.h>
#include <string.h>

// These canvases are edited on the LVGL task, then invalidated after drawing.
inline void canvas_plot_pixel(lv_obj_t* canvas, int x, int y, lv_color_t color) {
    lv_img_dsc_t* image = lv_canvas_get_img(canvas);
    if (x >= 0 && y >= 0 && x < image->header.w && y < image->header.h)
        lv_img_buf_set_px_color(image, x, y, color);
}

inline void canvas_label_if_changed(lv_obj_t* label, const char* text) {
    if (label && strcmp(lv_label_get_text(label), text) != 0)
        lv_label_set_text(label, text);
}
