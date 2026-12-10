#include "psram_alloc.h"
#include "ais_display.h"
#include "ais_targets.h"
#include "ais_select.h"
#include "ais_vector.h"
#include "display_refresh.h"
#include "canvas_render.h"
#include "dirty_rects.h"
#include "LVGL_Driver.h"
#include "signalk_config.h"
#include "ui.h"
#include "screen_config_c_api.h"
#include "network_setup.h"
#include "unit_convert.h"
#include <Arduino.h>
#include <math.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <freertos/semphr.h>
#include <esp_heap_caps.h>
#include <algorithm>

// ─── PSRAM JSON allocator (matches signalk_config.cpp pattern) ───────────────
struct PsramAllocatorAis {
    void* allocate(size_t size) { return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
    void  deallocate(void* ptr) { heap_caps_free(ptr); }
    void* reallocate(void* ptr, size_t new_size) { return heap_caps_realloc(ptr, new_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
};

// ─── Constants ────────────────────────────────────────────────────────────────
#define DISPLAY_CX       240
#define DISPLAY_CY       240
#define PLOT_RADIUS      210
#define OWN_SHIP_SIZE     14
#define TARGET_SIZE        8
#define SELECT_BOX        14   // half-size of the brackets around the selected vessel
#define KN_PER_MS     1.94384f

// ─── AIS target data ─────────────────────────────────────────────────────────
static ais::TargetStore g_ais_store(psram_array<ais::Target>(AIS_MAX_TARGETS), AIS_MAX_TARGETS);  // PSRAM, see psram_alloc.h
static SemaphoreHandle_t g_ais_mutex = NULL;

// Snapshot taken under the mutex so the canvas can be drawn without holding it.
typedef struct {
    uint32_t mmsi;
    float lat, lon, cog, sog;
    bool  lost;
    ais::Motion motion;
    char  name[21];
} AisDrawTarget;
static AisDrawTarget* g_ais_draw = psram_array<AisDrawTarget>(AIS_MAX_TARGETS);
static unsigned long g_ais_last_fetch = 0;
static int           g_ais_fail_count = 0;
static bool          g_ais_self_key_failed = false;
#define AIS_FETCH_INTERVAL_MS 5000
#define AIS_FAIL_BACKOFF_MAX  60000   // back off to 1 min after repeated failures

// ─── LVGL objects per screen ─────────────────────────────────────────────────
static lv_obj_t*   a_bg[NUM_SCREENS]        = {};
static lv_obj_t*   a_canvas[NUM_SCREENS]    = {};
static lv_color_t* a_cbuf[NUM_SCREENS]      = {};
static lv_obj_t*   a_range_lbl[NUM_SCREENS] = {};
static lv_obj_t*   a_vect_lbl[NUM_SCREENS]  = {};
static lv_obj_t*   a_sog_lbl[NUM_SCREENS]   = {};
static lv_obj_t*   a_cog_lbl[NUM_SCREENS]   = {};
static lv_obj_t*   a_tgt_lbl[NUM_SCREENS]   = {};

// ─── Redraw rate-limit state (module scope so create() can reset them) ────────
static unsigned long a_last_redraw[NUM_SCREENS]    = {};
static display_refresh::Gate a_visual_gate[NUM_SCREENS];
static display_refresh::AisPlot a_prev_plot[NUM_SCREENS] = {};
static display_refresh::OwnVelocity a_card_vel[NUM_SCREENS] = {};  // last shown in the card
static uint32_t      a_prev_revision[NUM_SCREENS]  = {};
static int           a_prev_lost_count[NUM_SCREENS] = {};
static bool          a_force_redraw[NUM_SCREENS]   = {};

// ─── Partial repaint state ────────────────────────────────────────────────────
// Rings, crosshair and own ship never move in head-up mode, so they live in a
// cached layer. Each update restores only the areas whose targets or "N"
// moved, keeping PSRAM traffic low enough not to starve the RGB panel DMA.
struct AisItem {
    dirty_rects::Rect rect;
    int16_t pts[6];   // "N": x, y, width; target: bow, port, starboard
    int16_t cx, cy;   // target centre, used for the selection brackets
    ais_vector::Vector vector;  // drawn behind every symbol; included in rect
    bool north, lost, selected;
    ais::Motion motion;

    bool operator==(const AisItem& o) const {
        if (north != o.north || lost != o.lost || motion != o.motion
            || selected != o.selected) return false;
        if (memcmp(pts, o.pts, sizeof(pts)) != 0) return false;
        if (!(vector == o.vector)) return false;
        return !selected || (cx == o.cx && cy == o.cy);
    }
};
static const size_t AIS_MAX_ITEMS = AIS_MAX_TARGETS + 1;
static lv_color_t* a_static[NUM_SCREENS]      = {};
static const AisRangePreset* a_static_range[NUM_SCREENS] = {};
static uint16_t    a_static_bg[NUM_SCREENS]   = {};
static AisItem*    a_items[NUM_SCREENS]       = {};
static size_t      a_item_count[NUM_SCREENS]  = {};
static AisItem*    g_ais_items_next = psram_array<AisItem>(AIS_MAX_ITEMS);

// ─── Vessel info box ──────────────────────────────────────────────────────────
// Minimised to an "i" button by default. Open, it highlights one vessel, shows
// its data and adds arrows to step through the vessels nearest first.
struct AisInfo {
    bool     open;
    uint32_t mmsi;          // selected vessel, 0 = pick a default
    float    last_range_m;  // where it was last seen, to pick a replacement
};
static AisInfo   a_info[NUM_SCREENS]     = {};
static bool      a_ui_dirty[NUM_SCREENS] = {};
static ais_select::Plotted* a_plotted[NUM_SCREENS] = {};  // drawn vessels, nearest first
static size_t    a_plotted_count[NUM_SCREENS] = {};
static uint16_t* g_plot_src = psram_array<uint16_t>(AIS_MAX_TARGETS);  // plotted -> g_ais_draw
static lv_point_t a_press_pt[NUM_SCREENS] = {};
static lv_obj_t* a_swipe[NUM_SCREENS]    = {};  // the screen's swipe overlay
static lv_obj_t* a_info_btn[NUM_SCREENS] = {};
static lv_obj_t* a_zoom_in_btn[NUM_SCREENS] = {};
static lv_obj_t* a_zoom_out_btn[NUM_SCREENS] = {};
static lv_obj_t* a_card[NUM_SCREENS]     = {};
static lv_obj_t* a_prev_btn[NUM_SCREENS] = {};
static lv_obj_t* a_next_btn[NUM_SCREENS] = {};
static lv_obj_t* a_card_title[NUM_SCREENS]  = {};
static lv_obj_t* a_card_val[NUM_SCREENS][6] = {};
static lv_obj_t* a_card_status[NUM_SCREENS] = {};
static lv_obj_t* a_card_count[NUM_SCREENS]  = {};

enum AisTouch { TOUCH_NONE, TOUCH_RADAR, TOUCH_INFO, TOUCH_CLOSE, TOUCH_PREV, TOUCH_NEXT,
                TOUCH_ZOOM_IN, TOUCH_ZOOM_OUT };
static const int AIS_BUTTON_SIZE = 44;
static const int TAP_SLOP_PX = 15;  // more movement than this is a swipe, not a tap
static const uint32_t TAP_BOUNCE_MS = 200;  // re-press sooner than this is contact bounce
static const int TAP_HIT_PX  = 24;  // how close a tap must be to a vessel

static lv_color_t col_stationary() { return lv_color_make(0, 180, 255); }
static lv_color_t col_moving()     { return lv_color_make(60, 220, 90); }
static lv_color_t col_lost()       { return lv_color_make(255, 140, 0); }
static lv_color_t col_highlight()  { return lv_color_make(255, 230, 60); }
static lv_color_t motion_color(ais::Motion motion) {
    if (motion == ais::Motion::Moving) return col_moving();
    if (motion == ais::Motion::Stationary) return col_stationary();
    return lv_color_make(160, 160, 160);
}

// ─── Helpers ──────────────────────────────────────────────────────────────────
static lv_obj_t* screen_obj(int n) {
    switch (n) {
        case 0: return ui_Screen1;  case 1: return ui_Screen2;
        case 2: return ui_Screen3;  case 3: return ui_Screen4;
        case 4: return ui_Screen5;  default: return NULL;
    }
}

static lv_color_t parse_color(const char* hex) {
    if (!hex || hex[0] != '#') return lv_color_white();
    unsigned int r, g, b;
    if (sscanf(hex, "#%02x%02x%02x", &r, &g, &b) == 3)
        return lv_color_make((uint8_t)r, (uint8_t)g, (uint8_t)b);
    return lv_color_white();
}

static float haversine_m(float lat1, float lon1, float lat2, float lon2) {
    float dlat = (lat2 - lat1) * DEG_TO_RAD;
    float dlon = (lon2 - lon1) * DEG_TO_RAD;
    float a = sinf(dlat / 2) * sinf(dlat / 2) +
              cosf(lat1 * DEG_TO_RAD) * cosf(lat2 * DEG_TO_RAD) *
              sinf(dlon / 2) * sinf(dlon / 2);
    float c = 2 * atan2f(sqrtf(a), sqrtf(1 - a));
    return 6371000.0f * c;
}

static float bearing_deg(float lat1, float lon1, float lat2, float lon2) {
    float dlon = (lon2 - lon1) * DEG_TO_RAD;
    float y = sinf(dlon) * cosf(lat2 * DEG_TO_RAD);
    float x = cosf(lat1 * DEG_TO_RAD) * sinf(lat2 * DEG_TO_RAD) -
              sinf(lat1 * DEG_TO_RAD) * cosf(lat2 * DEG_TO_RAD) * cosf(dlon);
    float brg = atan2f(y, x) * RAD_TO_DEG;
    if (brg < 0) brg += 360.0f;
    return brg;
}

// Bresenham line on canvas
static void canvas_line(lv_obj_t* canvas, int x0, int y0, int x1, int y1, lv_color_t col) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (x0 >= 0 && x0 < 480 && y0 >= 0 && y0 < 480)
            canvas_plot_pixel(canvas, x0, y0, col);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

// Draw a circle outline on canvas using pixel plotting
static void canvas_circle(lv_obj_t* canvas, int cx, int cy, int radius, lv_color_t col) {
    const int segments = 180;
    for (int s = 0; s < segments; s++) {
        float a = (360.0f * s / segments) * DEG_TO_RAD;
        int px = cx + (int)(radius * cosf(a));
        int py = cy + (int)(radius * sinf(a));
        if (px >= 0 && px < 480 && py >= 0 && py < 480)
            canvas_plot_pixel(canvas, px, py, col);
    }
}

// lv_canvas_draw_text invalidates the whole canvas; suppress that so callers
// can invalidate only the areas they repainted.
static void canvas_text(lv_obj_t* canvas, int x, int y, int max_w,
                        lv_color_t col, const char* txt) {
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.color = col;
    dsc.font = &inter_16;
    lv_disp_t* disp = lv_obj_get_disp(canvas);
    bool was_enabled = lv_disp_is_invalidation_enabled(disp);
    lv_disp_enable_invalidation(disp, false);
    lv_canvas_draw_text(canvas, x, y, max_w, &dsc, txt);
    lv_disp_enable_invalidation(disp, was_enabled);
}

// Background, range rings, crosshair and own ship: everything that stays put.
static void ais_draw_static(lv_obj_t* canvas, const AisRangePreset* range, lv_color_t bg_col) {
    lv_color_t* buf = (lv_color_t*)lv_canvas_get_img(canvas)->data;
    std::fill_n(buf, 480 * 480, bg_col);

    // Range rings (per-range count for clean round intervals)
    int n_rings = range->ring_count;
    lv_color_t ring_col = lv_color_make(40, 80, 40);
    for (int r = 1; r <= n_rings; r++)
        canvas_circle(canvas, DISPLAY_CX, DISPLAY_CY, (PLOT_RADIUS * r) / n_rings, ring_col);

    // Cross hairs (N-S and E-W lines through centre)
    lv_color_t xhair_col = lv_color_make(30, 60, 30);
    for (int i = DISPLAY_CY - PLOT_RADIUS; i <= DISPLAY_CY + PLOT_RADIUS; i++)
        canvas_plot_pixel(canvas, DISPLAY_CX, i, xhair_col);
    for (int i = DISPLAY_CX - PLOT_RADIUS; i <= DISPLAY_CX + PLOT_RADIUS; i++)
        canvas_plot_pixel(canvas, i, DISPLAY_CY, xhair_col);

    // Own ship (centre, pointing up in head-up mode)
    lv_color_t own_col = lv_color_make(255, 255, 255);
    for (int dy = -OWN_SHIP_SIZE; dy <= OWN_SHIP_SIZE; dy++) {
        int half_w = (OWN_SHIP_SIZE - abs(dy)) * 6 / 10;
        for (int dx = -half_w; dx <= half_w; dx++) {
            if (abs(dx) == half_w || dy == -OWN_SHIP_SIZE || dy == OWN_SHIP_SIZE)
                canvas_plot_pixel(canvas, DISPLAY_CX + dx, DISPLAY_CY + dy, own_col);
        }
    }
}

static ais_vector::Plot ais_vector_plot(float range_m, float rotation_deg, uint8_t range_id) {
    return {DISPLAY_CX, DISPLAY_CY, PLOT_RADIUS, range_m, rotation_deg,
            (float)ais_vector::horizon(range_id).seconds, TARGET_SIZE};
}

// Vectors are drawn before all symbols. Own ship lives in the cached layer, so
// skip its outline and interior here to keep it in front of crossing vectors.
static void ais_draw_vector(lv_obj_t* canvas, const ais_vector::Plot& plot, const AisItem& it) {
    if (it.north || !it.vector.shown) return;
    lv_color_t col = motion_color(it.motion);
    ais_vector::raster(plot, it.vector, [&](int x, int y) {
        int dx = abs(x - DISPLAY_CX), dy = abs(y - DISPLAY_CY);
        if (dy <= OWN_SHIP_SIZE && dx <= (OWN_SHIP_SIZE - dy) * 6 / 10) return;
        canvas_plot_pixel(canvas, x, y, col);
    });
}

static void ais_draw_item(lv_obj_t* canvas, const AisItem& it) {
    if (it.north) {
        canvas_text(canvas, it.pts[0], it.pts[1], it.pts[2], lv_color_make(255, 50, 50), "N");
        return;
    }
    // Lost targets (no position for 6 min) are drawn orange until removed.
    lv_color_t col = it.lost ? col_lost() : motion_color(it.motion);
    canvas_line(canvas, it.pts[0], it.pts[1], it.pts[2], it.pts[3], col);
    canvas_line(canvas, it.pts[2], it.pts[3], it.pts[4], it.pts[5], col);
    canvas_line(canvas, it.pts[4], it.pts[5], it.pts[0], it.pts[1], col);
    if (!it.selected) return;
    // Corner brackets, two pixels thick, drawn inwards.
    const int L = 6;
    for (int sx = -1; sx <= 1; sx += 2) {
        for (int sy = -1; sy <= 1; sy += 2) {
            int x = it.cx + sx * SELECT_BOX, y = it.cy + sy * SELECT_BOX;
            for (int k = 0; k < 2; ++k) {
                canvas_line(canvas, x, y - sy * k, x - sx * L, y - sy * k, col_highlight());
                canvas_line(canvas, x - sx * k, y, x - sx * k, y - sy * L, col_highlight());
            }
        }
    }
}

// ─── Info box ─────────────────────────────────────────────────────────────────
static void ais_info_show(int n) {
    bool open = a_info[n].open;
    auto show = [](lv_obj_t* o, bool on) {
        if (!o) return;
        if (on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
        else    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    };
    show(a_info_btn[n], !open);
    show(a_card[n], open);
    bool arrows = open && a_plotted_count[n] > 1;
    show(a_prev_btn[n], arrows);
    show(a_next_btn[n], arrows);
}

static void ais_zoom_update(int n) {
    const uint8_t range = screen_configs[n].graph_time_range;
    auto enable = [](lv_obj_t* button, bool enabled) {
        if (!button) return;
        if (enabled) lv_obj_clear_state(button, LV_STATE_DISABLED);
        else lv_obj_add_state(button, LV_STATE_DISABLED);
    };
    enable(a_zoom_in_btn[n], ais_range_step(range, true) != range);
    enable(a_zoom_out_btn[n], ais_range_step(range, false) != range);
}

static void ais_tap(int n, int role, lv_point_t p) {
    AisInfo& s = a_info[n];
    const ais_select::Plotted* list = a_plotted[n];
    size_t count = list ? a_plotted_count[n] : 0;
    switch (role) {
        case TOUCH_ZOOM_IN:
        case TOUCH_ZOOM_OUT: {
            uint8_t previous = screen_configs[n].graph_time_range;
            uint8_t next = ais_range_step(previous, role == TOUCH_ZOOM_IN);
            if (next == previous || !save_ais_range(n, next)) return;
            ais_zoom_update(n);
            canvas_label_if_changed(a_range_lbl[n], ais_range_preset(next)->label);
            canvas_label_if_changed(a_vect_lbl[n], ais_vector::horizon(next).label);
            a_force_redraw[n] = true;
            break;
        }
        case TOUCH_INFO:
            s.open = true;
            s.mmsi = 0;
            break;
        case TOUCH_CLOSE:
            s.open = false;
            break;
        case TOUCH_PREV:
        case TOUCH_NEXT: {
            int i = ais_select::step(ais_select::find(list, count, s.mmsi), count,
                                     role == TOUCH_PREV ? -1 : 1);
            if (i < 0) return;
            s.mmsi = list[i].mmsi;
            s.last_range_m = list[i].range_m;
            break;
        }
        case TOUCH_RADAR: {
            int i = ais_select::hit_test(list, count, p.x, p.y, TAP_HIT_PX);
            if (i < 0) return;
            s.open = true;
            s.mmsi = list[i].mmsi;
            s.last_range_m = list[i].range_m;
            break;
        }
        default:
            return;
    }
    ais_info_show(n);
    a_ui_dirty[n] = true;
}

// Touch objects on the radar sit above the screen's swipe overlay, so they pass
// presses and releases on to it; a release that barely moved is a tap.
static void ais_touch_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_RELEASED) return;
    intptr_t ud = (intptr_t)lv_event_get_user_data(e);
    int n = (int)(ud >> 8), role = (int)(ud & 0xFF);
    if (n < 0 || n >= NUM_SCREENS) return;
    lv_point_t p = {0, 0};
    lv_indev_t* indev = lv_indev_get_act();
    if (indev) lv_indev_get_point(indev, &p);
    // A press that follows the last release almost immediately is contact
    // bounce, not a new tap, so it can't step through several vessels.
    static uint32_t last_release_ms[NUM_SCREENS] = {0};
    static bool press_ok[NUM_SCREENS] = {false};
    uint32_t now = millis();
    if (code == LV_EVENT_PRESSED) {
        a_press_pt[n] = p;
        press_ok[n] = (now - last_release_ms[n]) >= TAP_BOUNCE_MS;
    } else {
        last_release_ms[n] = now;
        if (press_ok[n] && abs(p.x - a_press_pt[n].x) <= TAP_SLOP_PX
            && abs(p.y - a_press_pt[n].y) <= TAP_SLOP_PX) {
            ais_tap(n, role, p);
        }
    }
    if (a_swipe[n]) lv_event_send(a_swipe[n], code, lv_event_get_param(e));
}

static void ais_touchable(lv_obj_t* obj, int n, int role) {
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(obj, ais_touch_cb, LV_EVENT_ALL, (void*)(intptr_t)((n << 8) | role));
}

static lv_obj_t* ais_round_btn(lv_obj_t* parent, int n, int role, int x, int y, int size,
                               const char* text, const lv_font_t* font) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, size, size);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, lv_color_make(20, 40, 60), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_90, 0);
    lv_obj_set_style_border_color(btn, lv_color_make(70, 110, 150), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_opa(btn, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_ext_click_area(btn, 8);
    ais_touchable(btn, n, role);
    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_make(220, 235, 250), 0);
    lv_obj_center(lbl);
    return btn;
}

