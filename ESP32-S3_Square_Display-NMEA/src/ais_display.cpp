#include "psram_alloc.h"
#include "ais_display.h"
#include "ais_targets.h"
#include "display_refresh.h"
#include "canvas_render.h"
#include "dirty_rects.h"
#include "LVGL_Driver.h"
#include "signalk_config.h"
#include "ui.h"
#include "screen_config_c_api.h"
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

// ─── AIS target data ─────────────────────────────────────────────────────────
static ais::TargetStore g_ais_store(psram_array<ais::Target>(AIS_MAX_TARGETS), AIS_MAX_TARGETS);  // PSRAM, see psram_alloc.h
static SemaphoreHandle_t g_ais_mutex = NULL;

// Snapshot taken under the mutex so the canvas can be drawn without holding it.
typedef struct {
    float lat, lon, cog;
    bool  lost;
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
static lv_obj_t*   a_sog_lbl[NUM_SCREENS]   = {};
static lv_obj_t*   a_cog_lbl[NUM_SCREENS]   = {};
static lv_obj_t*   a_tgt_lbl[NUM_SCREENS]   = {};

// ─── Redraw rate-limit state (module scope so create() can reset them) ────────
static unsigned long a_last_redraw[NUM_SCREENS]    = {};
static display_refresh::Gate a_visual_gate[NUM_SCREENS];
static display_refresh::AisPlot a_prev_plot[NUM_SCREENS] = {};
static uint32_t      a_prev_revision[NUM_SCREENS]  = {};
static int           a_prev_lost_count[NUM_SCREENS] = {};
static bool          a_force_redraw[NUM_SCREENS]   = {};

// ─── Partial repaint state ────────────────────────────────────────────────────
// Rings, crosshair and own ship never move in head-up mode, so they live in a
// cached layer. Each update restores only the areas whose targets or "N"
// moved, keeping PSRAM traffic low enough not to starve the RGB panel DMA.
struct AisItem {
    dirty_rects::Rect rect;
    int16_t pts[6];                    // "N": x, y, width; target: bow, port, starboard
    int16_t label_x, label_y, label_w; // label_w == 0 means no name label
    bool north, lost;
    char name[21];

    bool operator==(const AisItem& o) const {
        if (north != o.north || lost != o.lost || label_w != o.label_w) return false;
        if (memcmp(pts, o.pts, sizeof(pts)) != 0) return false;
        if (label_w && (label_x != o.label_x || label_y != o.label_y
                        || strcmp(name, o.name) != 0)) return false;
        return true;
    }
};
static const size_t AIS_MAX_ITEMS = AIS_MAX_TARGETS + 1;
static lv_color_t* a_static[NUM_SCREENS]      = {};
static const AisRangePreset* a_static_range[NUM_SCREENS] = {};
static uint16_t    a_static_bg[NUM_SCREENS]   = {};
static AisItem*    a_items[NUM_SCREENS]       = {};
static size_t      a_item_count[NUM_SCREENS]  = {};
static AisItem*    g_ais_items_next = psram_array<AisItem>(AIS_MAX_ITEMS);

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

static void ais_draw_item(lv_obj_t* canvas, const AisItem& it) {
    if (it.north) {
        canvas_text(canvas, it.pts[0], it.pts[1], it.pts[2], lv_color_make(255, 50, 50), "N");
        return;
    }
    // Lost targets (no position for 6 min) are drawn orange until removed.
    lv_color_t col = it.lost ? lv_color_make(255, 140, 0) : lv_color_make(0, 180, 255);
    canvas_line(canvas, it.pts[0], it.pts[1], it.pts[2], it.pts[3], col);
    canvas_line(canvas, it.pts[2], it.pts[3], it.pts[4], it.pts[5], col);
    canvas_line(canvas, it.pts[4], it.pts[5], it.pts[0], it.pts[1], col);
    if (it.label_w)
        canvas_text(canvas, it.label_x, it.label_y, it.label_w,
                    it.lost ? lv_color_make(220, 120, 0) : lv_color_make(0, 150, 220), it.name);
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
        lv_obj_clear_flag(a_canvas[n], LV_OBJ_FLAG_CLICKABLE);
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
    make_label(a_tgt_lbl[n],   "TGT: 0", green, LV_ALIGN_TOP_RIGHT,   -8,  8);
    make_label(a_cog_lbl[n],   "COG ---", grey,  LV_ALIGN_BOTTOM_LEFT,  8, -28);
    make_label(a_sog_lbl[n],   "SOG ---", grey,  LV_ALIGN_BOTTOM_LEFT,  8,  -8);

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
    snprintf(nav_text, sizeof(nav_text), isnan(own_sog) ? "SOG ---" : "SOG %.1f kn", own_sog);
    canvas_label_if_changed(a_sog_lbl[n], nav_text);
    if (isnan(own_cog)) snprintf(nav_text, sizeof(nav_text), "COG ---");
    else snprintf(nav_text, sizeof(nav_text), "COG %03.0f\xc2\xb0", own_cog);
    canvas_label_if_changed(a_cog_lbl[n], nav_text);

    float ref_hdg = isnan(own_hdg) ? own_cog : own_hdg;
    display_refresh::AisPlot plot = {
        own_lat, own_lon, ref_hdg, screen_configs[n].graph_time_range
    };
    bool own_changed = plot.differs(a_prev_plot[n]);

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
    if (!a_force_redraw[n] && !own_changed && !(targets_changed && since >= 1000)) {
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
        d.lat = tgt.lat;
        d.lon = tgt.lon;
        d.cog = tgt.cog;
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
    float ref_rot = isnan(ref_hdg) ? 0.0f : ref_hdg;  // head-up uses heading, falls back to COG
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

        // Name label for close targets; unnamed targets get no label.
        if (tgt.name[0] && dist_m < range_m * 0.5f) {
            lv_point_t lbl_size;
            lv_txt_get_size(&lbl_size, tgt.name, &inter_16, 0, 0, 200, LV_TEXT_FLAG_NONE);
            it.label_x = tx - lbl_size.x / 2;
            it.label_y = ty + TARGET_SIZE + 2;
            it.label_w = lbl_size.x + 4;
            memcpy(it.name, tgt.name, sizeof(it.name));
            it.rect = dirty_rects::join(it.rect, {it.label_x - 2, it.label_y - 2,
                it.label_x + it.label_w + 1, it.label_y + std::max(line_h, lbl_size.y) + 1});
        }
        if (!tgt.lost) visible_count++;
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
    if (a_tgt_lbl[n]) {
        char buf[16];
        snprintf(buf, sizeof(buf), "TGT: %d", visible_count);
        canvas_label_if_changed(a_tgt_lbl[n], buf);
    }

    Lvgl_RecordRender(true, (uint32_t)esp_timer_get_time() - render_start);
}

// ─── Public: Destroy ─────────────────────────────────────────────────────────
void ais_display_destroy(int n) {
    if (n < 0 || n >= NUM_SCREENS) return;

    if (a_bg[n]) { lv_obj_del(a_bg[n]); a_bg[n] = NULL; }
    a_canvas[n] = NULL;
    a_range_lbl[n] = NULL;
    a_sog_lbl[n] = NULL;
    a_cog_lbl[n] = NULL;
    a_tgt_lbl[n] = NULL;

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

    if (!xSemaphoreTake(g_ais_mutex, pdMS_TO_TICKS(100))) return;

    // Signal K keeps its own vessel list and ages it, so mirror each poll.
    g_ais_store.clear();
    uint32_t now_ms = millis();
    uint32_t synthetic_id = 1000000000UL;  // unique within this replacement snapshot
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
        float cog = 0;
        if (nav.containsKey("courseOverGroundTrue")) {
            JsonVariant cogv = nav["courseOverGroundTrue"];
            cog = convert_angle_rad(cogv.containsKey("value") ? cogv["value"].as<float>() : cogv.as<float>());
        }

        // SOG (Signal K stores m/s)
        float sog = 0;
        if (nav.containsKey("speedOverGround")) {
            JsonVariant sogv = nav["speedOverGround"];
            float sog_ms = sogv.containsKey("value") ? sogv["value"].as<float>() : sogv.as<float>();
            sog = convert_speed(sog_ms);
        }

        // Signal K keys need not contain MMSIs; each snapshot entry gets a
        // unique internal id so unrelated keys cannot collapse into one target.
        uint32_t mmsi = synthetic_id++;

        if (!g_ais_store.update_position(mmsi, lat, lon, cog, sog, now_ms,
                                         (float)g_nav_latitude, (float)g_nav_longitude, true)) continue;

        if (vessel.containsKey("name")) {
            const char* nm = vessel["name"].is<const char*>() ? vessel["name"].as<const char*>() : NULL;
            if (!nm && vessel["name"].containsKey("value"))
                nm = vessel["name"]["value"].as<const char*>();
            g_ais_store.update_name(mmsi, nm, now_ms);
        }
    }

    xSemaphoreGive(g_ais_mutex);
}

// ─── N2K / NMEA0183 AIS target update ───────────────────────────────────────
void ais_n2k_update_position(uint32_t mmsi, double lat, double lon,
                             double cog_deg, double sog_kn) {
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
                                millis(), (float)g_nav_latitude, (float)g_nav_longitude);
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