static void ais_info_create(int n) {
    const lv_color_t key_col = lv_color_make(140, 170, 200);

    a_info_btn[n] = ais_round_btn(a_bg[n], n, TOUCH_INFO, 480 - 52, 480 - 52, AIS_BUTTON_SIZE, "i", &inter_24);
    a_zoom_in_btn[n] = ais_round_btn(a_bg[n], n, TOUCH_ZOOM_IN, 480 - 52, 8, AIS_BUTTON_SIZE, "+", &inter_24);
    a_zoom_out_btn[n] = ais_round_btn(a_bg[n], n, TOUCH_ZOOM_OUT, 480 - 52, 68, AIS_BUTTON_SIZE, "-", &inter_24);
    ais_zoom_update(n);
    a_prev_btn[n] = ais_round_btn(a_bg[n], n, TOUCH_PREV, 6, 220, 40, LV_SYMBOL_LEFT, LV_FONT_DEFAULT);
    a_next_btn[n] = ais_round_btn(a_bg[n], n, TOUCH_NEXT, 434, 220, 40, LV_SYMBOL_RIGHT, LV_FONT_DEFAULT);

    lv_obj_t* card = a_card[n] = lv_obj_create(a_bg[n]);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 232, 154);
    lv_obj_set_pos(card, 240, 318);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_bg_color(card, lv_color_make(8, 24, 44), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_90, 0);
    lv_obj_set_style_border_color(card, lv_color_make(50, 90, 130), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    ais_touchable(card, n, TOUCH_NONE);  // so taps on the card don't select vessels behind it

    auto label = [&](int x, int y, const lv_font_t* font, lv_color_t col, const char* txt) {
        lv_obj_t* l = lv_label_create(card);
        lv_obj_set_style_text_font(l, font, 0);
        lv_obj_set_style_text_color(l, col, 0);
        lv_label_set_text(l, txt);
        lv_obj_set_pos(l, x, y);
        return l;
    };
    a_card_title[n] = label(12, 18, &inter_16, col_highlight(), "");
    lv_label_set_long_mode(a_card_title[n], LV_LABEL_LONG_DOT);
    lv_obj_set_width(a_card_title[n], 156);

    ais_round_btn(card, n, TOUCH_CLOSE, 180, 6, AIS_BUTTON_SIZE, "x", &inter_24);

    static const char* const keys[6] = {"RANGE", "SOG", "CPA", "BEARING", "COG", "TCPA"};
    for (int i = 0; i < 6; ++i) {
        int x = 12 + (i % 3) * 74, y = 56 + (i / 3) * 38;
        label(x, y, LV_FONT_DEFAULT, key_col, keys[i]);
        a_card_val[n][i] = label(x, y + 14, &inter_16, lv_color_white(), "--");
    }
    a_card_status[n] = label(12, 134, LV_FONT_DEFAULT, col_stationary(), "");
    a_card_count[n] = label(0, 0, LV_FONT_DEFAULT, lv_color_make(200, 200, 200), "");
    lv_obj_align(a_card_count[n], LV_ALIGN_BOTTOM_RIGHT, -12, -8);

    ais_info_show(n);
}

static void fmt_range(char* buf, size_t len, float metres) {
    float nm = metres / AIS_NM_TO_METRES;
    if (nm >= 10.0f)     snprintf(buf, len, "%.1f NM", nm);
    else if (nm >= 0.1f) snprintf(buf, len, "%.2f NM", nm);
    else                 snprintf(buf, len, "%.0f m", metres);
}

static void fmt_minutes(char* buf, size_t len, float minutes) {
    int s = (int)lroundf(minutes * 60.0f);
    if (s < 3600) snprintf(buf, len, "%d:%02d", s / 60, s % 60);
    else          snprintf(buf, len, "%dh%02d", s / 3600, (s / 60) % 60);
}

static void fmt_speed(char* buf, size_t len, float kn) {
    if (!isfinite(kn)) snprintf(buf, len, "--");
    else snprintf(buf, len, "%.1f %s", convert_speed(kn / KN_PER_MS), speed_unit_label());
}

// Fill the card for the selected vessel (sel indexes g_ais_draw, -1 = none).
static void ais_card_update(int n, int sel, int rank, int count, float own_lat, float own_lon,
                            float own_cog, float own_sog) {
    if (!a_card[n]) return;
    char v[6][16];
    for (auto& s : v) strcpy(s, "--");
    char count_txt[16] = "";
    const char* title = isnan(own_lat) || isnan(own_lon) ? "No own position" : "No AIS targets";
    const char* status = "";
    lv_color_t status_col = col_stationary();
    if (sel >= 0) {
        const AisDrawTarget& t = g_ais_draw[sel];
        title = t.name[0] ? t.name : "Unnamed vessel";
        float dist_m = haversine_m(own_lat, own_lon, t.lat, t.lon);
        float brg = bearing_deg(own_lat, own_lon, t.lat, t.lon);
        fmt_range(v[0], sizeof(v[0]), dist_m);
        fmt_speed(v[1], sizeof(v[1]), t.sog);
        snprintf(v[3], sizeof(v[3]), "%03.0f\xc2\xb0", brg);
        if (isfinite(t.cog)) snprintf(v[4], sizeof(v[4]), "%03.0f\xc2\xb0", t.cog);
        float d_nm = dist_m / AIS_NM_TO_METRES;
        ais_select::Cpa c = ais_select::cpa_tcpa(d_nm * sinf(brg * DEG_TO_RAD),
                                                 d_nm * cosf(brg * DEG_TO_RAD),
                                                 own_cog, own_sog, t.cog, t.sog);
        if (c.valid) fmt_range(v[2], sizeof(v[2]), c.cpa_nm * AIS_NM_TO_METRES);
        if (c.valid && c.closing) fmt_minutes(v[5], sizeof(v[5]), c.tcpa_min);
        status = t.lost ? "LOST" : ais::motion_label(t.motion);
        status_col = t.lost ? col_lost() : motion_color(t.motion);
        snprintf(count_txt, sizeof(count_txt), "%d/%d", rank, count);
    }
    canvas_label_if_changed(a_card_title[n], title);
    for (int i = 0; i < 6; ++i) canvas_label_if_changed(a_card_val[n][i], v[i]);
    canvas_label_if_changed(a_card_status[n], status);
    lv_obj_set_style_text_color(a_card_status[n], status_col, 0);
    canvas_label_if_changed(a_card_count[n], count_txt);
}

// ─── Public: Create ──────────────────────────────────────────────────────────
void ais_display_create(int n) {
    if (n < 0 || n >= NUM_SCREENS) return;
    ais_display_destroy(n);

    if (!g_ais_mutex) g_ais_mutex = xSemaphoreCreateMutex();
    if (!g_ais_mutex || !g_ais_store.capacity() || !g_ais_draw || !g_ais_items_next) {
        Serial.println("[AIS] target store, snapshot or mutex allocation failed");
        return;
    }

    lv_obj_t* scr = screen_obj(n);
    if (!scr) return;

    // Hide gauge needles and icons (same pattern as compass_display)
    extern lv_obj_t* ui_Needle;    extern lv_obj_t* ui_Needle2;
    extern lv_obj_t* ui_Needle3;   extern lv_obj_t* ui_Needle4;
    extern lv_obj_t* ui_Needle5;
    extern lv_obj_t* ui_Lower_Needle;  extern lv_obj_t* ui_Lower_Needle2;
    extern lv_obj_t* ui_Lower_Needle3; extern lv_obj_t* ui_Lower_Needle4;
    extern lv_obj_t* ui_Lower_Needle5;
    extern lv_obj_t* ui_TopIcon1; extern lv_obj_t* ui_TopIcon2;
    extern lv_obj_t* ui_TopIcon3; extern lv_obj_t* ui_TopIcon4;
    extern lv_obj_t* ui_TopIcon5;
    extern lv_obj_t* ui_BottomIcon1; extern lv_obj_t* ui_BottomIcon2;
    extern lv_obj_t* ui_BottomIcon3; extern lv_obj_t* ui_BottomIcon4;
    extern lv_obj_t* ui_BottomIcon5;
    lv_obj_t* top_n[] = {ui_Needle,ui_Needle2,ui_Needle3,ui_Needle4,ui_Needle5};
    lv_obj_t* bot_n[] = {ui_Lower_Needle,ui_Lower_Needle2,ui_Lower_Needle3,
                         ui_Lower_Needle4,ui_Lower_Needle5};
    lv_obj_t* top_i[] = {ui_TopIcon1,ui_TopIcon2,ui_TopIcon3,ui_TopIcon4,ui_TopIcon5};
    lv_obj_t* bot_i[] = {ui_BottomIcon1,ui_BottomIcon2,ui_BottomIcon3,
                         ui_BottomIcon4,ui_BottomIcon5};
    if (top_n[n]) lv_obj_add_flag(top_n[n], LV_OBJ_FLAG_HIDDEN);
    if (bot_n[n]) lv_obj_add_flag(bot_n[n], LV_OBJ_FLAG_HIDDEN);
    if (top_i[n]) lv_obj_add_flag(top_i[n], LV_OBJ_FLAG_HIDDEN);
    if (bot_i[n]) lv_obj_add_flag(bot_i[n], LV_OBJ_FLAG_HIDDEN);

    // Background panel
    lv_color_t bg_col = parse_color(screen_configs[n].number_bg_color[0]
                                     ? screen_configs[n].number_bg_color : "#001020");
    a_bg[n] = lv_obj_create(scr);
    lv_obj_set_size(a_bg[n], 480, 480);
    lv_obj_set_pos(a_bg[n], 0, 0);
    lv_obj_set_style_bg_color(a_bg[n], bg_col, 0);
    lv_obj_set_style_bg_opa(a_bg[n], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(a_bg[n], 0, 0);
    lv_obj_set_style_pad_all(a_bg[n], 0, 0);
    lv_obj_clear_flag(a_bg[n], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(a_bg[n], LV_OBJ_FLAG_FLOATING);  // Ignore parent layout

    // Canvas for radar plot (allocated in PSRAM)
    size_t buf_size = LV_CANVAS_BUF_SIZE_TRUE_COLOR(480, 480);
    a_cbuf[n] = (lv_color_t*)heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM);
    if (a_cbuf[n]) {
        a_canvas[n] = lv_canvas_create(a_bg[n]);
        lv_canvas_set_buffer(a_canvas[n], a_cbuf[n], 480, 480, LV_IMG_CF_TRUE_COLOR);
        lv_obj_set_pos(a_canvas[n], 0, 0);
        ais_touchable(a_canvas[n], n, TOUCH_RADAR);  // tap a vessel to select it
        lv_canvas_fill_bg(a_canvas[n], bg_col, LV_OPA_COVER);
    } else {
        Serial.println("[AIS] PSRAM alloc failed for canvas buffer");
    }
    a_static[n] = (lv_color_t*)heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM);
    a_items[n] = (AisItem*)heap_caps_malloc(sizeof(AisItem) * AIS_MAX_ITEMS, MALLOC_CAP_SPIRAM);
    a_item_count[n] = 0;
    if (!a_static[n] || !a_items[n])
        Serial.println("[AIS] PSRAM alloc failed for partial repaint; using full redraws");

    // Info labels — using inter_16 (project's custom font)
    auto make_label = [&](lv_obj_t*& lbl, const char* txt, lv_color_t col,
                          lv_align_t align, lv_coord_t xofs, lv_coord_t yofs) {
        lbl = lv_label_create(a_bg[n]);
        lv_label_set_text(lbl, txt);
        lv_obj_set_style_text_font(lbl, &inter_16, 0);
        lv_obj_set_style_text_color(lbl, col, 0);
        lv_obj_align(lbl, align, xofs, yofs);
    };

    lv_color_t green = lv_color_make(100, 200, 100);
    lv_color_t grey  = lv_color_make(200, 200, 200);
    make_label(a_range_lbl[n], "",        green, LV_ALIGN_TOP_LEFT,     8,   8);
    make_label(a_vect_lbl[n],  "",        green, LV_ALIGN_TOP_LEFT,     8,  28);
    make_label(a_tgt_lbl[n],   "TGT: 0", green, LV_ALIGN_TOP_RIGHT,  -68,  8);
    make_label(a_cog_lbl[n],   "COG ---", grey,  LV_ALIGN_BOTTOM_LEFT,  8, -28);
    make_label(a_sog_lbl[n],   "SOG ---", grey,  LV_ALIGN_BOTTOM_LEFT,  8,  -8);

    // The screen's swipe overlay: a full-screen clickable plain object made by
    // ui_ScreenN.c. Our touch objects forward to it so swipes still work.
    a_swipe[n] = NULL;
    // Sizes are only resolved on the next layout pass; without this the
    // overlay can still read as 0x0 here and swipes stop working on AIS.
    lv_obj_update_layout(scr);
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(scr); ++i) {
        lv_obj_t* c = lv_obj_get_child(scr, i);
        if (c != a_bg[n] && lv_obj_check_type(c, &lv_obj_class)
            && lv_obj_has_flag(c, LV_OBJ_FLAG_CLICKABLE)
            && lv_obj_get_width(c) >= 480 && lv_obj_get_height(c) >= 480) {
            a_swipe[n] = c;
            break;
        }
    }
    if (!a_swipe[n]) Serial.println("[AIS] swipe overlay not found");
    a_plotted[n] = psram_array<ais_select::Plotted>(AIS_MAX_TARGETS);
    a_plotted_count[n] = 0;
    ais_info_create(n);

    // Force a full redraw on the next update call — prevents rings from
    // staying missing after a destroy+create cycle (visual apply after save).
    a_last_redraw[n]    = 0;
    a_visual_gate[n]    = {};
    a_force_redraw[n]   = true;

    Serial.printf("[AIS] Display created on screen %d\n", n);
}

// ─── Public: Update (redraw radar plot) ──────────────────────────────────────
void ais_display_update(int n, float own_lat, float own_lon,
                        float own_cog, float own_sog, float own_hdg) {
    if (n < 0 || n >= NUM_SCREENS) return;
    if (!a_canvas[n] || !a_cbuf[n]) return;

    uint32_t now = millis();
    if (!a_visual_gate[n].due(now)) return;
    a_visual_gate[n].commit(now);

    char nav_text[24];
    char sog_text[16];
    fmt_speed(sog_text, sizeof(sog_text), own_sog);
    snprintf(nav_text, sizeof(nav_text), isfinite(own_sog) ? "SOG %s" : "SOG ---", sog_text);
    canvas_label_if_changed(a_sog_lbl[n], nav_text);
    if (isnan(own_cog)) snprintf(nav_text, sizeof(nav_text), "COG ---");
    else snprintf(nav_text, sizeof(nav_text), "COG %03.0f\xc2\xb0", own_cog);
    canvas_label_if_changed(a_cog_lbl[n], nav_text);

    float ref_hdg = isnan(own_hdg) ? own_cog : own_hdg;
    display_refresh::AisPlot plot = {
        own_lat, own_lon, ref_hdg, screen_configs[n].graph_time_range
    };
    bool own_changed = plot.differs(a_prev_plot[n]);
    // CPA/TCPA depend on own COG/SOG; refresh the card when they change. The
    // radar items stay the same, so the repaint below has nothing to redraw.
    display_refresh::OwnVelocity vel = {own_cog, own_sog};
    bool card_stale = a_info[n].open && vel.differs(a_card_vel[n]);

    // Snapshot targets first. If the lock is busy, keep the previous frame
    // and try again on the next call instead of drawing an empty radar.
    if (!g_ais_mutex || !xSemaphoreTake(g_ais_mutex, pdMS_TO_TICKS(20))) return;
    now = millis();
    g_ais_store.prune(now);
    unsigned long since = now - a_last_redraw[n];
    int lost_count = 0;
    for (size_t t = 0; t < g_ais_store.capacity(); ++t) {
        const ais::Target& target = g_ais_store.at(t);
        if (target.has_position && g_ais_store.state(target, now) == ais::State::Lost)
            ++lost_count;
    }
    bool targets_changed = g_ais_store.revision() != a_prev_revision[n]
                        || lost_count != a_prev_lost_count[n];
    if (!a_force_redraw[n] && !a_ui_dirty[n] && !own_changed && !card_stale
        && !(targets_changed && since >= 1000)) {
        xSemaphoreGive(g_ais_mutex);
        return;
    }
    uint32_t revision = g_ais_store.revision();
    int draw_count = 0;
    for (size_t t = 0; t < g_ais_store.capacity() && g_ais_draw; t++) {
        const ais::Target& tgt = g_ais_store.at(t);
        ais::State st = g_ais_store.state(tgt, now);
        if (st == ais::State::Expired || !tgt.has_position) continue;
        AisDrawTarget& d = g_ais_draw[draw_count++];
        d.mmsi = tgt.mmsi;
        d.lat = tgt.lat;
        d.lon = tgt.lon;
        d.cog = tgt.cog;
        d.sog = tgt.sog;
        d.motion = tgt.motion;
        d.lost = st == ais::State::Lost;
        memcpy(d.name, tgt.name, sizeof(d.name));
    }
    xSemaphoreGive(g_ais_mutex);

    bool force = a_force_redraw[n];
    a_last_redraw[n]    = now;
    a_prev_plot[n]      = plot;
    a_prev_revision[n]  = revision;
    a_prev_lost_count[n] = lost_count;
    a_force_redraw[n]   = false;
    a_ui_dirty[n]       = false;

    uint32_t render_start = (uint32_t)esp_timer_get_time();
    // Range from config (repurpose graph_time_range field)
    const AisRangePreset* range = ais_range_preset(screen_configs[n].graph_time_range);
    float range_m = range->nautical_miles * AIS_NM_TO_METRES;

    lv_color_t bg_col = parse_color(screen_configs[n].number_bg_color[0]
                                     ? screen_configs[n].number_bg_color : "#001020");

    // ── Dynamic items: "N" first, then targets, in drawing order ────────────
    AisItem* items = g_ais_items_next;
    size_t item_count = 0;
    const lv_coord_t line_h = lv_font_get_line_height(&inter_16);

    // North indicator, rotated by heading for head-up.
    float north_angle = isnan(ref_hdg) ? 0.0f : -ref_hdg;
    float na_rad = north_angle * DEG_TO_RAD;
    int nx = DISPLAY_CX + (int)((PLOT_RADIUS + 12) * sinf(na_rad));
    int ny = DISPLAY_CY - (int)((PLOT_RADIUS + 12) * cosf(na_rad));
    {
        lv_point_t n_sz;
        lv_txt_get_size(&n_sz, "N", &inter_16, 0, 0, 30, LV_TEXT_FLAG_NONE);
        AisItem& it = items[item_count++];
        memset(&it, 0, sizeof(it));
        it.north = true;
        it.pts[0] = nx - n_sz.x / 2;
        it.pts[1] = ny - n_sz.y / 2;
        it.pts[2] = n_sz.x + 2;
        it.rect = {it.pts[0] - 2, it.pts[1] - 2,
                   it.pts[0] + it.pts[2] + 1, it.pts[1] + line_h + 1};
    }

    // ── AIS targets ──────────────────────────────────────────────────────────
    int visible_count = 0;
    ais_select::Plotted* plotted = a_plotted[n];
    size_t plot_count = 0;
    float ref_rot = isnan(ref_hdg) ? 0.0f : ref_hdg;  // head-up uses heading, falls back to COG
    const ais_vector::Plot vector_plot =
        ais_vector_plot(range_m, ref_rot, screen_configs[n].graph_time_range);
    for (int t = 0; t < draw_count && !isnan(own_lat) && !isnan(own_lon); t++) {
        const AisDrawTarget& tgt = g_ais_draw[t];
        float dist_m = haversine_m(own_lat, own_lon, tgt.lat, tgt.lon);
        float range_fraction;
        if (!ais_range_project(dist_m, range_m, &range_fraction)) continue;

        float brg = bearing_deg(own_lat, own_lon, tgt.lat, tgt.lon);
        float rel_rad = (brg - ref_rot) * DEG_TO_RAD;
        float r_px = range_fraction * PLOT_RADIUS;
        int tx = DISPLAY_CX + (int)(r_px * sinf(rel_rad));
        int ty = DISPLAY_CY - (int)(r_px * cosf(rel_rad));

        // Target COG relative to screen (head-up)
        float ta = ((isfinite(tgt.cog) ? tgt.cog : 0.0f) - ref_rot) * DEG_TO_RAD;

        AisItem& it = items[item_count++];
        memset(&it, 0, sizeof(it));
        it.lost = tgt.lost;
        it.motion = tgt.motion;
        it.cx = tx;
        it.cy = ty;
        // Bow, port, starboard
        it.pts[0] = tx + (int)(TARGET_SIZE * sinf(ta));
        it.pts[1] = ty - (int)(TARGET_SIZE * cosf(ta));
        it.pts[2] = tx + (int)(TARGET_SIZE * 0.5f * sinf(ta + 2.4f));
        it.pts[3] = ty - (int)(TARGET_SIZE * 0.5f * cosf(ta + 2.4f));
        it.pts[4] = tx + (int)(TARGET_SIZE * 0.5f * sinf(ta - 2.4f));
        it.pts[5] = ty - (int)(TARGET_SIZE * 0.5f * cosf(ta - 2.4f));
        it.rect = {std::min({it.pts[0], it.pts[2], it.pts[4]}) - 1,
                   std::min({it.pts[1], it.pts[3], it.pts[5]}) - 1,
                   std::max({it.pts[0], it.pts[2], it.pts[4]}) + 1,
                   std::max({it.pts[1], it.pts[3], it.pts[5]}) + 1};
        it.vector = ais_vector::project(vector_plot, tx, ty, tgt.motion, tgt.lost, tgt.cog, tgt.sog);
        it.rect = dirty_rects::join(it.rect, it.vector.bounds());

        if (plotted) {
            g_plot_src[plot_count] = (uint16_t)t;
            plotted[plot_count++] = {tgt.mmsi, (int16_t)tx, (int16_t)ty, dist_m,
                                     tgt.motion == ais::Motion::Moving, tgt.lost};
        }
        if (!tgt.lost) visible_count++;
    }

    // ── Selected vessel: keep it, or pick another if it has gone ───────────
    // plotted[i] was drawn as items[i + 1] ("N" is items[0]).
    AisInfo& info = a_info[n];
    int sel = -1;
    if (info.open && plot_count) {
        sel = info.mmsi ? ais_select::find(plotted, plot_count, info.mmsi) : -1;
        if (sel < 0) sel = info.mmsi ? ais_select::replacement(plotted, plot_count, info.last_range_m)
                                     : ais_select::default_pick(plotted, plot_count);
    }
    if (sel >= 0) {
        info.mmsi = plotted[sel].mmsi;
        info.last_range_m = plotted[sel].range_m;
        AisItem& it = items[sel + 1];
        it.selected = true;
        const int b = SELECT_BOX + 1;
        it.rect = dirty_rects::join(it.rect, {it.cx - b, it.cy - b, it.cx + b, it.cy + b});
    }

    // ── Repaint: rebuild the static layer when it changes, otherwise restore
    // and redraw only the areas whose items changed. ────────────────────────
    uint16_t bg_full = bg_col.full;
    bool static_changed = a_static_range[n] != range
                       || a_static_bg[n] != bg_full;
    bool partial_ok = a_static[n] && a_items[n] && !force && !static_changed;
    dirty_rects::Set<16> dirty(480, 480);
    if (partial_ok) {
        dirty_rects::collect(dirty, a_items[n], a_item_count[n], items, item_count);
        partial_ok = !dirty.overflow() && dirty.area() <= 480 * 480 * 2 / 5;
    }

    if (!partial_ok) {
        if (a_static[n] && !static_changed) {
            memcpy(a_cbuf[n], a_static[n], 480 * 480 * sizeof(lv_color_t));
        } else {
            ais_draw_static(a_canvas[n], range, bg_col);
            if (a_static[n]) {
                memcpy(a_static[n], a_cbuf[n], 480 * 480 * sizeof(lv_color_t));
                a_static_range[n] = range;
                a_static_bg[n] = bg_full;
            }
        }
        for (size_t i = 0; i < item_count; ++i) ais_draw_vector(a_canvas[n], vector_plot, items[i]);
        for (size_t i = 0; i < item_count; ++i) ais_draw_item(a_canvas[n], items[i]);
        lv_obj_invalidate(a_canvas[n]);
    } else if (dirty.size()) {
        for (size_t r = 0; r < dirty.size(); ++r) {
            const dirty_rects::Rect& d = dirty[r];
            size_t w = d.x2 - d.x1 + 1;
            for (int y = d.y1; y <= d.y2; ++y)
                memcpy(a_cbuf[n] + y * 480 + d.x1, a_static[n] + y * 480 + d.x1,
                       w * sizeof(lv_color_t));
        }
        // Items touching a dirty area lie wholly inside it (see dirty_rects::collect).
        for (size_t i = 0; i < item_count; ++i)
            if (dirty.intersects(items[i].rect)) ais_draw_vector(a_canvas[n], vector_plot, items[i]);
        for (size_t i = 0; i < item_count; ++i)
            if (dirty.intersects(items[i].rect)) ais_draw_item(a_canvas[n], items[i]);
        lv_area_t origin;
        lv_obj_get_coords(a_canvas[n], &origin);
        for (size_t r = 0; r < dirty.size(); ++r) {
            const dirty_rects::Rect& d = dirty[r];
            lv_area_t area = {(lv_coord_t)(origin.x1 + d.x1), (lv_coord_t)(origin.y1 + d.y1),
                              (lv_coord_t)(origin.x1 + d.x2), (lv_coord_t)(origin.y1 + d.y2)};
            lv_obj_invalidate_area(a_canvas[n], &area);
        }
    }
    if (a_items[n]) {
        memcpy(a_items[n], items, item_count * sizeof(AisItem));
        a_item_count[n] = item_count;
    }

    // ── Update info labels ───────────────────────────────────────────────────
    if (a_range_lbl[n]) {
        canvas_label_if_changed(a_range_lbl[n], range->label);
    }
    canvas_label_if_changed(a_vect_lbl[n], ais_vector::horizon(screen_configs[n].graph_time_range).label);
    if (a_tgt_lbl[n]) {
        char buf[16];
        snprintf(buf, sizeof(buf), "TGT: %d", visible_count);
        canvas_label_if_changed(a_tgt_lbl[n], buf);
    }

    // ── Info box: card data, then the nearest-first list for the arrows ─────
    int src = sel >= 0 ? g_plot_src[sel] : -1;
    uint32_t sel_mmsi = sel >= 0 ? plotted[sel].mmsi : 0;
    if (plotted) ais_select::sort_by_range(plotted, plot_count);
    if (info.open) {
        int rank = sel >= 0 ? ais_select::find(plotted, plot_count, sel_mmsi) + 1 : 0;
        ais_card_update(n, src, rank, (int)plot_count, own_lat, own_lon, own_cog, own_sog);
        a_card_vel[n] = vel;
    }
    a_plotted_count[n] = plotted ? plot_count : 0;
    ais_info_show(n);

    Lvgl_RecordRender(true, (uint32_t)esp_timer_get_time() - render_start);
}

// ─── Public: Destroy ─────────────────────────────────────────────────────────
void ais_display_destroy(int n) {
    if (n < 0 || n >= NUM_SCREENS) return;

    if (a_bg[n]) { lv_obj_del(a_bg[n]); a_bg[n] = NULL; }
    a_canvas[n] = NULL;
    a_range_lbl[n] = NULL;
    a_vect_lbl[n] = NULL;
    a_sog_lbl[n] = NULL;
    a_cog_lbl[n] = NULL;
    a_tgt_lbl[n] = NULL;
    a_swipe[n] = NULL;
    a_info_btn[n] = a_card[n] = a_prev_btn[n] = a_next_btn[n] = NULL;
    a_zoom_in_btn[n] = a_zoom_out_btn[n] = NULL;
    a_card_title[n] = a_card_status[n] = a_card_count[n] = NULL;
    for (auto& v : a_card_val[n]) v = NULL;
    free(a_plotted[n]);  // psram_array uses heap_caps_calloc/calloc; both free() safely
    a_plotted[n] = NULL;
    a_plotted_count[n] = 0;

    if (a_cbuf[n]) {
        heap_caps_free(a_cbuf[n]);
        a_cbuf[n] = NULL;
    }
    heap_caps_free(a_static[n]);
    a_static[n] = NULL;
    a_static_range[n] = NULL;
    heap_caps_free(a_items[n]);
    a_items[n] = NULL;
    a_item_count[n] = 0;
}

// ─── Public: Fetch AIS targets from Signal K REST API ────────────────────────
void ais_fetch_targets(const char* server_ip, uint16_t server_port) {
    if (!server_ip || server_ip[0] == '\0' || server_port == 0) return;
    // Don't attempt HTTP when WiFi isn't connected (AP mode) — the request
    // would block for the full timeout and freeze the display.
    if (WiFi.status() != WL_CONNECTED) return;

    unsigned long now = millis();
    // Back off on repeated failures: 5s → 10s → 20s → 40s → 60s cap
    unsigned long interval = AIS_FETCH_INTERVAL_MS;
    if (g_ais_fail_count > 0) {
        interval = AIS_FETCH_INTERVAL_MS * (1U << min(g_ais_fail_count, 4));
        if (interval > AIS_FAIL_BACKOFF_MAX) interval = AIS_FAIL_BACKOFF_MAX;
    }
    if (now - g_ais_last_fetch < interval) return;
    g_ais_last_fetch = now;

    if (!g_ais_mutex) g_ais_mutex = xSemaphoreCreateMutex();
    if (!g_ais_mutex) {
        Serial.println("[AIS] mutex allocation failed");
        return;
    }

    // Fetch own vessel identifier from Signal K (e.g. "vessels.urn:mrn:imo:mmsi:123456789")
    // Cache it — it never changes during a session.
    static String self_key;
    static String self_server;
    String endpoint = String(server_ip) + ":" + String(server_port);
    if (self_server != endpoint) {
        self_key = "";
        g_ais_self_key_failed = false;
        self_server = endpoint;
    }
    if (self_key.isEmpty() && !g_ais_self_key_failed) {
        HTTPClient hSelf;
        char selfUrl[128];
        snprintf(selfUrl, sizeof(selfUrl), "http://%s:%u/signalk/v1/api/self", server_ip, server_port);
        hSelf.setTimeout(1000);
        hSelf.begin(selfUrl);
        if (hSelf.GET() == 200) {
            self_key = hSelf.getString();
            self_key.replace("\"", "");      // strip JSON quotes
            // Strip leading "vessels." prefix so it matches the key in /vessels
            if (self_key.startsWith("vessels.")) self_key = self_key.substring(8);
            Serial.printf("[AIS] Own vessel key: %s\n", self_key.c_str());
        } else {
            g_ais_self_key_failed = true;  // don't retry every cycle
            Serial.println("[AIS] self-key fetch failed, will retry after backoff");
        }
        hSelf.end();
    }

    HTTPClient http;
    char url[128];
    snprintf(url, sizeof(url), "http://%s:%u/signalk/v1/api/vessels", server_ip, server_port);
    http.setTimeout(1500);
    http.begin(url);
    int httpCode = http.GET();
    if (httpCode != 200) {
        http.end();
        g_ais_fail_count++;
        if (g_ais_fail_count == 1) Serial.printf("[AIS] vessels fetch failed (%d), backing off\n", httpCode);
        return;
    }

    // Success — reset failure tracking
    g_ais_fail_count = 0;
    g_ais_self_key_failed = false;

    String payload = http.getString();
    http.end();

    BasicJsonDocument<PsramAllocatorAis> doc(16384);
    DeserializationError err = deserializeJson(doc, payload);
    if (err) {
        Serial.printf("[AIS] JSON parse error: %s\n", err.c_str());
        return;
    }
    if (!doc.is<JsonObject>()) {
        Serial.println("[AIS] Expected a vessel object; keeping the previous snapshot");
        return;
    }

    if (!xSemaphoreTake(g_ais_mutex, pdMS_TO_TICKS(100))) return;

    // Reconcile by full vessel identity so cached polls preserve motion history.
    static String snapshot_server;
    if (snapshot_server != endpoint) {
        g_ais_store.begin_snapshot();
        g_ais_store.end_snapshot();
        snapshot_server = endpoint;
    }
    g_ais_store.begin_snapshot();
    uint32_t now_ms = millis();
    bool missing_freshness = false;
    JsonObject vessels = doc.as<JsonObject>();
    for (JsonPair kv : vessels) {
        const char* key = kv.key().c_str();
        if (strcmp(key, "self") == 0) continue;
        // Skip own vessel (matched via /signalk/v1/api/self)
        if (self_key.length() > 0 && self_key.equals(key)) continue;

        JsonObject vessel = kv.value().as<JsonObject>();
        if (!vessel.containsKey("navigation")) continue;

        JsonObject nav = vessel["navigation"];
        if (!nav.containsKey("position")) continue;

        JsonObject pos = nav["position"];
        float lat = NAN, lon = NAN;
        if (pos.containsKey("value")) {
            JsonObject pv = pos["value"].as<JsonObject>();
            if (pv.containsKey("latitude"))  lat = pv["latitude"].as<float>();
            if (pv.containsKey("longitude")) lon = pv["longitude"].as<float>();
        } else {
            if (pos.containsKey("latitude"))  lat = pos["latitude"].as<float>();
            if (pos.containsKey("longitude")) lon = pos["longitude"].as<float>();
        }
        if (isnan(lat) || isnan(lon)) continue;

        // COG (Signal K stores radians)
        float cog = NAN;
        if (nav.containsKey("courseOverGroundTrue")) {
            JsonVariant cogv = nav["courseOverGroundTrue"];
            JsonVariantConst value = cogv.is<JsonObject>() ? cogv["value"].as<JsonVariantConst>()
                                                         : cogv.as<JsonVariantConst>();
            if (value.is<float>()) cog = value.as<float>() * RAD_TO_DEG;
        }

        // SOG (Signal K stores m/s)
        float sog = NAN;
        uint64_t speed_timestamp = 0;
        const char* speed_source = "";
        if (nav.containsKey("speedOverGround")) {
            JsonVariant sogv = nav["speedOverGround"];
            JsonVariantConst value = sogv.is<JsonObject>() ? sogv["value"].as<JsonVariantConst>()
                                                         : sogv.as<JsonVariantConst>();
            if (value.is<float>()) sog = ais::speed_knots(value.as<float>());
            speed_timestamp = ais::observation_time_ms(sogv["timestamp"] | "");
            speed_source = sogv["$source"] | "";
        }
        if (!speed_timestamp) missing_freshness = true;
        const char* name = nullptr;
        if (vessel.containsKey("name")) {
            name = vessel["name"].is<const char*>() ? vessel["name"].as<const char*>() : nullptr;
            if (!name && vessel["name"].containsKey("value"))
                name = vessel["name"]["value"].as<const char*>();
        }
        if (!g_ais_store.update_snapshot(key, lat, lon, cog, sog, speed_timestamp,
                                         speed_source, now_ms, (float)g_nav_latitude,
                                         (float)g_nav_longitude, name))
            Serial.printf("[AIS] snapshot target rejected (identity, metadata or capacity): %s\n", key);
    }
    g_ais_store.end_snapshot();
    xSemaphoreGive(g_ais_mutex);
    static uint32_t last_freshness_warning = 0;
    if (missing_freshness && (!last_freshness_warning || now_ms - last_freshness_warning >= 60000)) {
        Serial.println("[AIS] Missing/invalid SOG timestamp; no low-speed motion confirmation");
        last_freshness_warning = now_ms;
    }
}

// ─── N2K / NMEA0183 AIS target update ───────────────────────────────────────
void ais_n2k_update_position(uint32_t mmsi, double lat, double lon,
                             double cog_deg, double sog_kn) {
    ais_update_position_report(mmsi, lat, lon, cog_deg, sog_kn, 60);
}

void ais_update_position_report(uint32_t mmsi, double lat, double lon,
                                double cog_deg, double sog_kn, uint8_t second) {
    // Filter own vessel by MMSI
    extern String saved_own_mmsi;
    if (saved_own_mmsi.length() > 0 && (uint32_t)saved_own_mmsi.toInt() == mmsi) return;

    if (!g_ais_mutex) g_ais_mutex = xSemaphoreCreateMutex();
    if (!g_ais_mutex) {
        Serial.println("[AIS] mutex allocation failed");
        return;
    }
    if (!xSemaphoreTake(g_ais_mutex, pdMS_TO_TICKS(50))) return;
    g_ais_store.update_position(mmsi, (float)lat, (float)lon, (float)cog_deg, (float)sog_kn,
                                millis(), (float)g_nav_latitude, (float)g_nav_longitude, false, second);
    xSemaphoreGive(g_ais_mutex);
}

void ais_reset_stream_motion() {
    if (!g_ais_mutex || !xSemaphoreTake(g_ais_mutex, pdMS_TO_TICKS(50))) return;
    g_ais_store.reset_stream_motion();
    xSemaphoreGive(g_ais_mutex);
}

void ais_n2k_update_name(uint32_t mmsi, const char* name) {
    if (!name || !name[0]) return;
    // Filter own vessel by MMSI
    extern String saved_own_mmsi;
    if (saved_own_mmsi.length() > 0 && (uint32_t)saved_own_mmsi.toInt() == mmsi) return;

    if (!g_ais_mutex) g_ais_mutex = xSemaphoreCreateMutex();
    if (!g_ais_mutex) {
        Serial.println("[AIS] mutex allocation failed");
        return;
    }
    if (!xSemaphoreTake(g_ais_mutex, pdMS_TO_TICKS(50))) return;
    g_ais_store.update_name(mmsi, name, millis());
    xSemaphoreGive(g_ais_mutex);
}
